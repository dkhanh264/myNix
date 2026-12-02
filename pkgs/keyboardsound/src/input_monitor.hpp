#pragma once

#include "audio_engine.hpp"
#include "types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct input_event;

namespace ks {

struct MonitoredDeviceInfo {
  std::string path;
  std::string name;
  std::string sysfs_path;
  bool is_keyboard = false;
  bool is_mouse = false;
};

struct PendingDeviceRetry {
  std::string path;
  int attempts_left = 4;
  std::int64_t next_retry_ms = 0;
};

class InputMonitor {
 public:
  using MuteToggleCallback = std::function<void(bool new_muted)>;
  using LiveEventCallback =
      std::function<void(std::uint64_t total_events, const std::string& text)>;

  explicit InputMonitor(LowLatencyAudioEngine& audio);
  ~InputMonitor();

  InputMonitor(const InputMonitor&) = delete;
  InputMonitor& operator=(const InputMonitor&) = delete;

  bool Init(int epoll_fd, std::vector<std::string>* skipped_virtual_out = nullptr);
  void Shutdown();

  void SetCallbacks(MuteToggleCallback on_mute_toggle,
                    LiveEventCallback on_live_event);

  void HandleEpollEvent(int fd, std::uint32_t events);
  void PollHeldKeys();
  void ProcessPendingRetries();

  bool HasHeldKeys() const;
  bool IsKeyHeld(std::uint16_t code) const;
  bool HasPendingRetries() const { return !pending_retries_.empty(); }
  std::vector<MonitoredDeviceInfo> ListDevices() const;

  // Configuration flags synchronized with daemon
  std::atomic<bool> muted{false};
  std::atomic<bool> enable_key_press{true};
  std::atomic<KeyHoldMode> key_hold_mode{KeyHoldMode::BackspaceOnly};
  std::atomic<bool> enable_key_up{true};
  std::atomic<bool> enable_mouse_click{true};

  std::uint64_t TotalEvents() const { return total_events_; }
  std::string LastEventText() const { return last_event_text_; }

  static std::int64_t NowMs();
  static bool IsVirtualSysfsDevice(const std::string& event_name,
                                   std::string* resolved_sysfs_out = nullptr);

 private:
  struct KeyTiming {
    std::int64_t down_ms = 0;
    std::int64_t last_hold_ms = 0;
  };

  struct OpenDevice {
    int fd = -1;
    std::string path;
    std::string name;
    std::string sysfs_path;
    bool is_keyboard = false;
    bool is_mouse = false;
    std::unordered_map<std::uint16_t, KeyTiming> held_keys;
  };

  void ScanAllDevices(std::vector<std::string>* skipped_virtual_out);
  void TryOpenEventPath(const std::string& dev_path,
                        bool allow_retry,
                        std::vector<std::string>* skipped_virtual_out = nullptr);
  void CloseDeviceByFd(int fd);
  void HandleInotifyEvents();
  void HandleInputEvent(OpenDevice& dev, const struct input_event& ev);

  void HandleKeyDown(OpenDevice& dev, std::uint16_t code, std::int64_t now);
  void HandleKeyRepeat(OpenDevice& dev, std::uint16_t code, std::int64_t now);
  void HandleKeyUp(OpenDevice& dev, std::uint16_t code);
  void HandleMouseButton(SoundKind kind, const char* label);

  bool IsCtrlPressed() const;
  bool IsShiftPressed() const;
  void RecordEvent(const std::string& text);

  LowLatencyAudioEngine& audio_;
  int epoll_fd_ = -1;
  int inotify_fd_ = -1;
  int inotify_wd_ = -1;

  std::unordered_map<int, OpenDevice> devices_by_fd_;
  std::unordered_set<std::string> open_paths_;
  std::vector<PendingDeviceRetry> pending_retries_;

  MuteToggleCallback on_mute_toggle_;
  LiveEventCallback on_live_event_;

  std::uint64_t total_events_ = 0;
  std::string last_event_text_ = "Ready for keyboard & mouse input...";
};

}  // namespace ks
