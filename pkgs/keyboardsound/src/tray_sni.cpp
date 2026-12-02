#include "tray_sni.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <poll.h>
#include <sys/epoll.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace ks {

namespace {

constexpr int kPixmapSize = 24;
constexpr std::array<int, 7> kVolumePresets = {200, 150, 125, 100, 75, 50, 25};

struct MenuEntry {
  std::int32_t id = 0;
  std::string label;
  bool enabled = true;
  bool is_separator = false;
  bool has_children = false;
  std::vector<MenuEntry> children;
};

void FillRect(std::vector<std::uint8_t>& argb,
              int x0,
              int y0,
              int w,
              int h,
              std::uint8_t alpha) {
  for (int y = y0; y < y0 + h; ++y) {
    if (y < 0 || y >= kPixmapSize) continue;
    for (int x = x0; x < x0 + w; ++x) {
      if (x < 0 || x >= kPixmapSize) continue;
      const std::size_t idx =
          static_cast<std::size_t>((y * kPixmapSize + x) * 4);
      argb[idx + 0] = std::max(argb[idx + 0], alpha);
      argb[idx + 1] = 255;
      argb[idx + 2] = 255;
      argb[idx + 3] = 255;
    }
  }
}

void ClearRect(std::vector<std::uint8_t>& argb, int x0, int y0, int w, int h) {
  for (int y = y0; y < y0 + h; ++y) {
    if (y < 0 || y >= kPixmapSize) continue;
    for (int x = x0; x < x0 + w; ++x) {
      if (x < 0 || x >= kPixmapSize) continue;
      const std::size_t idx =
          static_cast<std::size_t>((y * kPixmapSize + x) * 4);
      argb[idx + 0] = 0;
      argb[idx + 1] = 0;
      argb[idx + 2] = 0;
      argb[idx + 3] = 0;
    }
  }
}

std::vector<std::uint8_t> BuildKeyboardPixmap(bool muted) {
  std::vector<std::uint8_t> argb(kPixmapSize * kPixmapSize * 4, 0);
  const std::uint8_t base_alpha = muted ? 125 : 255;

  // Rounded-looking keyboard body
  FillRect(argb, 2, 6, 20, 12, base_alpha);
  ClearRect(argb, 2, 6, 1, 1);
  ClearRect(argb, 21, 6, 1, 1);
  ClearRect(argb, 2, 17, 1, 1);
  ClearRect(argb, 21, 17, 1, 1);

  // Carve keycaps row 1, row 2, spacebar row
  for (int x = 4; x <= 18; x += 4) {
    ClearRect(argb, x, 8, 2, 2);
  }
  for (int x = 4; x <= 18; x += 4) {
    ClearRect(argb, x, 11, 2, 2);
  }
  ClearRect(argb, 4, 14, 3, 2);
  ClearRect(argb, 8, 14, 8, 2);
  ClearRect(argb, 17, 14, 3, 2);

  if (muted) {
    for (int i = 3; i <= 20; ++i) {
      const int y = 23 - i;
      FillRect(argb, i - 1, y, 2, 2, 255);
    }
  }
  return argb;
}

const char* ShortProfileLabel(SoundProfile p) {
  switch (p) {
    case SoundProfile::HayyothMastered: return "Hayyoth Mastered";
    case SoundProfile::Rainy75: return "Rainy 75";
    case SoundProfile::LubedTactile: return "Lubed Tactile";
    case SoundProfile::DeepThocky: return "Deep Thocky";
    case SoundProfile::HhkbTopre: return "HHKB Topre";
    case SoundProfile::CherryMxBlue: return "Cherry MX Blue";
    case SoundProfile::HolyPanda: return "Holy Panda";
    case SoundProfile::BlackInk: return "Gateron Black Ink";
    case SoundProfile::MarblyPeFoam: return "PE Foam Marbly";
    case SoundProfile::VintageTypewriter: return "Vintage Typewriter";
    case SoundProfile::SilentBoba: return "Silent Boba U4";
    case SoundProfile::CustomWav: return "Custom WAV";
  }
  return "Rainy 75";
}

const char* ShortMouseLabel(MouseProfile mp) {
  switch (mp) {
    case MouseProfile::Default: return "Standard Crisp";
    case MouseProfile::GamingOmron: return "Gaming Omron";
    case MouseProfile::SilentSoft: return "Silent Mute";
    case MouseProfile::CreamyThock: return "Creamy Thock";
    case MouseProfile::HeavyRetro: return "Heavy Retro";
    case MouseProfile::CrystalPop: return "Crystal Pop";
    case MouseProfile::CustomWav: return "Custom Mouse WAV";
  }
  return "Standard Crisp";
}

MenuEntry BuildMenuTree(const AppConfig& cfg) {
  MenuEntry root;
  root.id = 0;
  root.has_children = true;

  MenuEntry header;
  header.id = 1;
  header.enabled = false;
  header.label = cfg.muted
                     ? "KeyboardSound · Đang tắt"
                     : ("KeyboardSound · " + std::to_string(cfg.volume) + "%");
  root.children.push_back(std::move(header));

  MenuEntry mute_item;
  mute_item.id = 2;
  mute_item.label = cfg.muted ? "Bật âm thanh" : "Tạm tắt âm thanh";
  root.children.push_back(std::move(mute_item));

  MenuEntry sep1;
  sep1.id = 3;
  sep1.is_separator = true;
  root.children.push_back(std::move(sep1));

  // Submenu: Keyboard Profiles (100..111)
  MenuEntry profiles;
  profiles.id = 10;
  profiles.label = "Tiếng bàn phím";
  profiles.has_children = true;
  for (int i = 0; i < static_cast<int>(kProfileCount); ++i) {
    const auto prof = static_cast<SoundProfile>(i);
    const bool active = (cfg.profile == prof);
    MenuEntry p_entry;
    p_entry.id = 100 + i;
    p_entry.label =
        std::string(active ? "● " : "○ ") + ShortProfileLabel(prof);
    profiles.children.push_back(std::move(p_entry));
  }
  root.children.push_back(std::move(profiles));

  // Submenu: Mouse Profiles (150..156)
  MenuEntry mouse_profiles;
  mouse_profiles.id = 15;
  mouse_profiles.label = "Tiếng chuột";
  mouse_profiles.has_children = true;
  for (int i = 0; i < static_cast<int>(kMouseProfileCount); ++i) {
    const auto mp = static_cast<MouseProfile>(i);
    const bool active = (cfg.mouse_profile == mp);
    MenuEntry m_entry;
    m_entry.id = 150 + i;
    m_entry.label =
        std::string(active ? "● " : "○ ") + ShortMouseLabel(mp);
    mouse_profiles.children.push_back(std::move(m_entry));
  }
  root.children.push_back(std::move(mouse_profiles));

  // Submenu: Volume (201..216)
  MenuEntry volume;
  volume.id = 20;
  volume.label = "Âm lượng (" + std::to_string(cfg.volume) + "%)";
  volume.has_children = true;
  {
    MenuEntry up;
    up.id = 201;
    up.label = "+ Tăng 10%";
    volume.children.push_back(std::move(up));

    MenuEntry down;
    down.id = 202;
    down.label = "- Giảm 10%";
    volume.children.push_back(std::move(down));

    MenuEntry vsep;
    vsep.id = 203;
    vsep.is_separator = true;
    volume.children.push_back(std::move(vsep));

    for (std::size_t i = 0; i < kVolumePresets.size(); ++i) {
      const int pct = kVolumePresets[i];
      MenuEntry preset;
      preset.id = 210 + static_cast<std::int32_t>(i);
      preset.label = std::string(cfg.volume == pct ? "● " : "○ ") +
                     std::to_string(pct) + "%";
      volume.children.push_back(std::move(preset));
    }
  }
  root.children.push_back(std::move(volume));

  // Submenu: Events (301..312)
  MenuEntry events;
  events.id = 30;
  events.label = "Sự kiện âm thanh";
  events.has_children = true;
  {
    MenuEntry e1;
    e1.id = 301;
    e1.label = std::string(cfg.key_press ? "✓ " : "○ ") + "Gõ phím (Press)";
    events.children.push_back(std::move(e1));

    MenuEntry e3;
    e3.id = 303;
    e3.label = std::string(cfg.key_up ? "✓ " : "○ ") + "Nhả phím (Up)";
    events.children.push_back(std::move(e3));

    MenuEntry e4;
    e4.id = 304;
    e4.label = std::string(cfg.mouse_click ? "✓ " : "○ ") + "Click chuột";
    events.children.push_back(std::move(e4));

    MenuEntry esep;
    esep.id = 305;
    esep.is_separator = true;
    events.children.push_back(std::move(esep));

    MenuEntry h_off;
    h_off.id = 310;
    h_off.label = std::string(cfg.key_hold == KeyHoldMode::Off ? "● " : "○ ") +
                  "Giữ phím: Tắt";
    events.children.push_back(std::move(h_off));

    MenuEntry h_bs;
    h_bs.id = 311;
    h_bs.label =
        std::string(cfg.key_hold == KeyHoldMode::BackspaceOnly ? "● " : "○ ") +
        "Giữ phím: Backspace";
    events.children.push_back(std::move(h_bs));

    MenuEntry h_all;
    h_all.id = 312;
    h_all.label = std::string(cfg.key_hold == KeyHoldMode::All ? "● " : "○ ") +
                  "Giữ phím: Tất cả";
    events.children.push_back(std::move(h_all));
  }
  root.children.push_back(std::move(events));

  MenuEntry sep2;
  sep2.id = 4;
  sep2.is_separator = true;
  root.children.push_back(std::move(sep2));

  MenuEntry preview;
  preview.id = 40;
  preview.label = "Nghe thử";
  root.children.push_back(std::move(preview));

  MenuEntry open_dir;
  open_dir.id = 41;
  open_dir.label = "Mở thư mục WAV";
  root.children.push_back(std::move(open_dir));

  MenuEntry reload_wav;
  reload_wav.id = 42;
  reload_wav.label = "Nạp lại Custom WAV";
  root.children.push_back(std::move(reload_wav));

  return root;
}

const MenuEntry* FindEntryById(const MenuEntry& node, std::int32_t id) {
  if (node.id == id) return &node;
  for (const auto& child : node.children) {
    if (const MenuEntry* found = FindEntryById(child, id)) {
      return found;
    }
  }
  return nullptr;
}

bool WantsProp(const std::vector<std::string>& filter, const char* name) {
  if (filter.empty()) return true;
  return std::find(filter.begin(), filter.end(), name) != filter.end();
}

int AppendDictString(sd_bus_message* m, const char* key, const char* val) {
  int r = sd_bus_message_open_container(m, 'e', "sv");
  if (r < 0) return r;
  r = sd_bus_message_append_basic(m, 's', key);
  if (r < 0) return r;
  r = sd_bus_message_open_container(m, 'v', "s");
  if (r < 0) return r;
  r = sd_bus_message_append_basic(m, 's', val);
  if (r < 0) return r;
  r = sd_bus_message_close_container(m);
  if (r < 0) return r;
  return sd_bus_message_close_container(m);
}

int AppendDictBool(sd_bus_message* m, const char* key, bool bval) {
  int b = bval ? 1 : 0;
  int r = sd_bus_message_open_container(m, 'e', "sv");
  if (r < 0) return r;
  r = sd_bus_message_append_basic(m, 's', key);
  if (r < 0) return r;
  r = sd_bus_message_open_container(m, 'v', "b");
  if (r < 0) return r;
  r = sd_bus_message_append_basic(m, 'b', &b);
  if (r < 0) return r;
  r = sd_bus_message_close_container(m);
  if (r < 0) return r;
  return sd_bus_message_close_container(m);
}

int AppendMenuEntryProps(sd_bus_message* m,
                         const MenuEntry& entry,
                         const std::vector<std::string>& filter) {
  int r = sd_bus_message_open_container(m, 'a', "{sv}");
  if (r < 0) return r;

  if (entry.is_separator) {
    if (WantsProp(filter, "type")) {
      r = AppendDictString(m, "type", "separator");
      if (r < 0) return r;
    }
    if (WantsProp(filter, "visible")) {
      r = AppendDictBool(m, "visible", true);
      if (r < 0) return r;
    }
    return sd_bus_message_close_container(m);
  }

  if (entry.id != 0 && WantsProp(filter, "label")) {
    r = AppendDictString(m, "label", entry.label.c_str());
    if (r < 0) return r;
  }
  if (WantsProp(filter, "enabled")) {
    r = AppendDictBool(m, "enabled", entry.enabled);
    if (r < 0) return r;
  }
  if (WantsProp(filter, "visible")) {
    r = AppendDictBool(m, "visible", true);
    if (r < 0) return r;
  }
  if (entry.has_children && WantsProp(filter, "children-display")) {
    r = AppendDictString(m, "children-display", "submenu");
    if (r < 0) return r;
  }

  return sd_bus_message_close_container(m);
}

int AppendMenuLayoutNode(sd_bus_message* m,
                         const MenuEntry& entry,
                         std::int32_t depth,
                         const std::vector<std::string>& filter) {
  int r = sd_bus_message_open_container(m, 'r', "ia{sv}av");
  if (r < 0) return r;

  r = sd_bus_message_append_basic(m, 'i', &entry.id);
  if (r < 0) return r;

  r = AppendMenuEntryProps(m, entry, filter);
  if (r < 0) return r;

  r = sd_bus_message_open_container(m, 'a', "v");
  if (r < 0) return r;

  if (depth != 0 && !entry.children.empty()) {
    const std::int32_t next_depth = (depth < 0) ? -1 : (depth - 1);
    for (const auto& child : entry.children) {
      r = sd_bus_message_open_container(m, 'v', "(ia{sv}av)");
      if (r < 0) return r;
      r = AppendMenuLayoutNode(m, child, next_depth, filter);
      if (r < 0) return r;
      r = sd_bus_message_close_container(m);
      if (r < 0) return r;
    }
  }

  r = sd_bus_message_close_container(m);
  if (r < 0) return r;

  return sd_bus_message_close_container(m);
}

int AppendPixmapArray(sd_bus_message* m, const std::vector<std::uint8_t>& argb) {
  int r = sd_bus_message_open_container(m, 'a', "(iiay)");
  if (r < 0) return r;

  if (!argb.empty()) {
    r = sd_bus_message_open_container(m, 'r', "iiay");
    if (r < 0) return r;
    std::int32_t w = kPixmapSize;
    std::int32_t h = kPixmapSize;
    r = sd_bus_message_append_basic(m, 'i', &w);
    if (r < 0) return r;
    r = sd_bus_message_append_basic(m, 'i', &h);
    if (r < 0) return r;
    r = sd_bus_message_append_array(m, 'y', argb.data(), argb.size());
    if (r < 0) return r;
    r = sd_bus_message_close_container(m);
    if (r < 0) return r;
  }

  return sd_bus_message_close_container(m);
}

void DispatchMenuClick(TraySni* tray, std::int32_t item_id) {
  const auto& cb = tray->Callbacks();
  const AppConfig cfg = tray->CurrentConfig();

  if (item_id == 2) {
    if (cb.on_toggle_mute) cb.on_toggle_mute();
    return;
  }
  if (item_id >= 100 && item_id < 100 + static_cast<std::int32_t>(kProfileCount)) {
    if (cb.on_set_profile) {
      cb.on_set_profile(static_cast<SoundProfile>(item_id - 100));
    }
    return;
  }
  if (item_id >= 150 &&
      item_id < 150 + static_cast<std::int32_t>(kMouseProfileCount)) {
    if (cb.on_set_mouse_profile) {
      cb.on_set_mouse_profile(static_cast<MouseProfile>(item_id - 150));
    }
    return;
  }
  if (item_id == 201) {
    if (cb.on_adjust_volume) cb.on_adjust_volume(10);
    return;
  }
  if (item_id == 202) {
    if (cb.on_adjust_volume) cb.on_adjust_volume(-10);
    return;
  }
  if (item_id >= 210 &&
      item_id < 210 + static_cast<std::int32_t>(kVolumePresets.size())) {
    if (cb.on_set_volume) {
      cb.on_set_volume(kVolumePresets[static_cast<std::size_t>(item_id - 210)]);
    }
    return;
  }
  if (item_id == 301) {
    if (cb.on_set_event_toggle) cb.on_set_event_toggle("keypress", !cfg.key_press);
    return;
  }
  if (item_id == 303) {
    if (cb.on_set_event_toggle) cb.on_set_event_toggle("keyup", !cfg.key_up);
    return;
  }
  if (item_id == 304) {
    if (cb.on_set_event_toggle) {
      cb.on_set_event_toggle("mouseclick", !cfg.mouse_click);
    }
    return;
  }
  if (item_id == 310) {
    if (cb.on_set_key_hold_mode) cb.on_set_key_hold_mode(KeyHoldMode::Off);
    return;
  }
  if (item_id == 311) {
    if (cb.on_set_key_hold_mode) {
      cb.on_set_key_hold_mode(KeyHoldMode::BackspaceOnly);
    }
    return;
  }
  if (item_id == 312) {
    if (cb.on_set_key_hold_mode) cb.on_set_key_hold_mode(KeyHoldMode::All);
    return;
  }
  if (item_id == 40) {
    if (cb.on_preview) cb.on_preview();
    return;
  }
  if (item_id == 41) {
    if (cb.on_open_sounds_dir) cb.on_open_sounds_dir();
    return;
  }
  if (item_id == 42) {
    if (cb.on_reload_custom) cb.on_reload_custom();
    return;
  }
}

// ── org.kde.StatusNotifierItem callbacks ────────────────────────────────────

int SniPropGetString(sd_bus* /*bus*/,
                     const char* /*path*/,
                     const char* /*interface*/,
                     const char* property,
                     sd_bus_message* reply,
                     void* userdata,
                     sd_bus_error* /*error*/) {
  auto* tray = static_cast<TraySni*>(userdata);
  const AppConfig cfg = tray->CurrentConfig();

  if (std::strcmp(property, "Category") == 0) {
    return sd_bus_message_append_basic(reply, 's', "ApplicationStatus");
  }
  if (std::strcmp(property, "Id") == 0) {
    return sd_bus_message_append_basic(reply, 's', "keyboardsound");
  }
  if (std::strcmp(property, "Title") == 0) {
    return sd_bus_message_append_basic(reply, 's', "KeyboardSound");
  }
  if (std::strcmp(property, "Status") == 0) {
    return sd_bus_message_append_basic(reply, 's', "Active");
  }
  if (std::strcmp(property, "IconName") == 0) {
    return sd_bus_message_append_basic(
        reply, 's', tray->CurrentIconPath(cfg.muted).c_str());
  }
  if (std::strcmp(property, "IconThemePath") == 0 ||
      std::strcmp(property, "OverlayIconName") == 0 ||
      std::strcmp(property, "AttentionIconName") == 0 ||
      std::strcmp(property, "AttentionMovieName") == 0) {
    return sd_bus_message_append_basic(reply, 's', "");
  }
  if (std::strcmp(property, "Menu") == 0) {
    return sd_bus_message_append_basic(reply, 'o', "/MenuBar");
  }
  if (std::strcmp(property, "WindowId") == 0) {
    std::int32_t wid = 0;
    return sd_bus_message_append_basic(reply, 'i', &wid);
  }
  if (std::strcmp(property, "ItemIsMenu") == 0) {
    int is_menu = 1;
    return sd_bus_message_append_basic(reply, 'b', &is_menu);
  }
  if (std::strcmp(property, "IconPixmap") == 0) {
    return AppendPixmapArray(reply, tray->CurrentPixmapBytes(cfg.muted));
  }
  if (std::strcmp(property, "OverlayIconPixmap") == 0 ||
      std::strcmp(property, "AttentionIconPixmap") == 0) {
    return AppendPixmapArray(reply, {});
  }
  if (std::strcmp(property, "ToolTip") == 0) {
    const std::string& icon_path = tray->CurrentIconPath(cfg.muted);
    const std::string desc =
        std::string(ShortProfileLabel(cfg.profile)) + " + " +
        ShortMouseLabel(cfg.mouse_profile) + " · " +
        std::to_string(cfg.volume) + "% · " +
        (cfg.muted ? "Đang tắt (Ctrl+Shift+M)" : "Đang bật");
    int r = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss");
    if (r < 0) return r;
    r = sd_bus_message_append_basic(reply, 's', icon_path.c_str());
    if (r < 0) return r;
    r = AppendPixmapArray(reply, {});
    if (r < 0) return r;
    r = sd_bus_message_append_basic(reply, 's', "KeyboardSound");
    if (r < 0) return r;
    r = sd_bus_message_append_basic(reply, 's', desc.c_str());
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
  }

  return -ENOENT;
}

int SniActivate(sd_bus_message* m, void* /*userdata*/, sd_bus_error* /*err*/) {
  return sd_bus_reply_method_return(m, "");
}

int SniSecondaryActivate(sd_bus_message* m,
                         void* userdata,
                         sd_bus_error* /*err*/) {
  auto* tray = static_cast<TraySni*>(userdata);
  if (tray->Callbacks().on_toggle_mute) {
    tray->Callbacks().on_toggle_mute();
  }
  return sd_bus_reply_method_return(m, "");
}

int SniScroll(sd_bus_message* m, void* userdata, sd_bus_error* /*err*/) {
  auto* tray = static_cast<TraySni*>(userdata);
  std::int32_t delta = 0;
  const char* orientation = nullptr;
  int r = sd_bus_message_read(m, "is", &delta, &orientation);
  if (r < 0) return r;

  if (orientation && std::strcmp(orientation, "horizontal") != 0 && delta != 0) {
    if (tray->Callbacks().on_adjust_volume) {
      tray->Callbacks().on_adjust_volume(delta > 0 ? 5 : -5);
    }
  }
  return sd_bus_reply_method_return(m, "");
}

const sd_bus_vtable kSniVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("WindowId", "i", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IconThemePath", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconName", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconName", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionMovieName", "s", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("ItemIsMenu", "b", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", SniPropGetString, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("ContextMenu", "ii", "", SniActivate,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Activate", "ii", "", SniActivate,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", SniSecondaryActivate,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Scroll", "is", "", SniScroll, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NewTitle", "", 0),
    SD_BUS_SIGNAL("NewIcon", "", 0),
    SD_BUS_SIGNAL("NewAttentionIcon", "", 0),
    SD_BUS_SIGNAL("NewOverlayIcon", "", 0),
    SD_BUS_SIGNAL("NewToolTip", "", 0),
    SD_BUS_SIGNAL("NewStatus", "s", 0),
    SD_BUS_VTABLE_END,
};

// ── com.canonical.dbusmenu callbacks ────────────────────────────────────────

int MenuPropGet(sd_bus* /*bus*/,
                const char* /*path*/,
                const char* /*interface*/,
                const char* property,
                sd_bus_message* reply,
                void* /*userdata*/,
                sd_bus_error* /*error*/) {
  if (std::strcmp(property, "Version") == 0) {
    std::uint32_t ver = 3;
    return sd_bus_message_append_basic(reply, 'u', &ver);
  }
  if (std::strcmp(property, "TextDirection") == 0) {
    return sd_bus_message_append_basic(reply, 's', "ltr");
  }
  if (std::strcmp(property, "Status") == 0) {
    return sd_bus_message_append_basic(reply, 's', "normal");
  }
  if (std::strcmp(property, "IconThemePath") == 0) {
    int r = sd_bus_message_open_container(reply, 'a', "s");
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
  }
  return -ENOENT;
}

int ReadStringArray(sd_bus_message* m, std::vector<std::string>& out) {
  int r = sd_bus_message_enter_container(m, 'a', "s");
  if (r < 0) return r;
  const char* s = nullptr;
  while ((r = sd_bus_message_read_basic(m, 's', &s)) > 0) {
    out.emplace_back(s ? s : "");
  }
  if (r < 0) return r;
  return sd_bus_message_exit_container(m);
}

int MenuGetLayout(sd_bus_message* m, void* userdata, sd_bus_error* error) {
  auto* tray = static_cast<TraySni*>(userdata);

  std::int32_t parent_id = 0;
  std::int32_t recursion_depth = -1;
  int r = sd_bus_message_read(m, "ii", &parent_id, &recursion_depth);
  if (r < 0) return r;

  std::vector<std::string> prop_names;
  r = ReadStringArray(m, prop_names);
  if (r < 0) return r;

  const MenuEntry tree = BuildMenuTree(tray->CurrentConfig());
  const MenuEntry* target = FindEntryById(tree, parent_id);
  if (!target) {
    return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS,
                             "Unknown menu item id %d", parent_id);
  }

  sd_bus_message* reply = nullptr;
  r = sd_bus_message_new_method_return(m, &reply);
  if (r < 0) return r;

  const std::uint32_t rev = tray->Revision();
  r = sd_bus_message_append_basic(reply, 'u', &rev);
  if (r >= 0) {
    r = AppendMenuLayoutNode(reply, *target, recursion_depth, prop_names);
  }
  if (r >= 0) {
    r = sd_bus_send(sd_bus_message_get_bus(m), reply, nullptr);
  }
  sd_bus_message_unref(reply);
  return r < 0 ? r : 1;
}

int MenuGetGroupProperties(sd_bus_message* m,
                           void* userdata,
                           sd_bus_error* /*error*/) {
  auto* tray = static_cast<TraySni*>(userdata);

  std::vector<std::int32_t> ids;
  int r = sd_bus_message_enter_container(m, 'a', "i");
  if (r < 0) return r;
  std::int32_t id = 0;
  while ((r = sd_bus_message_read_basic(m, 'i', &id)) > 0) {
    ids.push_back(id);
  }
  if (r < 0) return r;
  r = sd_bus_message_exit_container(m);
  if (r < 0) return r;

  std::vector<std::string> prop_names;
  r = ReadStringArray(m, prop_names);
  if (r < 0) return r;

  const MenuEntry tree = BuildMenuTree(tray->CurrentConfig());

  sd_bus_message* reply = nullptr;
  r = sd_bus_message_new_method_return(m, &reply);
  if (r < 0) return r;

  r = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
  if (r >= 0) {
    for (std::int32_t req_id : ids) {
      const MenuEntry* entry = FindEntryById(tree, req_id);
      if (!entry) continue;
      r = sd_bus_message_open_container(reply, 'r', "ia{sv}");
      if (r < 0) break;
      r = sd_bus_message_append_basic(reply, 'i', &entry->id);
      if (r < 0) break;
      r = AppendMenuEntryProps(reply, *entry, prop_names);
      if (r < 0) break;
      r = sd_bus_message_close_container(reply);
      if (r < 0) break;
    }
    if (r >= 0) {
      r = sd_bus_message_close_container(reply);
    }
  }

  if (r >= 0) {
    r = sd_bus_send(sd_bus_message_get_bus(m), reply, nullptr);
  }
  sd_bus_message_unref(reply);
  return r < 0 ? r : 1;
}

int MenuGetProperty(sd_bus_message* m, void* userdata, sd_bus_error* error) {
  auto* tray = static_cast<TraySni*>(userdata);

  std::int32_t id = 0;
  const char* name = nullptr;
  int r = sd_bus_message_read(m, "is", &id, &name);
  if (r < 0) return r;

  const MenuEntry tree = BuildMenuTree(tray->CurrentConfig());
  const MenuEntry* entry = FindEntryById(tree, id);
  if (!entry || !name) {
    return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS,
                             "Unknown property");
  }

  sd_bus_message* reply = nullptr;
  r = sd_bus_message_new_method_return(m, &reply);
  if (r < 0) return r;

  auto send_str = [&](const char* val) {
    int rr = sd_bus_message_open_container(reply, 'v', "s");
    if (rr >= 0) rr = sd_bus_message_append_basic(reply, 's', val);
    if (rr >= 0) rr = sd_bus_message_close_container(reply);
    return rr;
  };
  auto send_bool = [&](bool val) {
    int bv = val ? 1 : 0;
    int rr = sd_bus_message_open_container(reply, 'v', "b");
    if (rr >= 0) rr = sd_bus_message_append_basic(reply, 'b', &bv);
    if (rr >= 0) rr = sd_bus_message_close_container(reply);
    return rr;
  };

  if (std::strcmp(name, "label") == 0) {
    r = send_str(entry->label.c_str());
  } else if (std::strcmp(name, "enabled") == 0) {
    r = send_bool(entry->enabled);
  } else if (std::strcmp(name, "visible") == 0) {
    r = send_bool(true);
  } else if (std::strcmp(name, "type") == 0 && entry->is_separator) {
    r = send_str("separator");
  } else if (std::strcmp(name, "children-display") == 0 &&
             entry->has_children) {
    r = send_str("submenu");
  } else {
    sd_bus_message_unref(reply);
    return sd_bus_error_setf(error, SD_BUS_ERROR_UNKNOWN_PROPERTY,
                             "Unknown property %s", name);
  }

  if (r >= 0) {
    r = sd_bus_send(sd_bus_message_get_bus(m), reply, nullptr);
  }
  sd_bus_message_unref(reply);
  return r < 0 ? r : 1;
}

int MenuEvent(sd_bus_message* m, void* userdata, sd_bus_error* /*error*/) {
  auto* tray = static_cast<TraySni*>(userdata);

  std::int32_t id = 0;
  const char* event_id = nullptr;
  std::uint32_t timestamp = 0;

  int r = sd_bus_message_read(m, "is", &id, &event_id);
  if (r < 0) return r;
  r = sd_bus_message_skip(m, "v");
  if (r < 0) return r;
  r = sd_bus_message_read_basic(m, 'u', &timestamp);
  if (r < 0) return r;

  if (event_id && std::strcmp(event_id, "clicked") == 0) {
    DispatchMenuClick(tray, id);
  }

  return sd_bus_reply_method_return(m, "");
}

int MenuEventGroup(sd_bus_message* m,
                   void* userdata,
                   sd_bus_error* /*error*/) {
  auto* tray = static_cast<TraySni*>(userdata);

  int r = sd_bus_message_enter_container(m, 'a', "(isvu)");
  if (r < 0) return r;

  while ((r = sd_bus_message_enter_container(m, 'r', "isvu")) > 0) {
    std::int32_t id = 0;
    const char* event_id = nullptr;
    std::uint32_t timestamp = 0;

    r = sd_bus_message_read(m, "is", &id, &event_id);
    if (r < 0) return r;
    r = sd_bus_message_skip(m, "v");
    if (r < 0) return r;
    r = sd_bus_message_read_basic(m, 'u', &timestamp);
    if (r < 0) return r;
    r = sd_bus_message_exit_container(m);
    if (r < 0) return r;

    if (event_id && std::strcmp(event_id, "clicked") == 0) {
      DispatchMenuClick(tray, id);
    }
  }
  if (r < 0) return r;
  r = sd_bus_message_exit_container(m);
  if (r < 0) return r;

  sd_bus_message* reply = nullptr;
  r = sd_bus_message_new_method_return(m, &reply);
  if (r < 0) return r;
  r = sd_bus_message_open_container(reply, 'a', "i");
  if (r >= 0) r = sd_bus_message_close_container(reply);
  if (r >= 0) r = sd_bus_send(sd_bus_message_get_bus(m), reply, nullptr);
  sd_bus_message_unref(reply);
  return r < 0 ? r : 1;
}

int MenuAboutToShow(sd_bus_message* m,
                    void* /*userdata*/,
                    sd_bus_error* /*error*/) {
  std::int32_t id = 0;
  int r = sd_bus_message_read(m, "i", &id);
  if (r < 0) return r;
  int need_update = 0;
  return sd_bus_reply_method_return(m, "b", need_update);
}

int MenuAboutToShowGroup(sd_bus_message* m,
                         void* /*userdata*/,
                         sd_bus_error* /*error*/) {
  int r = sd_bus_message_skip(m, "ai");
  if (r < 0) return r;
  sd_bus_message* reply = nullptr;
  r = sd_bus_message_new_method_return(m, &reply);
  if (r < 0) return r;
  r = sd_bus_message_open_container(reply, 'a', "i");
  if (r >= 0) r = sd_bus_message_close_container(reply);
  if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "i");
  if (r >= 0) r = sd_bus_message_close_container(reply);
  if (r >= 0) r = sd_bus_send(sd_bus_message_get_bus(m), reply, nullptr);
  sd_bus_message_unref(reply);
  return r < 0 ? r : 1;
}

const sd_bus_vtable kMenuVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Version", "u", MenuPropGet, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("TextDirection", "s", MenuPropGet, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", MenuPropGet, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconThemePath", "as", MenuPropGet, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", MenuGetLayout,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})",
                  MenuGetGroupProperties, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetProperty", "is", "v", MenuGetProperty,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event", "isvu", "", MenuEvent, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("EventGroup", "a(isvu)", "ai", MenuEventGroup,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShow", "i", "b", MenuAboutToShow,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShowGroup", "ai", "aiai", MenuAboutToShowGroup,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_SIGNAL("ItemActivationRequested", "iu", 0),
    SD_BUS_VTABLE_END,
};

int WatcherNameOwnerChanged(sd_bus_message* m,
                            void* userdata,
                            sd_bus_error* /*error*/) {
  auto* tray = static_cast<TraySni*>(userdata);
  const char* name = nullptr;
  const char* old_owner = nullptr;
  const char* new_owner = nullptr;
  if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) >= 0) {
    tray->HandleWatcherOwnerChanged(name, new_owner);
  }
  return 0;
}

int RegisterReplyCallback(sd_bus_message* m,
                          void* userdata,
                          sd_bus_error* /*error*/) {
  auto* tray = static_cast<TraySni*>(userdata);
  const int is_err = sd_bus_message_is_method_error(m, nullptr);
  tray->OnRegisterReply(is_err == 0);
  return 0;
}

}  // namespace

TraySni::~TraySni() {
  Shutdown();
}

bool TraySni::Init(int epoll_fd,
                   std::filesystem::path icons_dir,
                   TrayCallbacks callbacks) {
  Shutdown();

  epoll_fd_ = epoll_fd;
  icons_dir_ = std::move(icons_dir);
  callbacks_ = std::move(callbacks);

  std::error_code ec;
  const auto on_file = icons_dir_ / "keyboardsound-on.svg";
  const auto muted_file = icons_dir_ / "keyboardsound-muted.svg";
  icon_on_path_ = std::filesystem::exists(on_file, ec)
                      ? on_file.string()
                      : "input-keyboard-symbolic";
  icon_muted_path_ = std::filesystem::exists(muted_file, ec)
                         ? muted_file.string()
                         : "audio-volume-muted-symbolic";

  pixmap_on_ = BuildKeyboardPixmap(false);
  pixmap_muted_ = BuildKeyboardPixmap(true);

  if (sd_bus_open_user(&bus_) < 0 || !bus_) {
    bus_ = nullptr;
    return false;
  }

  bus_name_ =
      "org.kde.StatusNotifierItem-" + std::to_string(::getpid()) + "-1";
  if (sd_bus_request_name(bus_, bus_name_.c_str(), 0) < 0) {
    bus_name_.clear();
    if (const char* uniq = nullptr;
        sd_bus_get_unique_name(bus_, &uniq) >= 0 && uniq) {
      bus_name_ = uniq;
    }
  }

  if (sd_bus_add_object_vtable(bus_, &sni_slot_, "/StatusNotifierItem",
                               "org.kde.StatusNotifierItem", kSniVtable,
                               this) < 0) {
    Shutdown();
    return false;
  }

  if (sd_bus_add_object_vtable(bus_, &menu_slot_, "/MenuBar",
                               "com.canonical.dbusmenu", kMenuVtable,
                               this) < 0) {
    Shutdown();
    return false;
  }

  sd_bus_match_signal(bus_, &watcher_match_slot_, "org.freedesktop.DBus",
                      "/org/freedesktop/DBus", "org.freedesktop.DBus",
                      "NameOwnerChanged", WatcherNameOwnerChanged, this);

  bus_fd_ = sd_bus_get_fd(bus_);
  if (epoll_fd_ >= 0 && bus_fd_ >= 0) {
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = bus_fd_;
    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, bus_fd_, &ev) == 0) {
      registered_epoll_events_ = EPOLLIN;
    }
  }

  RegisterWithWatcher();
  ProcessAndFlush();
  SyncEpollEvents();
  return true;
}

void TraySni::Shutdown() {
  if (bus_fd_ >= 0 && epoll_fd_ >= 0) {
    ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, bus_fd_, nullptr);
  }
  bus_fd_ = -1;
  registered_epoll_events_ = 0;

  if (reg_call_slot_) {
    sd_bus_slot_unref(reg_call_slot_);
    reg_call_slot_ = nullptr;
  }
  if (watcher_match_slot_) {
    sd_bus_slot_unref(watcher_match_slot_);
    watcher_match_slot_ = nullptr;
  }
  if (menu_slot_) {
    sd_bus_slot_unref(menu_slot_);
    menu_slot_ = nullptr;
  }
  if (sni_slot_) {
    sd_bus_slot_unref(sni_slot_);
    sni_slot_ = nullptr;
  }
  if (bus_) {
    sd_bus_flush_close_unref(bus_);
    bus_ = nullptr;
  }
  registered_ = false;
}

bool TraySni::OwnsFd(int fd) const {
  return bus_ != nullptr && bus_fd_ >= 0 && fd == bus_fd_;
}

void TraySni::HandleEpollEvent(int fd, std::uint32_t /*events*/) {
  if (!OwnsFd(fd)) return;
  ProcessAndFlush();
  SyncEpollEvents();
}

void TraySni::SyncEpollEvents() {
  if (!bus_ || bus_fd_ < 0 || epoll_fd_ < 0) return;
  const int poll_ev = sd_bus_get_events(bus_);
  std::uint32_t next_ev = 0;
  if (poll_ev & POLLIN) next_ev |= EPOLLIN;
  if (poll_ev & POLLOUT) next_ev |= EPOLLOUT;
  if (next_ev == 0) next_ev = EPOLLIN;

  if (next_ev != registered_epoll_events_) {
    epoll_event ev{};
    ev.events = next_ev;
    ev.data.fd = bus_fd_;
    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, bus_fd_, &ev) == 0) {
      registered_epoll_events_ = next_ev;
    }
  }
}

void TraySni::NotifyStateChanged() {
  if (!bus_) return;
  ++revision_;
  sd_bus_emit_signal(bus_, "/StatusNotifierItem",
                     "org.kde.StatusNotifierItem", "NewIcon", "");
  sd_bus_emit_signal(bus_, "/StatusNotifierItem",
                     "org.kde.StatusNotifierItem", "NewToolTip", "");
  sd_bus_emit_signal(bus_, "/MenuBar", "com.canonical.dbusmenu",
                     "LayoutUpdated", "ui", revision_,
                     static_cast<std::int32_t>(0));
  ProcessAndFlush();
  SyncEpollEvents();
}

AppConfig TraySni::CurrentConfig() const {
  if (callbacks_.get_config) {
    return callbacks_.get_config();
  }
  return AppConfig{};
}

const std::string& TraySni::CurrentIconPath(bool muted) const {
  return muted ? icon_muted_path_ : icon_on_path_;
}

const std::vector<std::uint8_t>& TraySni::CurrentPixmapBytes(bool muted) const {
  return muted ? pixmap_muted_ : pixmap_on_;
}

void TraySni::HandleWatcherOwnerChanged(const char* name,
                                        const char* new_owner) {
  if (!name || std::strcmp(name, "org.kde.StatusNotifierWatcher") != 0) {
    return;
  }
  if (!new_owner || new_owner[0] == '\0') {
    registered_ = false;
    return;
  }
  RegisterWithWatcher();
}

void TraySni::OnRegisterReply(bool ok) {
  registered_ = ok;
  if (reg_call_slot_) {
    sd_bus_slot_unref(reg_call_slot_);
    reg_call_slot_ = nullptr;
  }
}

void TraySni::RegisterWithWatcher() {
  if (!bus_ || bus_name_.empty()) return;
  if (reg_call_slot_) {
    sd_bus_slot_unref(reg_call_slot_);
    reg_call_slot_ = nullptr;
  }
  sd_bus_call_method_async(bus_, &reg_call_slot_, "org.kde.StatusNotifierWatcher",
                           "/StatusNotifierWatcher",
                           "org.kde.StatusNotifierWatcher",
                           "RegisterStatusNotifierItem", RegisterReplyCallback,
                           this, "s", bus_name_.c_str());
}

void TraySni::ProcessAndFlush() {
  if (!bus_) return;
  while (sd_bus_process(bus_, nullptr) > 0) {
  }
  sd_bus_flush(bus_);
}

}  // namespace ks
