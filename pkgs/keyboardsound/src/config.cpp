#include "config.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

#ifndef KEYBOARDSOUND_DEFAULT_PROFILES_DIR
#define KEYBOARDSOUND_DEFAULT_PROFILES_DIR "/usr/local/share/keyboardsound/sounds/profiles"
#endif

#ifndef KEYBOARDSOUND_DEFAULT_MOUSE_DIR
#define KEYBOARDSOUND_DEFAULT_MOUSE_DIR "/usr/local/share/keyboardsound/sounds/mouse"
#endif

#ifndef KEYBOARDSOUND_DEFAULT_ICONS_DIR
#define KEYBOARDSOUND_DEFAULT_ICONS_DIR "/usr/local/share/keyboardsound/icons"
#endif

namespace ks {

namespace {

std::filesystem::path GetXdgConfigHome() {
  if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && xdg[0] != '\0') {
    return std::filesystem::path(xdg);
  }
  if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
    return std::filesystem::path(home) / ".config";
  }
  return std::filesystem::path("/tmp");
}

std::filesystem::path GetXdgRuntimeDir() {
  if (const char* rt = std::getenv("XDG_RUNTIME_DIR"); rt && rt[0] != '\0') {
    return std::filesystem::path(rt);
  }
  return std::filesystem::path("/tmp");
}

std::string Trim(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() &&
         (sv[start] == ' ' || sv[start] == '\t' || sv[start] == '\r' ||
          sv[start] == '\n')) {
    ++start;
  }
  std::size_t end = sv.size();
  while (end > start &&
         (sv[end - 1] == ' ' || sv[end - 1] == '\t' || sv[end - 1] == '\r' ||
          sv[end - 1] == '\n')) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

bool ParseBoolValue(const std::string& val, bool fallback) {
  const std::string lower = ToLowerAscii(val);
  if (lower == "1" || lower == "true" || lower == "on" || lower == "yes") {
    return true;
  }
  if (lower == "0" || lower == "false" || lower == "off" || lower == "no") {
    return false;
  }
  return fallback;
}

}  // namespace

std::filesystem::path DefaultConfigPath() {
  return GetXdgConfigHome() / "keyboardsound" / "settings.cfg";
}

std::filesystem::path DefaultCustomSoundsDir() {
  return GetXdgConfigHome() / "keyboardsound" / "sounds";
}

std::filesystem::path DefaultProfilesDir() {
  if (const char* env_dir = std::getenv("KEYBOARDSOUND_PROFILES_DIR");
      env_dir && env_dir[0] != '\0') {
    return std::filesystem::path(env_dir);
  }
  std::error_code ec;
  const std::filesystem::path compiled(KEYBOARDSOUND_DEFAULT_PROFILES_DIR);
  if (std::filesystem::is_directory(compiled, ec)) {
    return compiled;
  }
  const std::filesystem::path local_rel("sounds/profiles");
  if (std::filesystem::is_directory(local_rel, ec)) {
    return std::filesystem::absolute(local_rel, ec);
  }
  const std::filesystem::path parent_rel("../sounds/profiles");
  if (std::filesystem::is_directory(parent_rel, ec)) {
    return std::filesystem::absolute(parent_rel, ec);
  }
  return compiled;
}

std::filesystem::path DefaultMouseDir() {
  if (const char* env_dir = std::getenv("KEYBOARDSOUND_MOUSE_DIR");
      env_dir && env_dir[0] != '\0') {
    return std::filesystem::path(env_dir);
  }
  std::error_code ec;
  const std::filesystem::path compiled(KEYBOARDSOUND_DEFAULT_MOUSE_DIR);
  if (std::filesystem::is_directory(compiled, ec)) {
    return compiled;
  }
  const std::filesystem::path local_rel("sounds/mouse");
  if (std::filesystem::is_directory(local_rel, ec)) {
    return std::filesystem::absolute(local_rel, ec);
  }
  const std::filesystem::path parent_rel("../sounds/mouse");
  if (std::filesystem::is_directory(parent_rel, ec)) {
    return std::filesystem::absolute(parent_rel, ec);
  }
  return compiled;
}

std::filesystem::path DefaultIconsDir() {
  if (const char* env_dir = std::getenv("KEYBOARDSOUND_ICONS_DIR");
      env_dir && env_dir[0] != '\0') {
    return std::filesystem::path(env_dir);
  }
  std::error_code ec;
  const std::filesystem::path compiled(KEYBOARDSOUND_DEFAULT_ICONS_DIR);
  if (std::filesystem::is_directory(compiled, ec)) {
    return compiled;
  }
  const std::filesystem::path local_rel("icons");
  if (std::filesystem::is_directory(local_rel, ec)) {
    return std::filesystem::absolute(local_rel, ec);
  }
  const std::filesystem::path linux_rel("linux/icons");
  if (std::filesystem::is_directory(linux_rel, ec)) {
    return std::filesystem::absolute(linux_rel, ec);
  }
  return compiled;
}

std::filesystem::path DefaultSocketPath() {
  return GetXdgRuntimeDir() / "keyboardsound.sock";
}

std::filesystem::path DefaultLockPath() {
  return GetXdgRuntimeDir() / "keyboardsound.lock";
}

bool LoadConfig(const std::filesystem::path& config_path, AppConfig& cfg) {
  std::ifstream is(config_path);
  if (!is) {
    return false;
  }

  std::string line;
  while (std::getline(is, line)) {
    const auto sep = line.find('=');
    if (sep == std::string::npos || sep == 0) continue;
    const std::string key = Trim(std::string_view(line).substr(0, sep));
    const std::string val = Trim(std::string_view(line).substr(sep + 1));

    if (key == "KeyPress") {
      cfg.key_press = ParseBoolValue(val, cfg.key_press);
    } else if (key == "KeyHold") {
      const std::string lower = ToLowerAscii(val);
      if (lower == "0" || lower == "false" || lower == "off" || lower == "none") {
        cfg.key_hold = KeyHoldMode::Off;
      } else if (lower == "backspace" || lower == "bs" || lower == "backspace-only") {
        cfg.key_hold = KeyHoldMode::BackspaceOnly;
      } else if (lower == "1" || lower == "2" || lower == "all" || lower == "on" || lower == "true") {
        cfg.key_hold = KeyHoldMode::All;
      }
    } else if (key == "KeyUp") {
      cfg.key_up = ParseBoolValue(val, cfg.key_up);
    } else if (key == "MouseClick") {
      cfg.mouse_click = ParseBoolValue(val, cfg.mouse_click);
    } else if (key == "Muted") {
      cfg.muted = ParseBoolValue(val, cfg.muted);
    } else if (key == "Volume") {
      try {
        cfg.volume = std::clamp(std::stoi(val), 0, kMaxVolumePercent);
      } catch (...) {
      }
    } else if (key == "Profile") {
      if (auto parsed = ParseProfile(val); parsed.has_value()) {
        cfg.profile = *parsed;
      }
    } else if (key == "MouseProfile") {
      if (auto parsed = ParseMouseProfile(val); parsed.has_value()) {
        cfg.mouse_profile = *parsed;
      }
    }
  }
  return true;
}

bool SaveConfigAtomic(const std::filesystem::path& config_path,
                      const AppConfig& cfg) {
  std::error_code ec;
  if (config_path.has_parent_path()) {
    std::filesystem::create_directories(config_path.parent_path(), ec);
    if (ec) return false;
  }

  std::filesystem::path tmp_path = config_path;
  tmp_path += ".tmp";

  {
    std::ofstream os(tmp_path, std::ios::trunc);
    if (!os) return false;
    os << "KeyPress=" << (cfg.key_press ? "1" : "0") << "\n";
    os << "KeyHold=" << KeyHoldModeSlug(cfg.key_hold) << "\n";
    os << "KeyUp=" << (cfg.key_up ? "1" : "0") << "\n";
    os << "MouseClick=" << (cfg.mouse_click ? "1" : "0") << "\n";
    os << "Muted=" << (cfg.muted ? "1" : "0") << "\n";
    os << "Volume=" << std::clamp(cfg.volume, 0, kMaxVolumePercent) << "\n";
    os << "Profile=" << GetProfileInfo(cfg.profile).slug << "\n";
    os << "MouseProfile=" << GetMouseProfileInfo(cfg.mouse_profile).slug << "\n";
    os.flush();
    if (!os) return false;
  }

  std::filesystem::rename(tmp_path, config_path, ec);
  if (ec) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
  return true;
}

}  // namespace ks
