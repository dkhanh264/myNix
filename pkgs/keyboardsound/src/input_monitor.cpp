#include "input_monitor.hpp"

#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace ks {

namespace {

bool TestBit(const std::uint8_t* bitmask, std::size_t bit) {
  return (bitmask[bit / 8] & (1U << (bit % 8))) != 0;
}

bool IsEventNodeName(const char* name) {
  if (!name || std::strncmp(name, "event", 5) != 0) return false;
  if (name[5] == '\0') return false;
  for (const char* p = name + 5; *p != '\0'; ++p) {
    if (*p < '0' || *p > '9') return false;
  }
  return true;
}

bool IsSpecialKeyCode(std::uint16_t code) {
  switch (code) {
    case KEY_SPACE:
    case KEY_ENTER:
    case KEY_KPENTER:
    case KEY_BACKSPACE:
    case KEY_TAB:
    case KEY_CAPSLOCK:
    case KEY_LEFTSHIFT:
    case KEY_RIGHTSHIFT:
    case KEY_LEFTCTRL:
    case KEY_RIGHTCTRL:
    case KEY_LEFTALT:
    case KEY_RIGHTALT:
      return true;
    default:
      return false;
  }
}

SoundKind GetPressSoundKind(std::uint16_t code) {
  if (code == KEY_SPACE) return SoundKind::KeySpace;
  if (code == KEY_BACKSPACE) return SoundKind::KeyBackspace;
  if (IsSpecialKeyCode(code)) return SoundKind::KeySpecial;
  return SoundKind::KeyDown;
}

SoundKind GetReleaseSoundKind(std::uint16_t code) {
  if (code == KEY_SPACE) return SoundKind::KeySpaceUp;
  if (code == KEY_BACKSPACE) return SoundKind::KeyBackspaceUp;
  if (IsSpecialKeyCode(code)) return SoundKind::KeySpecialUp;
  return SoundKind::KeyUp;
}

}  // namespace

std::int64_t InputMonitor::NowMs() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

bool InputMonitor::IsVirtualSysfsDevice(const std::string& event_name,
                                        std::string* resolved_sysfs_out) {
  const std::string link_path = "/sys/class/input/" + event_name + "/device";
  char resolved[PATH_MAX];
  if (::realpath(link_path.c_str(), resolved) != nullptr) {
    std::string path(resolved);
    if (resolved_sysfs_out) *resolved_sysfs_out = path;
    constexpr const char* kVirtualPrefix = "/sys/devices/virtual/input";
    if (path.rfind(kVirtualPrefix, 0) == 0) {
      return true;
    }
  } else if (resolved_sysfs_out) {
    resolved_sysfs_out->clear();
  }
  return false;
}

InputMonitor::InputMonitor(LowLatencyAudioEngine& audio) : audio_(audio) {}

InputMonitor::~InputMonitor() {
  Shutdown();
}

void InputMonitor::SetCallbacks(MuteToggleCallback on_mute_toggle,
                                LiveEventCallback on_live_event) {
  on_mute_toggle_ = std::move(on_mute_toggle);
  on_live_event_ = std::move(on_live_event);
}

bool InputMonitor::Init(int epoll_fd,
                        std::vector<std::string>* skipped_virtual_out) {
  epoll_fd_ = epoll_fd;
  ScanAllDevices(skipped_virtual_out);

  if (epoll_fd_ >= 0) {
    inotify_fd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd_ >= 0) {
      inotify_wd_ = ::inotify_add_watch(
          inotify_fd_, "/dev/input", IN_CREATE | IN_ATTRIB | IN_MOVED_TO);
      epoll_event ev{};
      ev.events = EPOLLIN;
      ev.data.fd = inotify_fd_;
      if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, inotify_fd_, &ev) < 0) {
        ::close(inotify_fd_);
        inotify_fd_ = -1;
        inotify_wd_ = -1;
      }
    }
  }

  return !devices_by_fd_.empty();
}

void InputMonitor::Shutdown() {
  if (inotify_fd_ >= 0) {
    if (epoll_fd_ >= 0) {
      ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, inotify_fd_, nullptr);
    }
    ::close(inotify_fd_);
    inotify_fd_ = -1;
    inotify_wd_ = -1;
  }

  for (auto& [fd, dev] : devices_by_fd_) {
    if (epoll_fd_ >= 0) {
      ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
    }
    ::close(fd);
  }
  devices_by_fd_.clear();
  open_paths_.clear();
  pending_retries_.clear();
}

void InputMonitor::ScanAllDevices(std::vector<std::string>* skipped_virtual_out) {
  DIR* dir = ::opendir("/dev/input");
  if (!dir) return;

  while (struct dirent* entry = ::readdir(dir)) {
    if (!IsEventNodeName(entry->d_name)) continue;
    const std::string dev_path = std::string("/dev/input/") + entry->d_name;
    TryOpenEventPath(dev_path, false, skipped_virtual_out);
  }
  ::closedir(dir);
}

void InputMonitor::TryOpenEventPath(
    const std::string& dev_path,
    bool allow_retry,
    std::vector<std::string>* skipped_virtual_out) {
  if (open_paths_.count(dev_path) > 0) return;

  const auto slash = dev_path.rfind('/');
  const std::string event_name =
      (slash != std::string::npos) ? dev_path.substr(slash + 1) : dev_path;

  std::string sysfs_path;
  if (IsVirtualSysfsDevice(event_name, &sysfs_path)) {
    if (skipped_virtual_out) {
      skipped_virtual_out->push_back(dev_path + " (" + sysfs_path + ")");
    }
    return;
  }

  const int fd = ::open(dev_path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    if (allow_retry && (errno == EACCES || errno == ENOENT)) {
      const std::int64_t now = NowMs();
      bool found = false;
      for (auto& r : pending_retries_) {
        if (r.path == dev_path) {
          found = true;
          break;
        }
      }
      if (!found) {
        pending_retries_.push_back(PendingDeviceRetry{dev_path, 6, now + 150});
      }
    }
    return;
  }

  char name_buf[256] = {};
  if (::ioctl(fd, EVIOCGNAME(sizeof(name_buf) - 1), name_buf) < 0) {
    std::snprintf(name_buf, sizeof(name_buf), "Unknown Input Device");
  }
  const std::string dev_name(name_buf);
  if (ToLowerAscii(dev_name).find("uinput") != std::string::npos) {
    if (skipped_virtual_out) {
      skipped_virtual_out->push_back(dev_path + " (" + dev_name + ")");
    }
    ::close(fd);
    return;
  }

  std::uint8_t ev_bits[(EV_MAX / 8) + 1] = {};
  if (::ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0 ||
      !TestBit(ev_bits, EV_KEY)) {
    ::close(fd);
    return;
  }

  std::uint8_t key_bits[(KEY_MAX / 8) + 1] = {};
  if (::ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0) {
    ::close(fd);
    return;
  }

  const bool is_keyboard = TestBit(key_bits, KEY_A) &&
                           TestBit(key_bits, KEY_SPACE) &&
                           TestBit(key_bits, KEY_ENTER);
  const bool is_mouse = TestBit(key_bits, BTN_LEFT) ||
                        TestBit(key_bits, BTN_RIGHT) ||
                        TestBit(key_bits, BTN_MIDDLE);

  if (!is_keyboard && !is_mouse) {
    ::close(fd);
    return;
  }

  if (epoll_fd_ >= 0) {
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0) {
      ::close(fd);
      return;
    }
  }

  OpenDevice dev;
  dev.fd = fd;
  dev.path = dev_path;
  dev.name = dev_name;
  dev.sysfs_path = sysfs_path;
  dev.is_keyboard = is_keyboard;
  dev.is_mouse = is_mouse;

  open_paths_.insert(dev_path);
  devices_by_fd_.emplace(fd, std::move(dev));
}

void InputMonitor::CloseDeviceByFd(int fd) {
  auto it = devices_by_fd_.find(fd);
  if (it == devices_by_fd_.end()) return;

  if (epoll_fd_ >= 0) {
    ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
  }
  open_paths_.erase(it->second.path);
  ::close(fd);
  devices_by_fd_.erase(it);
}

void InputMonitor::HandleEpollEvent(int fd, std::uint32_t events) {
  if (fd == inotify_fd_) {
    HandleInotifyEvents();
    return;
  }

  auto it = devices_by_fd_.find(fd);
  if (it == devices_by_fd_.end()) return;

  if (events & (EPOLLERR | EPOLLHUP)) {
    CloseDeviceByFd(fd);
    return;
  }

  struct input_event buf[64];
  for (;;) {
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        break;
      }
      CloseDeviceByFd(fd);
      return;
    }
    if (n == 0) {
      CloseDeviceByFd(fd);
      return;
    }

    const std::size_t count = static_cast<std::size_t>(n) / sizeof(struct input_event);
    auto dev_it = devices_by_fd_.find(fd);
    if (dev_it == devices_by_fd_.end()) return;
    for (std::size_t i = 0; i < count; ++i) {
      HandleInputEvent(dev_it->second, buf[i]);
    }
  }
}

void InputMonitor::HandleInotifyEvents() {
  alignas(struct inotify_event) char buf[4096];
  for (;;) {
    const ssize_t n = ::read(inotify_fd_, buf, sizeof(buf));
    if (n <= 0) break;
    std::size_t pos = 0;
    while (pos + sizeof(struct inotify_event) <= static_cast<std::size_t>(n)) {
      const auto* ie =
          reinterpret_cast<const struct inotify_event*>(buf + pos);
      pos += sizeof(struct inotify_event) + ie->len;
      if (ie->len > 0 && IsEventNodeName(ie->name)) {
        TryOpenEventPath(std::string("/dev/input/") + ie->name, true, nullptr);
      }
    }
  }
}

void InputMonitor::ProcessPendingRetries() {
  if (pending_retries_.empty()) return;
  const std::int64_t now = NowMs();

  std::vector<PendingDeviceRetry> remaining;
  for (auto& r : pending_retries_) {
    if (open_paths_.count(r.path) > 0) {
      continue;
    }
    if (now < r.next_retry_ms) {
      remaining.push_back(r);
      continue;
    }
    TryOpenEventPath(r.path, false, nullptr);
    if (open_paths_.count(r.path) == 0 && r.attempts_left > 1) {
      r.attempts_left -= 1;
      r.next_retry_ms = now + 200;
      remaining.push_back(r);
    }
  }
  pending_retries_ = std::move(remaining);
}

void InputMonitor::HandleInputEvent(OpenDevice& dev,
                                    const struct input_event& ev) {
  if (ev.type != EV_KEY) return;

  if (ev.code == BTN_LEFT) {
    if (ev.value == 1) HandleMouseButton(SoundKind::MouseLeft, "Mouse Left Down");
    else if (ev.value == 0) HandleMouseButton(SoundKind::MouseLeftUp, "Mouse Left Up");
    return;
  }
  if (ev.code == BTN_RIGHT) {
    if (ev.value == 1) HandleMouseButton(SoundKind::MouseRight, "Mouse Right Down");
    else if (ev.value == 0) HandleMouseButton(SoundKind::MouseRightUp, "Mouse Right Up");
    return;
  }
  if (ev.code == BTN_MIDDLE) {
    if (ev.value == 1) HandleMouseButton(SoundKind::MouseMiddle, "Mouse Middle Down");
    else if (ev.value == 0) HandleMouseButton(SoundKind::MouseMiddleUp, "Mouse Middle Up");
    return;
  }

  if (ev.code < 1 || ev.code > 248) {
    return;
  }

  const std::int64_t now = NowMs();
  if (ev.value == 1) {
    HandleKeyDown(dev, ev.code, now);
  } else if (ev.value == 2) {
    HandleKeyRepeat(dev, ev.code, now);
  } else if (ev.value == 0) {
    HandleKeyUp(dev, ev.code);
  }
}

void InputMonitor::HandleKeyDown(OpenDevice& dev,
                                 std::uint16_t code,
                                 std::int64_t now) {
  auto [it, inserted] = dev.held_keys.emplace(code, KeyTiming{now, now});
  if (!inserted) {
    HandleKeyRepeat(dev, code, now);
    return;
  }

  // Global shortcut: Ctrl + Shift + M toggles Mute
  if (code == KEY_M && IsCtrlPressed() && IsShiftPressed()) {
    const bool next_muted = !muted.load(std::memory_order_acquire);
    muted.store(next_muted, std::memory_order_release);
    RecordEvent(next_muted ? "Muted via Ctrl+Shift+M"
                           : "Unmuted via Ctrl+Shift+M");
    if (on_mute_toggle_) {
      on_mute_toggle_(next_muted);
    }
    return;
  }

  if (enable_key_press.load(std::memory_order_acquire) &&
      !muted.load(std::memory_order_acquire)) {
    audio_.Enqueue(GetPressSoundKind(code), code);
  }
  RecordEvent("Key Down: " + KeyCodeName(code));
}

void InputMonitor::HandleKeyRepeat(OpenDevice& dev,
                                   std::uint16_t code,
                                   std::int64_t now) {
  auto it = dev.held_keys.find(code);
  if (it == dev.held_keys.end()) {
    dev.held_keys.emplace(code, KeyTiming{now, now});
    return;
  }

  const auto mode = key_hold_mode.load(std::memory_order_acquire);
  if (mode == KeyHoldMode::Off) return;
  if (mode == KeyHoldMode::BackspaceOnly && code != KEY_BACKSPACE) return;

  const std::int64_t interval_ms = (code == KEY_BACKSPACE) ? 55 : 45;
  if (now - it->second.last_hold_ms >= interval_ms) {
    it->second.last_hold_ms = now;
    if (!muted.load(std::memory_order_acquire)) {
      if (code == KEY_BACKSPACE) {
        audio_.Enqueue(SoundKind::KeyBackspace, KEY_BACKSPACE, 0.78f);
      } else {
        audio_.Enqueue(SoundKind::KeyHold, code, 1.0f);
      }
    }
    RecordEvent("Key Hold: " + KeyCodeName(code));
  }
}

void InputMonitor::HandleKeyUp(OpenDevice& dev, std::uint16_t code) {
  dev.held_keys.erase(code);
  if (enable_key_up.load(std::memory_order_acquire) &&
      !muted.load(std::memory_order_acquire)) {
    audio_.Enqueue(GetReleaseSoundKind(code), code);
    RecordEvent("Key Up: " + KeyCodeName(code));
  }
}

void InputMonitor::HandleMouseButton(SoundKind kind, const char* label) {
  if (enable_mouse_click.load(std::memory_order_acquire) &&
      !muted.load(std::memory_order_acquire)) {
    audio_.Enqueue(kind, static_cast<std::uint16_t>(kind));
  }
  RecordEvent(label);
}

void InputMonitor::PollHeldKeys() {
  const auto mode = key_hold_mode.load(std::memory_order_acquire);
  if (mode == KeyHoldMode::Off) return;
  const std::int64_t now = NowMs();

  for (auto& [fd, dev] : devices_by_fd_) {
    for (auto& [code, timing] : dev.held_keys) {
      if (mode == KeyHoldMode::BackspaceOnly && code != KEY_BACKSPACE) {
        continue;
      }
      if (now - timing.down_ms >= 300 && now - timing.last_hold_ms >= 90) {
        timing.last_hold_ms = now;
        if (!muted.load(std::memory_order_acquire)) {
          if (code == KEY_BACKSPACE) {
            audio_.Enqueue(SoundKind::KeyBackspace, KEY_BACKSPACE, 0.78f);
          } else {
            audio_.Enqueue(SoundKind::KeyHold, code, 1.0f);
          }
        }
        RecordEvent("Key Hold: " + KeyCodeName(code));
      }
    }
  }
}

bool InputMonitor::HasHeldKeys() const {
  for (const auto& [fd, dev] : devices_by_fd_) {
    if (!dev.held_keys.empty()) return true;
  }
  return false;
}

bool InputMonitor::IsKeyHeld(std::uint16_t code) const {
  for (const auto& [fd, dev] : devices_by_fd_) {
    if (dev.held_keys.count(code) > 0) return true;
  }
  return false;
}

bool InputMonitor::IsCtrlPressed() const {
  for (const auto& [fd, dev] : devices_by_fd_) {
    if (dev.held_keys.count(KEY_LEFTCTRL) > 0 ||
        dev.held_keys.count(KEY_RIGHTCTRL) > 0) {
      return true;
    }
  }
  return false;
}

bool InputMonitor::IsShiftPressed() const {
  for (const auto& [fd, dev] : devices_by_fd_) {
    if (dev.held_keys.count(KEY_LEFTSHIFT) > 0 ||
        dev.held_keys.count(KEY_RIGHTSHIFT) > 0) {
      return true;
    }
  }
  return false;
}

void InputMonitor::RecordEvent(const std::string& text) {
  last_event_text_ = text;
  ++total_events_;
  if (on_live_event_) {
    on_live_event_(total_events_, text);
  }
}

std::vector<MonitoredDeviceInfo> InputMonitor::ListDevices() const {
  std::vector<MonitoredDeviceInfo> out;
  out.reserve(devices_by_fd_.size());
  for (const auto& [fd, dev] : devices_by_fd_) {
    out.push_back(MonitoredDeviceInfo{
        dev.path, dev.name, dev.sysfs_path, dev.is_keyboard, dev.is_mouse});
  }
  return out;
}

}  // namespace ks
