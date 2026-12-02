#pragma once

#include <array>
#include <cctype>
#include <cstdint>
#include <linux/input-event-codes.h>
#include <optional>
#include <string>
#include <string_view>

namespace ks {

inline constexpr int kSampleRate = 48000;
inline constexpr std::size_t kSoundKindCount = 15;
inline constexpr std::size_t kProfileCount = 6;
inline constexpr std::size_t kMaxWavDurationSamples = kSampleRate * 2;

enum class SoundKind : int {
  KeyDown = 0,
  KeySpecial = 1,
  KeyBackspace = 2,
  KeySpace = 3,
  KeyHold = 4,
  KeyUp = 5,
  KeySpecialUp = 6,
  KeyBackspaceUp = 7,
  KeySpaceUp = 8,
  MouseLeft = 9,
  MouseRight = 10,
  MouseMiddle = 11,
  MouseLeftUp = 12,
  MouseRightUp = 13,
  MouseMiddleUp = 14,
};

inline constexpr std::array<const char*, kSoundKindCount> kSoundFileNames = {
    "key_down.wav",
    "key_special.wav",
    "key_backspace.wav",
    "key_space.wav",
    "key_hold.wav",
    "key_up.wav",
    "key_special_up.wav",
    "key_backspace_up.wav",
    "key_space_up.wav",
    "mouse_left.wav",
    "mouse_right.wav",
    "mouse_middle.wav",
    "mouse_left_up.wav",
    "mouse_right_up.wav",
    "mouse_middle_up.wav",
};

inline const char* GetSoundFileName(SoundKind kind) {
  const auto idx = static_cast<std::size_t>(kind);
  return idx < kSoundFileNames.size() ? kSoundFileNames[idx] : kSoundFileNames[0];
}

enum class SoundProfile : int {
  HayyothMastered = 0,
  Rainy75 = 1,
  LubedTactile = 2,
  DeepThocky = 3,
  HhkbTopre = 4,
  CustomWav = 5,
};

struct ProfileInfo {
  SoundProfile profile;
  const char* slug;
  const char* folder;
  const char* display_name;
};

inline constexpr std::array<ProfileInfo, kProfileCount> kProfiles = {{
    {SoundProfile::HayyothMastered, "hayyoth", "hayyoth",
     "Hayyoth - Studio Mastered"},
    {SoundProfile::Rainy75, "rainy-75", "rainy-75",
     "Rainy 75 - Creamy Thock"},
    {SoundProfile::LubedTactile, "lubed-tactile", "lubed-tactile",
     "Ikki68 Aurora - Lubed Tactile"},
    {SoundProfile::DeepThocky, "thocky", "thocky",
     "Deep Thocky Custom"},
    {SoundProfile::HhkbTopre, "topre", "topre",
     "HHKB Topre - Silent Capacitive"},
    {SoundProfile::CustomWav, "custom", "",
     "Custom WAV (~/.config/keyboardsound/sounds/)"},
}};

inline const ProfileInfo& GetProfileInfo(SoundProfile profile) {
  const auto idx = static_cast<std::size_t>(profile);
  return idx < kProfiles.size() ? kProfiles[idx] : kProfiles[1];
}

inline std::string ToLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

inline std::optional<SoundProfile> ParseProfile(std::string_view input) {
  const std::string lower = ToLowerAscii(input);
  if (lower == "0" || lower == "hayyoth" || lower == "hayyoth-mastered") {
    return SoundProfile::HayyothMastered;
  }
  if (lower == "1" || lower == "rainy-75" || lower == "rainy75" || lower == "rainy") {
    return SoundProfile::Rainy75;
  }
  if (lower == "2" || lower == "lubed-tactile" || lower == "lubed" || lower == "ikki68") {
    return SoundProfile::LubedTactile;
  }
  if (lower == "3" || lower == "thocky" || lower == "deep-thocky") {
    return SoundProfile::DeepThocky;
  }
  if (lower == "4" || lower == "topre" || lower == "hhkb" || lower == "hhkb-topre") {
    return SoundProfile::HhkbTopre;
  }
  if (lower == "5" || lower == "custom" || lower == "custom-wav") {
    return SoundProfile::CustomWav;
  }
  return std::nullopt;
}

// First-run defaults mirror /home/dk/dev/KeyboardSound/settings.cfg
struct AppConfig {
  bool key_press = true;
  bool key_hold = false;
  bool key_up = true;
  bool mouse_click = true;
  bool muted = false;
  int volume = 71;
  SoundProfile profile = SoundProfile::Rainy75;
};

inline std::string KeyCodeName(std::uint16_t code) {
  switch (code) {
    case KEY_ESC: return "ESC";
    case KEY_1: return "1";
    case KEY_2: return "2";
    case KEY_3: return "3";
    case KEY_4: return "4";
    case KEY_5: return "5";
    case KEY_6: return "6";
    case KEY_7: return "7";
    case KEY_8: return "8";
    case KEY_9: return "9";
    case KEY_0: return "0";
    case KEY_MINUS: return "MINUS";
    case KEY_EQUAL: return "EQUAL";
    case KEY_BACKSPACE: return "BACKSPACE";
    case KEY_TAB: return "TAB";
    case KEY_Q: return "Q";
    case KEY_W: return "W";
    case KEY_E: return "E";
    case KEY_R: return "R";
    case KEY_T: return "T";
    case KEY_Y: return "Y";
    case KEY_U: return "U";
    case KEY_I: return "I";
    case KEY_O: return "O";
    case KEY_P: return "P";
    case KEY_LEFTBRACE: return "LBRACE";
    case KEY_RIGHTBRACE: return "RBRACE";
    case KEY_ENTER: return "ENTER";
    case KEY_LEFTCTRL: return "LCTRL";
    case KEY_A: return "A";
    case KEY_S: return "S";
    case KEY_D: return "D";
    case KEY_F: return "F";
    case KEY_G: return "G";
    case KEY_H: return "H";
    case KEY_J: return "J";
    case KEY_K: return "K";
    case KEY_L: return "L";
    case KEY_SEMICOLON: return "SEMICOLON";
    case KEY_APOSTROPHE: return "APOSTROPHE";
    case KEY_GRAVE: return "GRAVE";
    case KEY_LEFTSHIFT: return "LSHIFT";
    case KEY_BACKSLASH: return "BACKSLASH";
    case KEY_Z: return "Z";
    case KEY_X: return "X";
    case KEY_C: return "C";
    case KEY_V: return "V";
    case KEY_B: return "B";
    case KEY_N: return "N";
    case KEY_M: return "M";
    case KEY_COMMA: return "COMMA";
    case KEY_DOT: return "DOT";
    case KEY_SLASH: return "SLASH";
    case KEY_RIGHTSHIFT: return "RSHIFT";
    case KEY_KPASTERISK: return "KP_*";
    case KEY_LEFTALT: return "LALT";
    case KEY_SPACE: return "SPACE";
    case KEY_CAPSLOCK: return "CAPSLOCK";
    case KEY_F1: return "F1";
    case KEY_F2: return "F2";
    case KEY_F3: return "F3";
    case KEY_F4: return "F4";
    case KEY_F5: return "F5";
    case KEY_F6: return "F6";
    case KEY_F7: return "F7";
    case KEY_F8: return "F8";
    case KEY_F9: return "F9";
    case KEY_F10: return "F10";
    case KEY_NUMLOCK: return "NUMLOCK";
    case KEY_SCROLLLOCK: return "SCROLLLOCK";
    case KEY_KP7: return "KP_7";
    case KEY_KP8: return "KP_8";
    case KEY_KP9: return "KP_9";
    case KEY_KPMINUS: return "KP_-";
    case KEY_KP4: return "KP_4";
    case KEY_KP5: return "KP_5";
    case KEY_KP6: return "KP_6";
    case KEY_KPPLUS: return "KP_+";
    case KEY_KP1: return "KP_1";
    case KEY_KP2: return "KP_2";
    case KEY_KP3: return "KP_3";
    case KEY_KP0: return "KP_0";
    case KEY_KPDOT: return "KP_.";
    case KEY_F11: return "F11";
    case KEY_F12: return "F12";
    case KEY_KPENTER: return "KP_ENTER";
    case KEY_RIGHTCTRL: return "RCTRL";
    case KEY_KPSLASH: return "KP_/";
    case KEY_SYSRQ: return "PRINT";
    case KEY_RIGHTALT: return "RALT";
    case KEY_HOME: return "HOME";
    case KEY_UP: return "UP";
    case KEY_PAGEUP: return "PAGEUP";
    case KEY_LEFT: return "LEFT";
    case KEY_RIGHT: return "RIGHT";
    case KEY_END: return "END";
    case KEY_DOWN: return "DOWN";
    case KEY_PAGEDOWN: return "PAGEDOWN";
    case KEY_INSERT: return "INSERT";
    case KEY_DELETE: return "DELETE";
    case KEY_MUTE: return "MUTE";
    case KEY_VOLUMEDOWN: return "VOLDOWN";
    case KEY_VOLUMEUP: return "VOLUP";
    case KEY_LEFTMETA: return "SUPER_L";
    case KEY_RIGHTMETA: return "SUPER_R";
    case KEY_COMPOSE: return "MENU";
    case BTN_LEFT: return "MOUSE_LEFT";
    case BTN_RIGHT: return "MOUSE_RIGHT";
    case BTN_MIDDLE: return "MOUSE_MIDDLE";
    default: return "KEY_" + std::to_string(code);
  }
}

}  // namespace ks
