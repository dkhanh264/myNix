#pragma once

#include "types.hpp"
#include "wav_audio.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

struct pa_context;
struct pa_stream;
struct pa_threaded_mainloop;

namespace ks {

class LowLatencyAudioEngine {
 public:
  LowLatencyAudioEngine(std::filesystem::path profiles_dir,
                        std::filesystem::path mouse_dir,
                        std::filesystem::path custom_sounds_dir);
  ~LowLatencyAudioEngine();

  LowLatencyAudioEngine(const LowLatencyAudioEngine&) = delete;
  LowLatencyAudioEngine& operator=(const LowLatencyAudioEngine&) = delete;

  bool Init(bool connect_audio = true);
  void Shutdown();

  void TickReconnect();

  void SetProfiles(SoundProfile profile,
                   MouseProfile mouse_profile,
                   std::string* warnings_out = nullptr);
  void SetProfile(SoundProfile profile, std::string* warnings_out = nullptr);
  void SetMouseProfile(MouseProfile mouse_profile,
                       std::string* warnings_out = nullptr);
  std::string ReloadCustomWavs();

  void SetVolumePercent(int pct);
  int VolumePercent() const;

  SoundProfile CurrentProfile() const;
  MouseProfile CurrentMouseProfile() const;
  bool IsAudioDeviceAvailable() const;
  bool IsCorked() const;
  std::string InitErrorMessage() const;

  void Enqueue(SoundKind kind, std::uint16_t code = 0, float gain_scale = 1.0f);
  void PlayPreviewAsync(bool enable_key_up);

 private:
  static constexpr std::size_t kQueueCapacity = 256;
  static constexpr std::size_t kMaxVoices = 32;
  static constexpr std::size_t kAutoCorkIdleFrames = kSampleRate * 5 / 2;  // 2.5s
  static constexpr float kBaseOutputGain = 2.6f;

  struct QueuedSound {
    SoundKind kind = SoundKind::KeyDown;
    std::uint32_t variant_hint = 0;
    float gain_scale = 1.0f;
  };

  struct Voice {
    std::shared_ptr<const SoundBank> bank;
    const float* data = nullptr;
    std::size_t length = 0;
    std::size_t pos = 0;
    float gain = 1.0f;
    bool active = false;
  };

  bool ConnectPulseLocked();
  void DisconnectPulse();

  static void ContextStateCallback(pa_context* c, void* userdata);
  static void StreamStateCallback(pa_stream* s, void* userdata);
  static void StreamWriteCallback(pa_stream* s, std::size_t nbytes, void* userdata);

  void HandleContextState(pa_context* c);
  void HandleStreamState(pa_stream* s);
  void HandleStreamWrite(pa_stream* s, std::size_t nbytes);
  void MixAndWriteLocked(pa_stream* s, std::size_t nbytes);
  void SpawnVoicesFromQueueLocked(float volume);

  std::filesystem::path profiles_dir_;
  std::filesystem::path mouse_dir_;
  std::filesystem::path custom_sounds_dir_;

  mutable std::mutex bank_mutex_;
  std::shared_ptr<const SoundBank> active_bank_;
  std::atomic<SoundProfile> current_profile_{SoundProfile::Rainy75};
  std::atomic<MouseProfile> current_mouse_profile_{MouseProfile::Default};
  std::atomic<float> volume_{1.00f};
  std::atomic<std::uint32_t> variant_counter_{0};

  mutable std::mutex queue_mutex_;
  std::array<QueuedSound, kQueueCapacity> queue_{};
  std::size_t read_idx_ = 0;
  std::size_t write_idx_ = 0;
  std::size_t queue_count_ = 0;

  std::array<Voice, kMaxVoices> voices_{};
  std::size_t next_voice_cursor_ = 0;
  std::size_t idle_frames_ = 0;

  pa_threaded_mainloop* mainloop_ = nullptr;
  pa_context* context_ = nullptr;
  pa_stream* stream_ = nullptr;

  std::atomic<bool> connect_enabled_{false};
  std::atomic<bool> audio_available_{false};
  std::atomic<bool> stream_ready_{false};
  std::atomic<bool> corked_{true};
  std::atomic<bool> needs_reconnect_{false};
  std::atomic<bool> shutting_down_{false};

  mutable std::mutex error_mutex_;
  std::string init_error_;

  std::mutex preview_mutex_;
  std::thread preview_thread_;
  std::atomic<bool> stop_preview_{false};
};

}  // namespace ks
