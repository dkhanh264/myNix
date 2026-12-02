#include "audio_engine.hpp"

#include <pulse/pulseaudio.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace ks {

namespace {

constexpr std::size_t kMixChunkFrames = 512;
constexpr std::size_t kStereoChannels = 2;
constexpr std::size_t kStereoFrameBytes = kStereoChannels * sizeof(float);

void UnrefOp(pa_operation* op) {
  if (op) {
    pa_operation_unref(op);
  }
}

inline float SoftLimit(float x) {
  constexpr float kKnee = 0.80f;
  const float ax = std::abs(x);
  if (ax <= kKnee) return x;
  const float excess = (ax - kKnee) / (1.0f - kKnee);
  const float shaped = kKnee + (1.0f - kKnee) * std::tanh(excess);
  return x < 0.0f ? -shaped : shaped;
}

}  // namespace

LowLatencyAudioEngine::LowLatencyAudioEngine(
    std::filesystem::path profiles_dir,
    std::filesystem::path mouse_dir,
    std::filesystem::path custom_sounds_dir)
    : profiles_dir_(std::move(profiles_dir)),
      mouse_dir_(std::move(mouse_dir)),
      custom_sounds_dir_(std::move(custom_sounds_dir)) {
  SetProfiles(SoundProfile::Rainy75, MouseProfile::Default);
}

LowLatencyAudioEngine::~LowLatencyAudioEngine() {
  Shutdown();
}

bool LowLatencyAudioEngine::Init(bool connect_audio) {
  connect_enabled_.store(connect_audio, std::memory_order_release);
  if (!connect_audio) {
    audio_available_.store(false, std::memory_order_release);
    return true;
  }
  return ConnectPulseLocked();
}

void LowLatencyAudioEngine::Shutdown() {
  shutting_down_.store(true, std::memory_order_release);
  stop_preview_.store(true, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lock(preview_mutex_);
    if (preview_thread_.joinable()) {
      preview_thread_.join();
    }
  }
  DisconnectPulse();
}

bool LowLatencyAudioEngine::ConnectPulseLocked() {
  DisconnectPulse();

  mainloop_ = pa_threaded_mainloop_new();
  if (!mainloop_) {
    std::lock_guard<std::mutex> lock(error_mutex_);
    init_error_ = "Failed to allocate PulseAudio threaded mainloop";
    return false;
  }

  pa_mainloop_api* api = pa_threaded_mainloop_get_api(mainloop_);
  pa_proplist* ctx_props = pa_proplist_new();
  pa_proplist_sets(ctx_props, PA_PROP_APPLICATION_NAME, "KeyboardSound");
  pa_proplist_sets(ctx_props, PA_PROP_APPLICATION_ID, "keyboardsound");

  context_ = pa_context_new_with_proplist(api, "KeyboardSound", ctx_props);
  pa_proplist_free(ctx_props);
  if (!context_) {
    std::lock_guard<std::mutex> lock(error_mutex_);
    init_error_ = "Failed to create PulseAudio context";
    DisconnectPulse();
    return false;
  }

  pa_context_set_state_callback(context_, &LowLatencyAudioEngine::ContextStateCallback,
                                this);

  if (pa_threaded_mainloop_start(mainloop_) < 0) {
    std::lock_guard<std::mutex> lock(error_mutex_);
    init_error_ = "Failed to start PulseAudio mainloop";
    DisconnectPulse();
    return false;
  }

  pa_threaded_mainloop_lock(mainloop_);

  if (pa_context_connect(context_, nullptr, PA_CONTEXT_NOFAIL, nullptr) < 0) {
    {
      std::lock_guard<std::mutex> lock(error_mutex_);
      init_error_ = std::string("pa_context_connect failed: ") +
                    pa_strerror(pa_context_errno(context_));
    }
    pa_threaded_mainloop_unlock(mainloop_);
    DisconnectPulse();
    needs_reconnect_.store(true, std::memory_order_release);
    return false;
  }

  for (;;) {
    const pa_context_state_t st = pa_context_get_state(context_);
    if (st == PA_CONTEXT_READY) {
      break;
    }
    if (!PA_CONTEXT_IS_GOOD(st)) {
      {
        std::lock_guard<std::mutex> lock(error_mutex_);
        init_error_ = std::string("PulseAudio context error: ") +
                      pa_strerror(pa_context_errno(context_));
      }
      pa_threaded_mainloop_unlock(mainloop_);
      DisconnectPulse();
      needs_reconnect_.store(true, std::memory_order_release);
      return false;
    }
    pa_threaded_mainloop_wait(mainloop_);
  }

  pa_sample_spec ss{};
  ss.format = PA_SAMPLE_FLOAT32LE;
  ss.rate = static_cast<std::uint32_t>(kSampleRate);
  ss.channels = static_cast<std::uint8_t>(kStereoChannels);

  pa_proplist* stream_props = pa_proplist_new();
  pa_proplist_sets(stream_props, PA_PROP_MEDIA_NAME, "Keyboard & Mouse Sound");

  stream_ = pa_stream_new_with_proplist(context_, "keyboardsound-output", &ss,
                                        nullptr, stream_props);
  pa_proplist_free(stream_props);

  if (!stream_) {
    {
      std::lock_guard<std::mutex> lock(error_mutex_);
      init_error_ = "Failed to create PulseAudio stream";
    }
    pa_threaded_mainloop_unlock(mainloop_);
    DisconnectPulse();
    needs_reconnect_.store(true, std::memory_order_release);
    return false;
  }

  pa_stream_set_state_callback(stream_, &LowLatencyAudioEngine::StreamStateCallback,
                               this);
  pa_stream_set_write_callback(stream_, &LowLatencyAudioEngine::StreamWriteCallback,
                               this);

  pa_buffer_attr attr{};
  attr.maxlength = static_cast<std::uint32_t>(4096 * kStereoFrameBytes);
  attr.tlength = static_cast<std::uint32_t>(512 * kStereoFrameBytes);
  attr.prebuf = 0;
  attr.minreq = static_cast<std::uint32_t>(128 * kStereoFrameBytes);
  attr.fragsize = static_cast<std::uint32_t>(-1);

  const pa_stream_flags_t flags = static_cast<pa_stream_flags_t>(
      PA_STREAM_ADJUST_LATENCY | PA_STREAM_AUTO_TIMING_UPDATE |
      PA_STREAM_START_CORKED);

  corked_.store(true, std::memory_order_release);
  idle_frames_ = 0;

  if (pa_stream_connect_playback(stream_, nullptr, &attr, flags, nullptr,
                                 nullptr) < 0) {
    {
      std::lock_guard<std::mutex> lock(error_mutex_);
      init_error_ = std::string("pa_stream_connect_playback failed: ") +
                    pa_strerror(pa_context_errno(context_));
    }
    pa_threaded_mainloop_unlock(mainloop_);
    DisconnectPulse();
    needs_reconnect_.store(true, std::memory_order_release);
    return false;
  }

  for (;;) {
    const pa_stream_state_t sst = pa_stream_get_state(stream_);
    if (sst == PA_STREAM_READY) {
      break;
    }
    if (!PA_STREAM_IS_GOOD(sst)) {
      {
        std::lock_guard<std::mutex> lock(error_mutex_);
        init_error_ = std::string("PulseAudio stream error: ") +
                      pa_strerror(pa_context_errno(context_));
      }
      pa_threaded_mainloop_unlock(mainloop_);
      DisconnectPulse();
      needs_reconnect_.store(true, std::memory_order_release);
      return false;
    }
    pa_threaded_mainloop_wait(mainloop_);
  }

  stream_ready_.store(true, std::memory_order_release);
  audio_available_.store(true, std::memory_order_release);
  needs_reconnect_.store(false, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    init_error_.clear();
  }

  pa_threaded_mainloop_unlock(mainloop_);
  return true;
}

void LowLatencyAudioEngine::DisconnectPulse() {
  stream_ready_.store(false, std::memory_order_release);
  audio_available_.store(false, std::memory_order_release);
  corked_.store(true, std::memory_order_release);

  for (auto& v : voices_) {
    v.active = false;
    v.data = nullptr;
    v.length = 0;
    v.pos = 0;
    v.bank.reset();
  }

  if (mainloop_) {
    pa_threaded_mainloop_lock(mainloop_);
    if (stream_) {
      pa_stream_set_state_callback(stream_, nullptr, nullptr);
      pa_stream_set_write_callback(stream_, nullptr, nullptr);
      pa_stream_disconnect(stream_);
      pa_stream_unref(stream_);
      stream_ = nullptr;
    }
    if (context_) {
      pa_context_set_state_callback(context_, nullptr, nullptr);
      pa_context_disconnect(context_);
      pa_context_unref(context_);
      context_ = nullptr;
    }
    pa_threaded_mainloop_unlock(mainloop_);

    pa_threaded_mainloop_stop(mainloop_);
    pa_threaded_mainloop_free(mainloop_);
    mainloop_ = nullptr;
  }
}

void LowLatencyAudioEngine::TickReconnect() {
  if (!connect_enabled_.load(std::memory_order_acquire) ||
      shutting_down_.load(std::memory_order_acquire)) {
    return;
  }
  if (needs_reconnect_.load(std::memory_order_acquire)) {
    ConnectPulseLocked();
  }
}

void LowLatencyAudioEngine::SetProfiles(SoundProfile profile,
                                        MouseProfile mouse_profile,
                                        std::string* warnings_out) {
  std::string local_warn;
  auto bank = LoadProfileBank(profile, mouse_profile, profiles_dir_, mouse_dir_,
                              custom_sounds_dir_, &local_warn);
  {
    std::lock_guard<std::mutex> lock(bank_mutex_);
    active_bank_ = std::move(bank);
  }
  current_profile_.store(profile, std::memory_order_release);
  current_mouse_profile_.store(mouse_profile, std::memory_order_release);
  if (warnings_out) {
    *warnings_out = local_warn;
  }
}

void LowLatencyAudioEngine::SetProfile(SoundProfile profile,
                                       std::string* warnings_out) {
  SetProfiles(profile, current_mouse_profile_.load(std::memory_order_acquire),
              warnings_out);
}

void LowLatencyAudioEngine::SetMouseProfile(MouseProfile mouse_profile,
                                            std::string* warnings_out) {
  SetProfiles(current_profile_.load(std::memory_order_acquire), mouse_profile,
              warnings_out);
}

std::string LowLatencyAudioEngine::ReloadCustomWavs() {
  std::string warn;
  SetProfiles(SoundProfile::CustomWav,
              current_mouse_profile_.load(std::memory_order_acquire), &warn);
  return warn;
}

void LowLatencyAudioEngine::SetVolumePercent(int pct) {
  const int clamped = std::clamp(pct, 0, kMaxVolumePercent);
  volume_.store(static_cast<float>(clamped) / 100.0f, std::memory_order_release);
}

int LowLatencyAudioEngine::VolumePercent() const {
  return static_cast<int>(
      std::lround(volume_.load(std::memory_order_acquire) * 100.0f));
}

SoundProfile LowLatencyAudioEngine::CurrentProfile() const {
  return current_profile_.load(std::memory_order_acquire);
}

MouseProfile LowLatencyAudioEngine::CurrentMouseProfile() const {
  return current_mouse_profile_.load(std::memory_order_acquire);
}

bool LowLatencyAudioEngine::IsAudioDeviceAvailable() const {
  return audio_available_.load(std::memory_order_acquire);
}

bool LowLatencyAudioEngine::IsCorked() const {
  return corked_.load(std::memory_order_acquire);
}

std::string LowLatencyAudioEngine::InitErrorMessage() const {
  std::lock_guard<std::mutex> lock(error_mutex_);
  return init_error_;
}

void LowLatencyAudioEngine::Enqueue(SoundKind kind,
                                    std::uint16_t code,
                                    float gain_scale) {
  if (shutting_down_.load(std::memory_order_acquire) ||
      !audio_available_.load(std::memory_order_acquire)) {
    return;
  }

  const std::uint32_t seq =
      variant_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
  const std::uint32_t hint =
      (static_cast<std::uint32_t>(code) * 3U + seq) & 0x7FFFFFFFU;

  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (queue_count_ >= kQueueCapacity) {
      read_idx_ = (read_idx_ + 1) % kQueueCapacity;
      --queue_count_;
    }
    queue_[write_idx_] = QueuedSound{kind, hint, gain_scale};
    write_idx_ = (write_idx_ + 1) % kQueueCapacity;
    ++queue_count_;
  }

  if (corked_.load(std::memory_order_acquire) && mainloop_) {
    pa_threaded_mainloop_lock(mainloop_);
    if (stream_ && stream_ready_.load(std::memory_order_acquire) &&
        corked_.load(std::memory_order_relaxed)) {
      corked_.store(false, std::memory_order_release);
      idle_frames_ = 0;
      UnrefOp(pa_stream_cork(stream_, 0, nullptr, nullptr));
      const std::size_t writable = pa_stream_writable_size(stream_);
      if (writable > 0) {
        const std::size_t chunk_bytes =
            std::min(writable, kMixChunkFrames * kStereoFrameBytes);
        MixAndWriteLocked(stream_, chunk_bytes);
      }
    }
    pa_threaded_mainloop_unlock(mainloop_);
  }
}

void LowLatencyAudioEngine::PlayPreviewAsync(bool enable_key_up) {
  std::lock_guard<std::mutex> lock(preview_mutex_);
  stop_preview_.store(true, std::memory_order_release);
  if (preview_thread_.joinable()) {
    preview_thread_.join();
  }
  stop_preview_.store(false, std::memory_order_release);

  preview_thread_ = std::thread([this, enable_key_up]() {
    struct Step {
      std::uint16_t code;
      SoundKind down;
      SoundKind up;
      int post_ms;
    };
    const Step steps[] = {
        {KEY_C, SoundKind::KeyDown, SoundKind::KeyUp, 70},
        {KEY_A, SoundKind::KeyDown, SoundKind::KeyUp, 70},
        {KEY_L, SoundKind::KeyDown, SoundKind::KeyUp, 70},
        {KEY_SPACE, SoundKind::KeySpace, SoundKind::KeySpaceUp, 95},
        {KEY_I, SoundKind::KeyDown, SoundKind::KeyUp, 70},
        {KEY_N, SoundKind::KeyDown, SoundKind::KeyUp, 70},
        {KEY_SPACE, SoundKind::KeySpace, SoundKind::KeySpaceUp, 95},
        {KEY_C, SoundKind::KeyDown, SoundKind::KeyUp, 70},
        {KEY_BACKSPACE, SoundKind::KeyBackspace, SoundKind::KeyBackspaceUp, 70},
        {KEY_ENTER, SoundKind::KeySpecial, SoundKind::KeySpecialUp, 70},
    };

    for (const auto& s : steps) {
      if (stop_preview_.load(std::memory_order_acquire) ||
          shutting_down_.load(std::memory_order_acquire)) {
        return;
      }
      Enqueue(s.down, s.code);
      std::this_thread::sleep_for(std::chrono::milliseconds(55));
      if (enable_key_up) {
        Enqueue(s.up, s.code);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(s.post_ms));
    }

    if (stop_preview_.load(std::memory_order_acquire)) return;
    Enqueue(SoundKind::MouseLeft, BTN_LEFT);
    std::this_thread::sleep_for(std::chrono::milliseconds(65));
    Enqueue(SoundKind::MouseLeftUp, BTN_LEFT);
    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    if (stop_preview_.load(std::memory_order_acquire)) return;
    Enqueue(SoundKind::MouseRight, BTN_RIGHT);
    std::this_thread::sleep_for(std::chrono::milliseconds(65));
    Enqueue(SoundKind::MouseRightUp, BTN_RIGHT);
  });
}

void LowLatencyAudioEngine::ContextStateCallback(pa_context* c, void* userdata) {
  auto* self = static_cast<LowLatencyAudioEngine*>(userdata);
  self->HandleContextState(c);
}

void LowLatencyAudioEngine::StreamStateCallback(pa_stream* s, void* userdata) {
  auto* self = static_cast<LowLatencyAudioEngine*>(userdata);
  self->HandleStreamState(s);
}

void LowLatencyAudioEngine::StreamWriteCallback(pa_stream* s,
                                                std::size_t nbytes,
                                                void* userdata) {
  auto* self = static_cast<LowLatencyAudioEngine*>(userdata);
  self->HandleStreamWrite(s, nbytes);
}

void LowLatencyAudioEngine::HandleContextState(pa_context* c) {
  const pa_context_state_t st = pa_context_get_state(c);
  if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED) {
    stream_ready_.store(false, std::memory_order_release);
    audio_available_.store(false, std::memory_order_release);
    if (!shutting_down_.load(std::memory_order_acquire)) {
      needs_reconnect_.store(true, std::memory_order_release);
      std::lock_guard<std::mutex> lock(error_mutex_);
      init_error_ = std::string("PulseAudio connection lost: ") +
                    pa_strerror(pa_context_errno(c));
    }
  }
  pa_threaded_mainloop_signal(mainloop_, 0);
}

void LowLatencyAudioEngine::HandleStreamState(pa_stream* s) {
  const pa_stream_state_t sst = pa_stream_get_state(s);
  if (sst == PA_STREAM_FAILED || sst == PA_STREAM_TERMINATED) {
    stream_ready_.store(false, std::memory_order_release);
    audio_available_.store(false, std::memory_order_release);
    if (!shutting_down_.load(std::memory_order_acquire)) {
      needs_reconnect_.store(true, std::memory_order_release);
    }
  }
  pa_threaded_mainloop_signal(mainloop_, 0);
}

void LowLatencyAudioEngine::HandleStreamWrite(pa_stream* s, std::size_t nbytes) {
  if (corked_.load(std::memory_order_acquire) ||
      !stream_ready_.load(std::memory_order_acquire)) {
    return;
  }
  MixAndWriteLocked(s, nbytes);
}

void LowLatencyAudioEngine::SpawnVoicesFromQueueLocked(float volume) {
  std::shared_ptr<const SoundBank> bank;
  {
    std::lock_guard<std::mutex> lock(bank_mutex_);
    bank = active_bank_;
  }
  if (!bank) {
    std::lock_guard<std::mutex> qlock(queue_mutex_);
    queue_count_ = 0;
    read_idx_ = write_idx_;
    return;
  }

  std::array<QueuedSound, kQueueCapacity> batch{};
  std::size_t batch_count = 0;
  {
    std::lock_guard<std::mutex> qlock(queue_mutex_);
    while (queue_count_ > 0 && batch_count < batch.size()) {
      batch[batch_count++] = queue_[read_idx_];
      read_idx_ = (read_idx_ + 1) % kQueueCapacity;
      --queue_count_;
    }
  }

  for (std::size_t i = 0; i < batch_count; ++i) {
    const QueuedSound& item = batch[i];
    const auto kind_idx = static_cast<std::size_t>(item.kind);
    if (kind_idx >= bank->variants.size()) continue;

    const auto& variants = bank->variants[kind_idx];
    if (variants.empty()) continue;

    const auto& sample = variants[item.variant_hint % variants.size()];
    if (sample.empty()) continue;

    float gain = volume * item.gain_scale;
    if (variants.size() > 1) {
      gain *= (0.94f + 0.01f * static_cast<float>(item.variant_hint % 7U));
    }

    std::size_t chosen = kMaxVoices;
    for (std::size_t v = 0; v < kMaxVoices; ++v) {
      const std::size_t idx = (next_voice_cursor_ + v) % kMaxVoices;
      if (!voices_[idx].active) {
        chosen = idx;
        next_voice_cursor_ = (idx + 1) % kMaxVoices;
        break;
      }
    }
    if (chosen == kMaxVoices) {
      // Steal voice with fewest remaining samples
      std::size_t best = 0;
      std::size_t min_rem = voices_[0].length - voices_[0].pos;
      for (std::size_t v = 1; v < kMaxVoices; ++v) {
        const std::size_t rem = voices_[v].length - voices_[v].pos;
        if (rem < min_rem) {
          min_rem = rem;
          best = v;
        }
      }
      chosen = best;
    }

    voices_[chosen].bank = bank;
    voices_[chosen].data = sample.data();
    voices_[chosen].length = sample.size();
    voices_[chosen].pos = 0;
    voices_[chosen].gain = gain;
    voices_[chosen].active = true;
  }
}

void LowLatencyAudioEngine::MixAndWriteLocked(pa_stream* s, std::size_t nbytes) {
  const float vol = volume_.load(std::memory_order_acquire);
  SpawnVoicesFromQueueLocked(vol);

  std::size_t frames_remaining = nbytes / kStereoFrameBytes;
  std::array<float, kMixChunkFrames> mix_buf{};
  std::array<float, kMixChunkFrames * kStereoChannels> stereo_buf{};

  while (frames_remaining > 0) {
    const std::size_t frames = std::min(frames_remaining, kMixChunkFrames);
    mix_buf.fill(0.0f);

    bool any_active = false;
    for (auto& voice : voices_) {
      if (!voice.active) continue;
      any_active = true;
      const std::size_t avail = voice.length - voice.pos;
      const std::size_t take = std::min(frames, avail);
      const float* src = voice.data + voice.pos;
      const float g = voice.gain * kBaseOutputGain;
      for (std::size_t i = 0; i < take; ++i) {
        mix_buf[i] += src[i] * g;
      }
      voice.pos += take;
      if (voice.pos >= voice.length) {
        voice.active = false;
        voice.data = nullptr;
        voice.length = 0;
        voice.pos = 0;
        voice.bank.reset();
      }
    }

    if (any_active) {
      idle_frames_ = 0;
      for (std::size_t i = 0; i < frames; ++i) {
        const float out = SoftLimit(mix_buf[i]);
        stereo_buf[i * 2] = out;
        stereo_buf[i * 2 + 1] = out;
      }
    } else {
      idle_frames_ += frames;
      std::fill_n(stereo_buf.data(), frames * kStereoChannels, 0.0f);
    }

    pa_stream_write(s, stereo_buf.data(), frames * kStereoFrameBytes, nullptr, 0,
                    PA_SEEK_RELATIVE);
    frames_remaining -= frames;
  }

  if (idle_frames_ >= kAutoCorkIdleFrames &&
      !corked_.load(std::memory_order_relaxed)) {
    corked_.store(true, std::memory_order_release);
    idle_frames_ = 0;
    UnrefOp(pa_stream_cork(s, 1, nullptr, nullptr));
    UnrefOp(pa_stream_flush(s, nullptr, nullptr));
  }
}

}  // namespace ks
