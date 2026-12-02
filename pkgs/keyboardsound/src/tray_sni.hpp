#pragma once

#include "types.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

struct sd_bus;
struct sd_bus_slot;

namespace ks {

struct TrayCallbacks {
  std::function<AppConfig()> get_config;
  std::function<void()> on_toggle_mute;
  std::function<void(SoundProfile)> on_set_profile;
  std::function<void(MouseProfile)> on_set_mouse_profile;
  std::function<void(int)> on_set_volume;
  std::function<void(int)> on_adjust_volume;
  std::function<void(const std::string& key, bool enabled)> on_set_event_toggle;
  std::function<void(KeyHoldMode)> on_set_key_hold_mode;
  std::function<void()> on_preview;
  std::function<void()> on_open_sounds_dir;
  std::function<void()> on_reload_custom;
};

class TraySni {
 public:
  TraySni() = default;
  ~TraySni();

  TraySni(const TraySni&) = delete;
  TraySni& operator=(const TraySni&) = delete;

  bool Init(int epoll_fd,
            std::filesystem::path icons_dir,
            TrayCallbacks callbacks);
  void Shutdown();

  bool OwnsFd(int fd) const;
  void HandleEpollEvent(int fd, std::uint32_t events);
  void SyncEpollEvents();
  void NotifyStateChanged();

  bool IsAvailable() const { return bus_ != nullptr; }
  bool IsRegistered() const { return registered_; }
  std::string BusName() const { return bus_name_; }

  // Internal D-Bus trampolines (called from sd-bus callbacks)
  AppConfig CurrentConfig() const;
  const std::string& CurrentIconPath(bool muted) const;
  const std::vector<std::uint8_t>& CurrentPixmapBytes(bool muted) const;
  std::uint32_t Revision() const { return revision_; }
  const TrayCallbacks& Callbacks() const { return callbacks_; }
  void HandleWatcherOwnerChanged(const char* name, const char* new_owner);
  void OnRegisterReply(bool ok);

 private:
  void RegisterWithWatcher();
  void ProcessAndFlush();

  int epoll_fd_ = -1;
  int bus_fd_ = -1;
  std::uint32_t registered_epoll_events_ = 0;

  sd_bus* bus_ = nullptr;
  sd_bus_slot* sni_slot_ = nullptr;
  sd_bus_slot* menu_slot_ = nullptr;
  sd_bus_slot* watcher_match_slot_ = nullptr;
  sd_bus_slot* reg_call_slot_ = nullptr;

  std::filesystem::path icons_dir_;
  std::string icon_on_path_;
  std::string icon_muted_path_;
  std::vector<std::uint8_t> pixmap_on_;
  std::vector<std::uint8_t> pixmap_muted_;

  std::string bus_name_;
  bool registered_ = false;
  std::uint32_t revision_ = 1;

  TrayCallbacks callbacks_;
};

}  // namespace ks
