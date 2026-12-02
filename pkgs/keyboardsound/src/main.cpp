#include "audio_engine.hpp"
#include "config.hpp"
#include "input_monitor.hpp"
#include "ipc.hpp"
#include "tray_sni.hpp"
#include "types.hpp"
#include "wav_audio.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <sys/epoll.h>
#include <sys/file.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

namespace ks {

namespace {

struct CommonPaths {
  std::filesystem::path config_path;
  std::filesystem::path custom_sounds_dir;
  std::filesystem::path profiles_dir;
  std::filesystem::path mouse_dir;
  std::filesystem::path icons_dir;
  std::filesystem::path socket_path;
  std::filesystem::path lock_path;
  bool enable_tray = true;
};

void SpawnDetached(const std::vector<std::string>& args) {
  if (args.empty()) return;
  const pid_t pid = ::fork();
  if (pid == 0) {
    // Child: redirect stdio to /dev/null and execvp
    const int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > 2) ::close(devnull);
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& s : args) {
      argv.push_back(const_cast<char*>(s.c_str()));
    }
    argv.push_back(nullptr);
    ::execvp(argv[0], argv.data());
    ::_exit(127);
  }
}

void SendMuteOsd(bool muted) {
  const std::string icon =
      muted ? "audio-volume-muted-symbolic" : "audio-input-microphone-symbolic";
  const std::string body =
      muted ? "Sound Muted (Ctrl+Shift+M)" : "Sound Enabled (Ctrl+Shift+M)";
  SpawnDetached({
      "notify-send",
      "-a",
      "KeyboardSound",
      "-u",
      "low",
      "-t",
      "1600",
      "-i",
      icon,
      "-h",
      "string:x-canonical-private-synchronous:keyboardsound",
      "KeyboardSound",
      body,
  });
}

void ApplyConfigToEngine(const AppConfig& cfg,
                         LowLatencyAudioEngine& audio,
                         InputMonitor& input) {
  audio.SetVolumePercent(cfg.volume);
  audio.SetProfiles(cfg.profile, cfg.mouse_profile);
  input.enable_key_press.store(cfg.key_press, std::memory_order_release);
  input.key_hold_mode.store(cfg.key_hold, std::memory_order_release);
  input.enable_key_up.store(cfg.key_up, std::memory_order_release);
  input.enable_mouse_click.store(cfg.mouse_click, std::memory_order_release);
  input.muted.store(cfg.muted, std::memory_order_release);
}

void UpdateTimerFd(int timer_fd, int interval_ms) {
  static int current_interval_ms = -1;
  if (timer_fd < 0 || interval_ms == current_interval_ms) return;
  current_interval_ms = interval_ms;

  itimerspec ts{};
  if (interval_ms > 0) {
    ts.it_value.tv_sec = interval_ms / 1000;
    ts.it_value.tv_nsec = (interval_ms % 1000) * 1000000L;
    ts.it_interval = ts.it_value;
  }
  ::timerfd_settime(timer_fd, 0, &ts, nullptr);
}

std::string FormatStatus(const AppConfig& cfg,
                         const CommonPaths& paths,
                         const LowLatencyAudioEngine& audio,
                         const InputMonitor& input,
                         const TraySni& tray) {
  const auto& pinfo = GetProfileInfo(audio.CurrentProfile());
  const auto& minfo = GetMouseProfileInfo(audio.CurrentMouseProfile());
  std::ostringstream os;
  os << "Profile: " << static_cast<int>(audio.CurrentProfile()) << " ("
     << pinfo.slug << " - " << pinfo.display_name << ")\n";
  os << "MouseProfile: " << static_cast<int>(audio.CurrentMouseProfile())
     << " (" << minfo.slug << " - " << minfo.display_name << ")\n";
  os << "Volume: " << audio.VolumePercent() << "%\n";
  os << "Muted: " << (cfg.muted ? "yes" : "no") << "\n";
  os << "KeyPress: " << (cfg.key_press ? "on" : "off") << "\n";
  os << "KeyHold: " << KeyHoldModeSlug(cfg.key_hold) << "\n";
  os << "KeyUp: " << (cfg.key_up ? "on" : "off") << "\n";
  os << "MouseClick: " << (cfg.mouse_click ? "on" : "off") << "\n";
  os << "Audio: "
     << (audio.IsAudioDeviceAvailable()
             ? (audio.IsCorked() ? "available (corked/idle)" : "available (active)")
             : ("unavailable (" + audio.InitErrorMessage() + ")"))
     << "\n";
  if (!paths.enable_tray) {
    os << "Tray: disabled\n";
  } else if (!tray.IsAvailable()) {
    os << "Tray: unavailable\n";
  } else if (tray.IsRegistered()) {
    os << "Tray: registered (" << tray.BusName() << ")\n";
  } else {
    os << "Tray: active (awaiting watcher, " << tray.BusName() << ")\n";
  }
  os << "TotalEvents: " << input.TotalEvents() << "\n";
  os << "LastEvent: " << input.LastEventText() << "\n";
  os << "ConfigPath: " << paths.config_path.string() << "\n";
  os << "CustomSoundsDir: " << paths.custom_sounds_dir.string() << "\n";
  os << "ProfilesDir: " << paths.profiles_dir.string() << "\n";
  os << "MouseDir: " << paths.mouse_dir.string() << "\n";

  const auto devices = input.ListDevices();
  os << "MonitoredDevices: " << devices.size() << "\n";
  for (const auto& d : devices) {
    os << "  - " << d.path << " | " << (d.is_keyboard ? "KBD" : "")
       << ((d.is_keyboard && d.is_mouse) ? "+" : "")
       << (d.is_mouse ? "MOUSE" : "") << " | " << d.name << "\n";
  }
  return os.str();
}

int RunDaemon(const CommonPaths& paths) {
  // Reap child processes (notify-send) automatically without zombies
  struct sigaction chld_sa{};
  chld_sa.sa_handler = SIG_IGN;
  chld_sa.sa_flags = SA_NOCLDWAIT;
  ::sigaction(SIGCHLD, &chld_sa, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  // Block SIGINT/SIGTERM/SIGHUP before spawning PulseAudio threads
  sigset_t sigmask;
  sigemptyset(&sigmask);
  sigaddset(&sigmask, SIGINT);
  sigaddset(&sigmask, SIGTERM);
  sigaddset(&sigmask, SIGHUP);
  ::pthread_sigmask(SIG_BLOCK, &sigmask, nullptr);

  // Single-instance lock
  std::error_code ec;
  if (paths.lock_path.has_parent_path()) {
    std::filesystem::create_directories(paths.lock_path.parent_path(), ec);
  }
  const int lock_fd =
      ::open(paths.lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
  if (lock_fd < 0) {
    std::cerr << "Failed opening lock file " << paths.lock_path << ": "
              << std::strerror(errno) << "\n";
    return 1;
  }
  if (::flock(lock_fd, LOCK_EX | LOCK_NB) < 0) {
    std::cerr << "keyboardsound daemon is already running.\n";
    ::close(lock_fd);
    return 0;
  }

  const int epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);
  if (epoll_fd < 0) {
    std::cerr << "epoll_create1 failed: " << std::strerror(errno) << "\n";
    ::close(lock_fd);
    return 1;
  }

  const int sig_fd = ::signalfd(-1, &sigmask, SFD_NONBLOCK | SFD_CLOEXEC);
  if (sig_fd >= 0) {
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = sig_fd;
    ::epoll_ctl(epoll_fd, EPOLL_CTL_ADD, sig_fd, &ev);
  }

  const int timer_fd =
      ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
  if (timer_fd >= 0) {
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = timer_fd;
    ::epoll_ctl(epoll_fd, EPOLL_CTL_ADD, timer_fd, &ev);
  }

  AppConfig cfg;
  if (!LoadConfig(paths.config_path, cfg)) {
    SaveConfigAtomic(paths.config_path, cfg);
  }

  LowLatencyAudioEngine audio(paths.profiles_dir, paths.mouse_dir,
                              paths.custom_sounds_dir);
  audio.Init(true);

  InputMonitor input(audio);
  ApplyConfigToEngine(cfg, audio, input);

  IpcServer ipc;
  TraySni tray;

  auto apply_set_mute = [&](bool next_muted, const char* source) {
    cfg.muted = next_muted;
    input.muted.store(cfg.muted, std::memory_order_release);
    SaveConfigAtomic(paths.config_path, cfg);
    SendMuteOsd(cfg.muted);
    ipc.BroadcastEvent(input.TotalEvents(),
                       std::string(cfg.muted ? "Muted via " : "Unmuted via ") +
                           source);
    tray.NotifyStateChanged();
  };

  auto apply_set_profile = [&](SoundProfile profile,
                               std::string* warn_out = nullptr) {
    std::string warn;
    audio.SetProfile(profile, &warn);
    cfg.profile = profile;
    SaveConfigAtomic(paths.config_path, cfg);
    if (!cfg.muted) {
      audio.Enqueue(SoundKind::KeyDown, KEY_A);
    }
    const auto& p = GetProfileInfo(profile);
    ipc.BroadcastEvent(input.TotalEvents(), std::string("Profile -> ") + p.slug);
    tray.NotifyStateChanged();
    if (warn_out) *warn_out = warn;
  };

  auto apply_set_mouse_profile = [&](MouseProfile mp,
                                     std::string* warn_out = nullptr) {
    std::string warn;
    audio.SetMouseProfile(mp, &warn);
    cfg.mouse_profile = mp;
    SaveConfigAtomic(paths.config_path, cfg);
    if (!cfg.muted) {
      audio.Enqueue(SoundKind::MouseLeft, BTN_LEFT);
    }
    const auto& m = GetMouseProfileInfo(mp);
    ipc.BroadcastEvent(input.TotalEvents(),
                       std::string("MouseProfile -> ") + m.slug);
    tray.NotifyStateChanged();
    if (warn_out) *warn_out = warn;
  };

  auto apply_set_volume = [&](int next_vol, bool play_click = true) {
    next_vol = std::clamp(next_vol, 0, kMaxVolumePercent);
    cfg.volume = next_vol;
    audio.SetVolumePercent(next_vol);
    SaveConfigAtomic(paths.config_path, cfg);
    if (play_click && !cfg.muted) {
      audio.Enqueue(SoundKind::KeyDown, KEY_A);
    }
    tray.NotifyStateChanged();
  };

  auto apply_set_key_hold_mode = [&](KeyHoldMode mode) {
    cfg.key_hold = mode;
    input.key_hold_mode.store(mode, std::memory_order_release);
    SaveConfigAtomic(paths.config_path, cfg);
    ipc.BroadcastEvent(input.TotalEvents(),
                       std::string("KeyHold -> ") + KeyHoldModeSlug(mode));
    tray.NotifyStateChanged();
  };

  auto apply_set_event_toggle = [&](const std::string& key, bool enabled) -> bool {
    if (key == "keypress") {
      cfg.key_press = enabled;
      input.enable_key_press.store(enabled, std::memory_order_release);
    } else if (key == "keyup") {
      cfg.key_up = enabled;
      input.enable_key_up.store(enabled, std::memory_order_release);
    } else if (key == "mouseclick") {
      cfg.mouse_click = enabled;
      input.enable_mouse_click.store(enabled, std::memory_order_release);
    } else {
      return false;
    }
    SaveConfigAtomic(paths.config_path, cfg);
    tray.NotifyStateChanged();
    return true;
  };

  auto apply_reload_custom = [&]() -> std::string {
    const std::string warn = audio.ReloadCustomWavs();
    cfg.profile = SoundProfile::CustomWav;
    SaveConfigAtomic(paths.config_path, cfg);
    if (!cfg.muted) {
      audio.Enqueue(SoundKind::KeyDown, KEY_A);
    }
    tray.NotifyStateChanged();
    return warn;
  };

  input.SetCallbacks(
      [&](bool new_muted) {
        cfg.muted = new_muted;
        SaveConfigAtomic(paths.config_path, cfg);
        SendMuteOsd(new_muted);
        tray.NotifyStateChanged();
      },
      [&](std::uint64_t total, const std::string& text) {
        ipc.BroadcastEvent(total, text);
      });

  std::vector<std::string> skipped_virtual;
  if (!input.Init(epoll_fd, &skipped_virtual)) {
    std::cerr << "Warning: no input devices opened yet (is user in 'input' group?). "
                 "Will continue watching /dev/input for devices.\n";
  }

  if (paths.enable_tray) {
    TrayCallbacks tcb;
    tcb.get_config = [&]() { return cfg; };
    tcb.on_toggle_mute = [&]() { apply_set_mute(!cfg.muted, "Tray"); };
    tcb.on_set_profile = [&](SoundProfile p) { apply_set_profile(p); };
    tcb.on_set_mouse_profile = [&](MouseProfile mp) {
      apply_set_mouse_profile(mp);
    };
    tcb.on_set_volume = [&](int v) { apply_set_volume(v, true); };
    tcb.on_adjust_volume = [&](int delta) {
      apply_set_volume(cfg.volume + delta, true);
    };
    tcb.on_set_event_toggle = [&](const std::string& key, bool en) {
      apply_set_event_toggle(key, en);
    };
    tcb.on_set_key_hold_mode = [&](KeyHoldMode mode) {
      apply_set_key_hold_mode(mode);
    };
    tcb.on_preview = [&]() { audio.PlayPreviewAsync(cfg.key_up); };
    tcb.on_open_sounds_dir = [&]() {
      SoundSynthesizer::EnsureDefaultWavFiles(paths.custom_sounds_dir);
      SpawnDetached({"xdg-open", paths.custom_sounds_dir.string()});
    };
    tcb.on_reload_custom = [&]() { apply_reload_custom(); };

    if (!tray.Init(epoll_fd, paths.icons_dir, std::move(tcb))) {
      std::cerr << "Warning: failed to initialize System Tray D-Bus interface; "
                   "continuing headless.\n";
    }
  }

  std::string ipc_err;
  if (!ipc.Start(
          paths.socket_path, epoll_fd,
          [&](const std::string& line) -> std::string {
            std::istringstream iss(line);
            std::string cmd;
            iss >> cmd;
            cmd = ToLowerAscii(cmd);

            if (cmd == "status") {
              return FormatStatus(cfg, paths, audio, input, tray);
            }
            if (cmd == "toggle") {
              apply_set_mute(!cfg.muted, "CLI");
              return std::string("OK Muted=") + (cfg.muted ? "1" : "0");
            }
            if (cmd == "mute") {
              apply_set_mute(true, "CLI");
              return "OK Muted=1";
            }
            if (cmd == "unmute") {
              apply_set_mute(false, "CLI");
              return "OK Muted=0";
            }
            if (cmd == "profile") {
              std::string arg;
              iss >> arg;
              if (arg.empty()) {
                const auto& p = GetProfileInfo(audio.CurrentProfile());
                return "OK Profile=" +
                       std::to_string(static_cast<int>(p.profile)) + " (" +
                       p.slug + " - " + p.display_name + ")";
              }
              auto parsed = ParseProfile(arg);
              if (!parsed.has_value()) {
                return "ERR Unknown profile: " + arg;
              }
              std::string warn;
              apply_set_profile(*parsed, &warn);
              const auto& p = GetProfileInfo(*parsed);
              std::string out = "OK Profile=" +
                                std::to_string(static_cast<int>(p.profile)) +
                                " (" + p.slug + " - " + p.display_name + ")";
              if (!warn.empty()) out += " [warn: " + warn + "]";
              return out;
            }
            if (cmd == "mouse") {
              std::string arg;
              iss >> arg;
              if (arg.empty()) {
                const auto& m = GetMouseProfileInfo(audio.CurrentMouseProfile());
                return "OK MouseProfile=" +
                       std::to_string(static_cast<int>(m.profile)) + " (" +
                       m.slug + " - " + m.display_name + ")";
              }
              auto parsed = ParseMouseProfile(arg);
              if (!parsed.has_value()) {
                return "ERR Unknown mouse profile: " + arg;
              }
              std::string warn;
              apply_set_mouse_profile(*parsed, &warn);
              const auto& m = GetMouseProfileInfo(*parsed);
              std::string out = "OK MouseProfile=" +
                                std::to_string(static_cast<int>(m.profile)) +
                                " (" + m.slug + " - " + m.display_name + ")";
              if (!warn.empty()) out += " [warn: " + warn + "]";
              return out;
            }
            if (cmd == "volume") {
              std::string arg;
              iss >> arg;
              if (arg.empty()) {
                return "OK Volume=" + std::to_string(audio.VolumePercent());
              }
              int next_vol = cfg.volume;
              try {
                if (arg[0] == '+' || arg[0] == '-') {
                  next_vol = cfg.volume + std::stoi(arg);
                } else {
                  next_vol = std::stoi(arg);
                }
              } catch (...) {
                return "ERR Invalid volume: " + arg;
              }
              apply_set_volume(next_vol, true);
              return "OK Volume=" + std::to_string(cfg.volume);
            }
            if (cmd == "set") {
              std::string key, val;
              iss >> key >> val;
              key = ToLowerAscii(key);
              val = ToLowerAscii(val);
              if (key == "keyhold") {
                auto mode = ParseKeyHoldMode(val);
                if (!mode.has_value()) {
                  return "ERR Invalid keyhold mode (use off|backspace|all)";
                }
                apply_set_key_hold_mode(*mode);
                return std::string("OK keyhold=") + KeyHoldModeSlug(*mode);
              }
              bool enabled = false;
              if (val == "1" || val == "on" || val == "true") {
                enabled = true;
              } else if (val == "0" || val == "off" || val == "false") {
                enabled = false;
              } else {
                return "ERR Invalid boolean value (use on/off or 1/0)";
              }

              if (!apply_set_event_toggle(key, enabled)) {
                return "ERR Unknown setting (keypress|keyhold|keyup|mouseclick)";
              }
              return "OK " + key + "=" + (enabled ? "on" : "off");
            }
            if (cmd == "preview") {
              audio.PlayPreviewAsync(cfg.key_up);
              return "OK Preview started";
            }
            if (cmd == "reload") {
              const std::string warn = apply_reload_custom();
              if (!warn.empty()) {
                return "WARN Reloaded custom WAVs with warnings: " + warn;
              }
              return "OK Reloaded custom WAVs (profile=custom)";
            }
            return "ERR Unknown IPC command: " + cmd;
          },
          &ipc_err)) {
    std::cerr << "Failed starting IPC server: " << ipc_err << "\n";
    tray.Shutdown();
    input.Shutdown();
    audio.Shutdown();
    if (timer_fd >= 0) ::close(timer_fd);
    if (sig_fd >= 0) ::close(sig_fd);
    ::close(epoll_fd);
    ::flock(lock_fd, LOCK_UN);
    ::close(lock_fd);
    return 1;
  }

  auto compute_timer_interval = [&]() -> int {
    if (cfg.key_hold == KeyHoldMode::All && input.HasHeldKeys()) return 30;
    if (cfg.key_hold == KeyHoldMode::BackspaceOnly &&
        input.IsKeyHeld(KEY_BACKSPACE)) {
      return 30;
    }
    if (input.HasPendingRetries()) return 200;
    if (!audio.IsAudioDeviceAvailable()) return 2000;
    return 0;
  };

  UpdateTimerFd(timer_fd, compute_timer_interval());

  bool running = true;
  epoll_event events[32];
  while (running) {
    tray.SyncEpollEvents();
    const int n = ::epoll_wait(epoll_fd, events, 32, -1);
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }

    for (int i = 0; i < n; ++i) {
      const int fd = events[i].data.fd;
      if (fd == sig_fd) {
        signalfd_siginfo info{};
        while (::read(sig_fd, &info, sizeof(info)) == sizeof(info)) {
          running = false;
        }
      } else if (fd == timer_fd) {
        std::uint64_t expirations = 0;
        while (::read(timer_fd, &expirations, sizeof(expirations)) > 0) {
        }
        input.PollHeldKeys();
        input.ProcessPendingRetries();
        audio.TickReconnect();
      } else if (tray.OwnsFd(fd)) {
        tray.HandleEpollEvent(fd, events[i].events);
      } else if (ipc.OwnsFd(fd)) {
        ipc.HandleEpollEvent(fd, events[i].events);
      } else {
        input.HandleEpollEvent(fd, events[i].events);
      }
    }

    UpdateTimerFd(timer_fd, compute_timer_interval());
  }

  ipc.Shutdown();
  tray.Shutdown();
  input.Shutdown();
  audio.Shutdown();
  if (timer_fd >= 0) ::close(timer_fd);
  if (sig_fd >= 0) ::close(sig_fd);
  ::close(epoll_fd);
  ::flock(lock_fd, LOCK_UN);
  ::close(lock_fd);
  std::filesystem::remove(paths.lock_path, ec);
  return 0;
}

int RunSelfTest(bool offline, const CommonPaths& paths) {
  try {
    // 1. Validate synthesizer & WAV generation in a temporary directory
    const std::filesystem::path tmp_sounds =
        std::filesystem::temp_directory_path() /
        ("keyboardsound-selftest-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(tmp_sounds, ec);
    SoundSynthesizer::EnsureDefaultWavFiles(tmp_sounds);

    for (std::size_t i = 0; i < kSoundKindCount; ++i) {
      const auto wav_path = tmp_sounds / kSoundFileNames[i];
      if (!std::filesystem::exists(wav_path, ec)) {
        std::cerr << "SELF_TEST_FAILED: Missing generated WAV " << wav_path
                  << "\n";
        std::filesystem::remove_all(tmp_sounds, ec);
        return 1;
      }
      const auto loaded = WavLoader::LoadWavAsMono48000(wav_path, true);
      if (loaded.empty()) {
        std::cerr << "SELF_TEST_FAILED: Empty WAV " << wav_path << "\n";
        std::filesystem::remove_all(tmp_sounds, ec);
        return 1;
      }
    }

    // 2. Validate Hermite pitch shifting
    const auto synth = SoundSynthesizer::SynthesizeThockFloat(SoundKind::KeyDown);
    const auto shifted = WavLoader::PitchShiftHermite(synth, 1.024);
    if (shifted.empty()) {
      std::cerr << "SELF_TEST_FAILED: PitchShiftHermite produced empty output\n";
      std::filesystem::remove_all(tmp_sounds, ec);
      return 1;
    }

    // 3. Validate all built-in keyboard + mouse profile directories & Custom WAV
    if (!std::filesystem::is_directory(paths.profiles_dir, ec)) {
      std::cerr << "SELF_TEST_FAILED: Missing profiles dir "
                << paths.profiles_dir << "\n";
      std::filesystem::remove_all(tmp_sounds, ec);
      return 1;
    }
    if (!std::filesystem::is_directory(paths.mouse_dir, ec)) {
      std::cerr << "SELF_TEST_FAILED: Missing mouse dir "
                << paths.mouse_dir << "\n";
      std::filesystem::remove_all(tmp_sounds, ec);
      return 1;
    }

    LowLatencyAudioEngine audio(paths.profiles_dir, paths.mouse_dir, tmp_sounds);
    if (!audio.Init(!offline)) {
      std::cerr << "SELF_TEST_FAILED: Audio init error: "
                << audio.InitErrorMessage() << "\n";
      std::filesystem::remove_all(tmp_sounds, ec);
      return 2;
    }

    if (!offline && !audio.IsAudioDeviceAvailable()) {
      std::cerr << "SELF_TEST_FAILED: " << audio.InitErrorMessage() << "\n";
      std::filesystem::remove_all(tmp_sounds, ec);
      return 2;
    }

    audio.SetVolumePercent(20);
    for (int p = 0; p < static_cast<int>(kProfileCount); ++p) {
      const auto prof = static_cast<SoundProfile>(p);
      const auto& pinfo = GetProfileInfo(prof);
      if (prof != SoundProfile::CustomWav) {
        const auto pdir = paths.profiles_dir / pinfo.folder;
        if (!std::filesystem::is_directory(pdir, ec)) {
          std::cerr << "SELF_TEST_FAILED: Missing profile folder " << pdir
                    << "\n";
          std::filesystem::remove_all(tmp_sounds, ec);
          return 1;
        }
      }
      std::string warn;
      audio.SetProfile(prof, &warn);
      if (!warn.empty()) {
        std::cerr << "SELF_TEST_FAILED: Profile " << pinfo.slug
                  << " warning: " << warn << "\n";
        std::filesystem::remove_all(tmp_sounds, ec);
        return 1;
      }

      if (!offline) {
        audio.Enqueue(SoundKind::KeyDown, KEY_A + p);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        audio.Enqueue(SoundKind::KeySpace, KEY_SPACE);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        audio.Enqueue(SoundKind::KeyBackspace, KEY_BACKSPACE);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        audio.Enqueue(SoundKind::KeySpecial, KEY_ENTER);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        audio.Enqueue(SoundKind::KeyUp, KEY_A + p);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
      }
    }

    for (int m = 0; m < static_cast<int>(kMouseProfileCount); ++m) {
      const auto mprof = static_cast<MouseProfile>(m);
      const auto& minfo = GetMouseProfileInfo(mprof);
      if (mprof != MouseProfile::CustomWav) {
        const auto mdir = paths.mouse_dir / minfo.folder;
        if (!std::filesystem::is_directory(mdir, ec)) {
          std::cerr << "SELF_TEST_FAILED: Missing mouse folder " << mdir
                    << "\n";
          std::filesystem::remove_all(tmp_sounds, ec);
          return 1;
        }
      }
      std::string warn;
      audio.SetMouseProfile(mprof, &warn);
      if (!warn.empty()) {
        std::cerr << "SELF_TEST_FAILED: Mouse profile " << minfo.slug
                  << " warning: " << warn << "\n";
        std::filesystem::remove_all(tmp_sounds, ec);
        return 1;
      }
      if (!offline) {
        audio.Enqueue(SoundKind::MouseLeft, BTN_LEFT);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        audio.Enqueue(SoundKind::MouseLeftUp, BTN_LEFT);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
      }
    }

    if (!offline) {
      // 4. Verify live evdev detection and virtual device filtering
      InputMonitor input(audio);
      std::vector<std::string> skipped_virtual;
      input.Init(-1, &skipped_virtual);
      const auto devices = input.ListDevices();
      std::cout << "Detected physical input devices (" << devices.size()
                << "):\n";
      for (const auto& d : devices) {
        std::cout << "  - " << d.path << " | " << d.name << " ("
                  << d.sysfs_path << ")\n";
        if (d.sysfs_path.rfind("/sys/devices/virtual/input", 0) == 0 ||
            ToLowerAscii(d.name).find("lotus") != std::string::npos) {
          std::cerr << "SELF_TEST_FAILED: Virtual device was not filtered: "
                    << d.name << "\n";
          std::filesystem::remove_all(tmp_sounds, ec);
          return 3;
        }
      }
      std::cout << "Filtered virtual devices (" << skipped_virtual.size()
                << "):\n";
      for (const auto& s : skipped_virtual) {
        std::cout << "  - [SKIPPED] " << s << "\n";
      }
      if (devices.empty()) {
        std::cerr << "SELF_TEST_FAILED: No physical input devices opened "
                     "(check input group permissions)\n";
        std::filesystem::remove_all(tmp_sounds, ec);
        return 3;
      }
      input.Shutdown();
    }

    audio.Shutdown();
    std::filesystem::remove_all(tmp_sounds, ec);
    std::cout << "SELF_TEST_PASSED\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "SELF_TEST_FAILED: " << ex.what() << "\n";
    return 4;
  }
}

void PrintUsage() {
  std::cout
      << "KeyboardSound v1.2 (Linux/NixOS native C++20 daemon + tray + CLI)\n\n"
      << "Usage:\n"
      << "  keyboardsound <command> [options]\n\n"
      << "Commands:\n"
      << "  daemon                   Run background daemon (audio + evdev + tray)\n"
      << "  status                   Show live status, profiles, volume, and devices\n"
      << "  monitor                  Stream live keyboard/mouse events from daemon\n"
      << "  toggle | mute | unmute   Toggle or set global mute state (Ctrl+Shift+M)\n"
      << "  profile [list | <name>]  List or switch keyboard sound profile\n"
      << "  mouse [list | <name>]    List or switch mouse click sound profile\n"
      << "  volume [<0-200|+N|-N>]   Get or set volume percentage (0..200%)\n"
      << "  set keypress <on|off>    Enable/disable key press sound\n"
      << "  set keyup <on|off>       Enable/disable key release sound\n"
      << "  set mouseclick <on|off>  Enable/disable mouse click sound\n"
      << "  set keyhold <mode>       Hold repeat mode: off | backspace | all\n"
      << "  preview                  Play a short typing + click preview sequence\n"
      << "  reload                   Reload Custom WAVs from ~/.config/keyboardsound/sounds/\n"
      << "  sounds-dir [--open]      Ensure default WAVs exist and print (or open) custom dir\n"
      << "  self-test [--offline]    Run diagnostics (--offline skips PipeWire/evdev)\n\n"
      << "Keyboard Profiles:\n";
  for (const auto& p : kProfiles) {
    std::cout << "  " << static_cast<int>(p.profile) << "  " << p.slug
              << "\t" << p.display_name << "\n";
  }
  std::cout << "\nMouse Profiles:\n";
  for (const auto& m : kMouseProfiles) {
    std::cout << "  " << static_cast<int>(m.profile) << "  " << m.slug
              << "\t" << m.display_name << "\n";
  }
  std::cout
      << "\nOptions:\n"
      << "  --config <path>          Override settings.cfg path\n"
      << "  --socket <path>          Override IPC Unix socket path\n"
      << "  --profiles-dir <path>    Override built-in keyboard profiles dir\n"
      << "  --mouse-dir <path>       Override built-in mouse profiles dir\n"
      << "  --sounds-dir <path>      Override custom WAV directory\n"
      << "  --icons-dir <path>       Override system tray SVG icons directory\n"
      << "  --no-tray                Disable System Tray icon in daemon mode\n";
}

}  // namespace

}  // namespace ks

int main(int argc, char** argv) {
  using namespace ks;

  CommonPaths paths;
  paths.config_path = DefaultConfigPath();
  paths.custom_sounds_dir = DefaultCustomSoundsDir();
  paths.profiles_dir = DefaultProfilesDir();
  paths.mouse_dir = DefaultMouseDir();
  paths.icons_dir = DefaultIconsDir();
  paths.socket_path = DefaultSocketPath();
  paths.lock_path = DefaultLockPath();

  std::vector<std::string> pos_args;
  bool offline = false;
  bool open_dir = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) {
      paths.config_path = argv[++i];
    } else if (arg == "--socket" && i + 1 < argc) {
      paths.socket_path = argv[++i];
      paths.lock_path = paths.socket_path;
      paths.lock_path += ".lock";
    } else if (arg == "--profiles-dir" && i + 1 < argc) {
      paths.profiles_dir = argv[++i];
    } else if (arg == "--mouse-dir" && i + 1 < argc) {
      paths.mouse_dir = argv[++i];
    } else if (arg == "--sounds-dir" && i + 1 < argc) {
      paths.custom_sounds_dir = argv[++i];
    } else if (arg == "--icons-dir" && i + 1 < argc) {
      paths.icons_dir = argv[++i];
    } else if (arg == "--no-tray") {
      paths.enable_tray = false;
    } else if (arg == "--offline") {
      offline = true;
    } else if (arg == "--open") {
      open_dir = true;
    } else if (arg == "-h" || arg == "--help" || arg == "help") {
      PrintUsage();
      return 0;
    } else {
      pos_args.push_back(arg);
    }
  }

  if (pos_args.empty()) {
    PrintUsage();
    return 0;
  }

  const std::string cmd = ToLowerAscii(pos_args[0]);

  if (cmd == "daemon") {
    return RunDaemon(paths);
  }

  if (cmd == "self-test") {
    return RunSelfTest(offline, paths);
  }

  if (cmd == "sounds-dir") {
    SoundSynthesizer::EnsureDefaultWavFiles(paths.custom_sounds_dir);
    std::cout << paths.custom_sounds_dir.string() << "\n";
    if (open_dir) {
      SpawnDetached({"xdg-open", paths.custom_sounds_dir.string()});
    }
    return 0;
  }

  if (cmd == "monitor") {
    return StreamIpcMonitor(paths.socket_path);
  }

  if (cmd == "profile" && pos_args.size() >= 2 &&
      ToLowerAscii(pos_args[1]) == "list") {
    for (const auto& p : kProfiles) {
      std::cout << static_cast<int>(p.profile) << "  " << p.slug
                << "\t" << p.display_name << "\n";
    }
    return 0;
  }

  if (cmd == "mouse" && pos_args.size() >= 2 &&
      ToLowerAscii(pos_args[1]) == "list") {
    for (const auto& m : kMouseProfiles) {
      std::cout << static_cast<int>(m.profile) << "  " << m.slug
                << "\t" << m.display_name << "\n";
    }
    return 0;
  }

  if (cmd == "status" || cmd == "toggle" || cmd == "mute" ||
      cmd == "unmute" || cmd == "preview" || cmd == "reload" ||
      cmd == "profile" || cmd == "mouse" || cmd == "volume" || cmd == "set") {
    std::string wire = cmd;
    for (std::size_t i = 1; i < pos_args.size(); ++i) {
      wire += " " + pos_args[i];
    }
    std::string resp;
    std::string err;
    if (!SendIpcCommand(paths.socket_path, wire, resp, &err)) {
      std::cerr << err << "\n"
                << "Tip: start the background service with "
                   "'systemctl --user start keyboardsound' or 'keyboardsound daemon'.\n";
      return 1;
    }
    std::cout << resp;
    return resp.rfind("ERR ", 0) == 0 ? 1 : 0;
  }

  std::cerr << "Unknown command: " << pos_args[0] << "\n\n";
  PrintUsage();
  return 2;
}
