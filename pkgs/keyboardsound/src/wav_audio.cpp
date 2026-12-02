#include "wav_audio.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <random>
#include <stdexcept>
#include <system_error>

namespace ks {

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

std::uint16_t ReadU16LE(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0]) |
         (static_cast<std::uint16_t>(p[1]) << 8);
}

std::int16_t ReadI16LE(const std::uint8_t* p) {
  return static_cast<std::int16_t>(ReadU16LE(p));
}

std::uint32_t ReadU32LE(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::int32_t ReadI32LE(const std::uint8_t* p) {
  return static_cast<std::int32_t>(ReadU32LE(p));
}

float ReadF32LE(const std::uint8_t* p) {
  const std::uint32_t bits = ReadU32LE(p);
  float val = 0.0f;
  std::memcpy(&val, &bits, sizeof(val));
  return val;
}

void WriteU16LE(std::ostream& os, std::uint16_t v) {
  const char buf[2] = {
      static_cast<char>(v & 0xFF),
      static_cast<char>((v >> 8) & 0xFF),
  };
  os.write(buf, 2);
}

void WriteU32LE(std::ostream& os, std::uint32_t v) {
  const char buf[4] = {
      static_cast<char>(v & 0xFF),
      static_cast<char>((v >> 8) & 0xFF),
      static_cast<char>((v >> 16) & 0xFF),
      static_cast<char>((v >> 24) & 0xFF),
  };
  os.write(buf, 4);
}

void WriteI16LE(std::ostream& os, std::int16_t v) {
  WriteU16LE(os, static_cast<std::uint16_t>(v));
}

float ReadNormalizedSample(const std::uint8_t* raw,
                           std::uint16_t audio_format,
                           std::uint16_t bits_per_sample) {
  if (audio_format == 3 && bits_per_sample == 32) {
    float v = ReadF32LE(raw);
    if (!std::isfinite(v)) return 0.0f;
    return std::clamp(v, -1.0f, 1.0f);
  }

  switch (bits_per_sample) {
    case 8:
      return (static_cast<int>(raw[0]) - 128) / 128.0f;
    case 16:
      return ReadI16LE(raw) / 32768.0f;
    case 24: {
      const std::int32_t b0 = raw[0];
      const std::int32_t b1 = static_cast<std::int32_t>(raw[1]) << 8;
      const std::int32_t b2 = static_cast<std::int32_t>(static_cast<std::int8_t>(raw[2])) << 16;
      return static_cast<float>(b0 | b1 | b2) / 8388608.0f;
    }
    case 32:
      return static_cast<float>(ReadI32LE(raw) / 2147483648.0);
    default:
      throw std::runtime_error("Unsupported WAV bit depth: " +
                               std::to_string(bits_per_sample));
  }
}

std::vector<std::int16_t> RenderTone(int duration_ms,
                                     std::uint32_t seed,
                                     double body_start_hz,
                                     double body_end_hz,
                                     double body_decay,
                                     double body_gain,
                                     double click_hz,
                                     double click_decay,
                                     double click_gain,
                                     double noise_gain,
                                     double master_gain) {
  const int total_samples = (kSampleRate * duration_ms) / 1000;
  std::vector<std::int16_t> buffer(static_cast<std::size_t>(total_samples));
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> dist(0.0, 1.0);

  double body_phase = 0.0;
  double click_phase = 0.0;
  double lp_noise = 0.0;
  const double attack_samples = kSampleRate * 0.0004;
  const double fade_out_start = total_samples * 0.82;

  for (int i = 0; i < total_samples; ++i) {
    const double t = static_cast<double>(i) / kSampleRate;

    const double body_freq =
        body_end_hz + (body_start_hz - body_end_hz) * std::exp(-t * 140.0);
    body_phase += kTwoPi * body_freq / kSampleRate;
    const double body =
        std::sin(body_phase) * std::exp(-t * body_decay) * body_gain;

    click_phase += kTwoPi * click_hz / kSampleRate;
    const double click =
        (std::sin(click_phase) + 0.4 * std::sin(click_phase * 1.73)) *
        std::exp(-t * click_decay) * click_gain;

    const double white = dist(rng) * 2.0 - 1.0;
    lp_noise = lp_noise + 0.38 * (white - lp_noise);
    const double noise =
        lp_noise * std::exp(-t * (click_decay * 0.85)) * noise_gain;

    double env = 1.0;
    if (i < attack_samples) {
      env = i / attack_samples;
    } else if (i > fade_out_start) {
      env = std::max(0.0, (total_samples - i) / (total_samples - fade_out_start));
    }

    const double mixed = (body + click + noise) * env * master_gain;
    const double soft_clipped = std::tanh(mixed * 1.35);
    int sample_val = static_cast<int>(soft_clipped * 32000.0);
    sample_val = std::clamp(sample_val, -32768, 32767);
    buffer[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(sample_val);
  }

  return buffer;
}

std::vector<std::vector<float>> BuildPitchVariants(
    const std::vector<float>& base_sample,
    std::initializer_list<double> ratios) {
  std::vector<std::vector<float>> variants;
  variants.reserve(ratios.size());
  for (double ratio : ratios) {
    variants.push_back(WavLoader::PitchShiftHermite(base_sample, ratio));
  }
  return variants;
}

std::vector<std::vector<float>> BuildVariantsForKind(
    SoundKind kind,
    const std::vector<float>& base_sample) {
  if (kind == SoundKind::KeyDown || kind == SoundKind::KeyUp) {
    return BuildPitchVariants(
        base_sample, {1.000, 0.982, 1.018, 0.974, 1.024, 0.991, 1.009});
  }
  if (kind == SoundKind::KeySpecial || kind == SoundKind::KeyBackspace ||
      kind == SoundKind::KeySpace || kind == SoundKind::KeyHold) {
    return BuildPitchVariants(base_sample, {1.000, 0.988, 1.012});
  }
  return {base_sample};
}

std::vector<float> LoadSingleOrFallback(const std::filesystem::path& dir,
                                        const char* file_name,
                                        const std::vector<float>& fallback) {
  const auto path = dir / file_name;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return fallback;
  }
  try {
    return WavLoader::LoadWavAsMono48000(path, false);
  } catch (...) {
    return fallback;
  }
}

std::vector<std::vector<float>> LoadMultiVariants(
    const std::filesystem::path& dir,
    const char* suffix,
    const std::vector<float>& fallback) {
  std::vector<std::vector<float>> list;
  std::error_code ec;
  for (int v = 0; v < 8; ++v) {
    const auto path = dir / ("v" + std::to_string(v) + suffix);
    if (std::filesystem::exists(path, ec)) {
      try {
        list.push_back(WavLoader::LoadWavAsMono48000(path, false));
      } catch (...) {
        // Ignore corrupt variant and continue
      }
    }
  }
  if (list.empty()) {
    return BuildPitchVariants(fallback, {1.0, 0.985, 1.015, 0.975, 1.022});
  }
  return list;
}

void AppendWarning(std::string* warnings_out, const std::string& msg) {
  if (!warnings_out || msg.empty()) return;
  if (!warnings_out->empty()) *warnings_out += "; ";
  *warnings_out += msg;
}

void LoadCustomRange(
    SoundBank& bank,
    std::size_t begin_idx,
    std::size_t end_idx,
    const std::filesystem::path& sounds_dir,
    const std::array<std::vector<float>, kSoundKindCount>& fallback,
    std::string* warnings_out) {
  SoundSynthesizer::EnsureDefaultWavFiles(sounds_dir);
  std::error_code ec;
  for (std::size_t i = begin_idx; i < end_idx; ++i) {
    const auto kind = static_cast<SoundKind>(i);
    const auto path = sounds_dir / kSoundFileNames[i];
    std::vector<float> base_sample;
    try {
      if (std::filesystem::exists(path, ec)) {
        base_sample = WavLoader::LoadWavAsMono48000(path, true);
      } else {
        base_sample = fallback[i];
      }
    } catch (const std::exception& ex) {
      base_sample = fallback[i];
      AppendWarning(warnings_out, std::string(kSoundFileNames[i]) + ": " + ex.what());
    }
    bank.variants[i] = BuildVariantsForKind(kind, base_sample);
  }
}

void LoadKeyboardSounds(
    SoundBank& bank,
    SoundProfile profile,
    const std::filesystem::path& profiles_dir,
    const std::filesystem::path& custom_sounds_dir,
    const std::array<std::vector<float>, kSoundKindCount>& fallback,
    std::string* warnings_out) {
  bank.profile = profile;
  auto idx = [](SoundKind k) { return static_cast<std::size_t>(k); };
  const std::size_t kMouseBegin = idx(SoundKind::MouseLeft);

  if (profile == SoundProfile::CustomWav) {
    LoadCustomRange(bank, 0, kMouseBegin, custom_sounds_dir, fallback,
                    warnings_out);
    return;
  }

  const ProfileInfo& info = GetProfileInfo(profile);
  std::error_code ec;
  const auto profile_dir =
      (info.folder && info.folder[0] != '\0') ? (profiles_dir / info.folder) : std::filesystem::path();

  if (profile_dir.empty() || !std::filesystem::is_directory(profile_dir, ec)) {
    AppendWarning(warnings_out, "Keyboard profile directory not found: " +
                                    profile_dir.string());
    LoadCustomRange(bank, 0, kMouseBegin, custom_sounds_dir, fallback,
                    warnings_out);
    return;
  }

  bank.variants[idx(SoundKind::KeyDown)] = LoadMultiVariants(
      profile_dir, "-down.wav", fallback[idx(SoundKind::KeyDown)]);
  bank.variants[idx(SoundKind::KeyUp)] = LoadMultiVariants(
      profile_dir, "-up.wav", fallback[idx(SoundKind::KeyUp)]);

  bank.variants[idx(SoundKind::KeySpecial)] = BuildVariantsForKind(
      SoundKind::KeySpecial,
      LoadSingleOrFallback(profile_dir, "k28-down.wav",
                           fallback[idx(SoundKind::KeySpecial)]));
  bank.variants[idx(SoundKind::KeySpecialUp)] = {
      LoadSingleOrFallback(profile_dir, "k28-up.wav",
                           fallback[idx(SoundKind::KeySpecialUp)])};

  bank.variants[idx(SoundKind::KeyBackspace)] = BuildVariantsForKind(
      SoundKind::KeyBackspace,
      LoadSingleOrFallback(profile_dir, "k14-down.wav",
                           fallback[idx(SoundKind::KeyBackspace)]));
  bank.variants[idx(SoundKind::KeyBackspaceUp)] = {
      LoadSingleOrFallback(profile_dir, "k14-up.wav",
                           fallback[idx(SoundKind::KeyBackspaceUp)])};

  bank.variants[idx(SoundKind::KeySpace)] = BuildVariantsForKind(
      SoundKind::KeySpace,
      LoadSingleOrFallback(profile_dir, "k57-down.wav",
                           fallback[idx(SoundKind::KeySpace)]));
  bank.variants[idx(SoundKind::KeySpaceUp)] = {
      LoadSingleOrFallback(profile_dir, "k57-up.wav",
                           fallback[idx(SoundKind::KeySpaceUp)])};

  bank.variants[idx(SoundKind::KeyHold)] = BuildVariantsForKind(
      SoundKind::KeyHold,
      LoadSingleOrFallback(profile_dir, "key_hold.wav",
                           fallback[idx(SoundKind::KeyHold)]));
}

void LoadMouseSounds(
    SoundBank& bank,
    MouseProfile mouse_profile,
    const std::filesystem::path& mouse_dir,
    const std::filesystem::path& custom_sounds_dir,
    const std::array<std::vector<float>, kSoundKindCount>& fallback,
    std::string* warnings_out) {
  bank.mouse_profile = mouse_profile;
  auto idx = [](SoundKind k) { return static_cast<std::size_t>(k); };
  const std::size_t kMouseBegin = idx(SoundKind::MouseLeft);

  if (mouse_profile == MouseProfile::CustomWav) {
    LoadCustomRange(bank, kMouseBegin, kSoundKindCount, custom_sounds_dir,
                    fallback, warnings_out);
    return;
  }

  const MouseProfileInfo& minfo = GetMouseProfileInfo(mouse_profile);
  std::error_code ec;
  const auto mdir =
      (minfo.folder && minfo.folder[0] != '\0') ? (mouse_dir / minfo.folder) : std::filesystem::path();

  if (mdir.empty() || !std::filesystem::is_directory(mdir, ec)) {
    AppendWarning(warnings_out,
                  "Mouse profile directory not found: " + mdir.string());
    LoadCustomRange(bank, kMouseBegin, kSoundKindCount, custom_sounds_dir,
                    fallback, warnings_out);
    return;
  }

  bank.variants[idx(SoundKind::MouseLeft)] = {
      LoadSingleOrFallback(mdir, "mouse_left.wav",
                           fallback[idx(SoundKind::MouseLeft)])};
  bank.variants[idx(SoundKind::MouseRight)] = {
      LoadSingleOrFallback(mdir, "mouse_right.wav",
                           fallback[idx(SoundKind::MouseRight)])};
  bank.variants[idx(SoundKind::MouseMiddle)] = {
      LoadSingleOrFallback(mdir, "mouse_middle.wav",
                           fallback[idx(SoundKind::MouseMiddle)])};
  bank.variants[idx(SoundKind::MouseLeftUp)] = {
      LoadSingleOrFallback(mdir, "mouse_left_up.wav",
                           fallback[idx(SoundKind::MouseLeftUp)])};
  bank.variants[idx(SoundKind::MouseRightUp)] = {
      LoadSingleOrFallback(mdir, "mouse_right_up.wav",
                           fallback[idx(SoundKind::MouseRightUp)])};
  bank.variants[idx(SoundKind::MouseMiddleUp)] = {
      LoadSingleOrFallback(mdir, "mouse_middle_up.wav",
                           fallback[idx(SoundKind::MouseMiddleUp)])};
}

}  // namespace

namespace SoundSynthesizer {

std::vector<std::int16_t> SynthesizeThockInt16(SoundKind kind) {
  switch (kind) {
    case SoundKind::KeyDown:
      return RenderTone(38, 101, 215.0, 88.0, 85.0, 0.72, 1850.0, 310.0, 0.38, 0.24, 0.90);
    case SoundKind::KeySpecial:
      return RenderTone(48, 102, 155.0, 64.0, 68.0, 0.80, 1350.0, 250.0, 0.34, 0.22, 0.92);
    case SoundKind::KeyBackspace:
      return RenderTone(44, 111, 175.0, 74.0, 76.0, 0.78, 1500.0, 270.0, 0.35, 0.22, 0.90);
    case SoundKind::KeySpace:
      return RenderTone(52, 108, 138.0, 58.0, 62.0, 0.82, 1200.0, 240.0, 0.32, 0.22, 0.92);
    case SoundKind::KeyHold:
      return RenderTone(18, 103, 720.0, 380.0, 210.0, 0.36, 1500.0, 320.0, 0.20, 0.12, 0.45);
    case SoundKind::KeyUp:
      return RenderTone(22, 104, 520.0, 290.0, 170.0, 0.34, 1250.0, 260.0, 0.22, 0.14, 0.28);
    case SoundKind::KeySpecialUp:
      return RenderTone(24, 109, 440.0, 240.0, 155.0, 0.36, 1100.0, 240.0, 0.22, 0.14, 0.30);
    case SoundKind::KeyBackspaceUp:
      return RenderTone(23, 112, 470.0, 260.0, 160.0, 0.35, 1180.0, 250.0, 0.22, 0.14, 0.29);
    case SoundKind::KeySpaceUp:
      return RenderTone(28, 110, 390.0, 210.0, 145.0, 0.38, 980.0, 220.0, 0.22, 0.15, 0.30);
    case SoundKind::MouseLeft:
      return RenderTone(20, 105, 1180.0, 520.0, 240.0, 0.52, 2850.0, 340.0, 0.45, 0.18, 0.85);
    case SoundKind::MouseRight:
      return RenderTone(22, 106, 940.0, 420.0, 220.0, 0.52, 2250.0, 300.0, 0.42, 0.18, 0.85);
    case SoundKind::MouseMiddle:
      return RenderTone(20, 107, 780.0, 350.0, 220.0, 0.48, 1800.0, 280.0, 0.35, 0.16, 0.80);
    case SoundKind::MouseLeftUp:
      return RenderTone(18, 113, 860.0, 410.0, 250.0, 0.38, 2200.0, 330.0, 0.34, 0.14, 0.62);
    case SoundKind::MouseRightUp:
      return RenderTone(19, 114, 720.0, 340.0, 235.0, 0.38, 1850.0, 310.0, 0.32, 0.14, 0.62);
    case SoundKind::MouseMiddleUp:
    default:
      return RenderTone(19, 115, 620.0, 290.0, 230.0, 0.35, 1500.0, 290.0, 0.28, 0.12, 0.58);
  }
}

std::vector<float> SynthesizeThockFloat(SoundKind kind) {
  const auto i16 = SynthesizeThockInt16(kind);
  std::vector<float> f32(i16.size());
  for (std::size_t i = 0; i < i16.size(); ++i) {
    f32[i] = static_cast<float>(i16[i]) / 32768.0f;
  }
  return f32;
}

std::array<std::vector<float>, kSoundKindCount> CreateFallbackSamples() {
  std::array<std::vector<float>, kSoundKindCount> result;
  for (std::size_t i = 0; i < kSoundKindCount; ++i) {
    result[i] = SynthesizeThockFloat(static_cast<SoundKind>(i));
  }
  return result;
}

void WriteWavFile(const std::filesystem::path& path,
                  const std::vector<std::int16_t>& samples,
                  int sample_rate) {
  std::ofstream os(path, std::ios::binary | std::ios::trunc);
  if (!os) {
    throw std::runtime_error("Cannot open WAV for writing: " + path.string());
  }

  const std::uint32_t data_bytes = static_cast<std::uint32_t>(samples.size() * 2);
  os.write("RIFF", 4);
  WriteU32LE(os, 36 + data_bytes);
  os.write("WAVE", 4);

  os.write("fmt ", 4);
  WriteU32LE(os, 16);
  WriteU16LE(os, 1);
  WriteU16LE(os, 1);
  WriteU32LE(os, static_cast<std::uint32_t>(sample_rate));
  WriteU32LE(os, static_cast<std::uint32_t>(sample_rate * 2));
  WriteU16LE(os, 2);
  WriteU16LE(os, 16);

  os.write("data", 4);
  WriteU32LE(os, data_bytes);
  for (std::int16_t s : samples) {
    WriteI16LE(os, s);
  }
}

void EnsureDefaultWavFiles(const std::filesystem::path& sounds_dir) {
  std::error_code ec;
  std::filesystem::create_directories(sounds_dir, ec);
  if (ec) {
    return;
  }

  for (std::size_t i = 0; i < kSoundKindCount; ++i) {
    const auto kind = static_cast<SoundKind>(i);
    const auto path = sounds_dir / kSoundFileNames[i];
    if (!std::filesystem::exists(path, ec)) {
      try {
        const auto pcm = SynthesizeThockInt16(kind);
        WriteWavFile(path, pcm, kSampleRate);
      } catch (...) {
        // Ignore read-only paths
      }
    }
  }
}

}  // namespace SoundSynthesizer

namespace WavLoader {

std::vector<float> TrimLeadingSilenceAndFade(const std::vector<float>& mono) {
  float peak = 0.0f;
  for (float v : mono) {
    peak = std::max(peak, std::abs(v));
  }
  if (peak <= 0.015f) {
    return mono;
  }

  const float threshold = std::max(peak * 0.075f, 0.012f);
  std::size_t first_attack = 0;
  for (std::size_t i = 0; i < mono.size(); ++i) {
    if (std::abs(mono[i]) >= threshold) {
      first_attack = i;
      break;
    }
  }

  if (first_attack <= 24) {
    return mono;
  }

  const std::size_t start = first_attack > 12 ? (first_attack - 12) : 0;
  const std::size_t len = mono.size() - start;
  if (len < 32) {
    return mono;
  }

  std::vector<float> trimmed(mono.begin() + static_cast<std::ptrdiff_t>(start),
                             mono.end());

  const std::size_t fade_in = std::min<std::size_t>(12, len / 4);
  for (std::size_t i = 0; i < fade_in; ++i) {
    const float w = static_cast<float>(
        0.5 * (1.0 - std::cos(3.14159265358979323846 * i / fade_in)));
    trimmed[i] *= w;
  }

  const std::size_t fade_out = std::min<std::size_t>(96, len / 3);
  const std::size_t fade_start = len - fade_out;
  for (std::size_t i = 0; i < fade_out; ++i) {
    const float w = static_cast<float>(
        0.5 * (1.0 + std::cos(3.14159265358979323846 * i / fade_out)));
    trimmed[fade_start + i] *= w;
  }

  return trimmed;
}

std::vector<float> PitchShiftHermite(const std::vector<float>& input,
                                     double pitch_ratio) {
  if (input.size() < 4 || std::abs(pitch_ratio - 1.0) < 0.0005) {
    return input;
  }

  const std::size_t new_len = std::max<std::size_t>(
      16, static_cast<std::size_t>(input.size() / pitch_ratio));
  std::vector<float> output(new_len);

  for (std::size_t i = 0; i < new_len; ++i) {
    const double pos = static_cast<double>(i) * pitch_ratio;
    const std::size_t idx = static_cast<std::size_t>(pos);
    const double frac = pos - static_cast<double>(idx);
    const double ym1 = idx >= 1 ? static_cast<double>(input[idx - 1]) : 0.0;
    const double y0 = idx < input.size() ? static_cast<double>(input[idx]) : 0.0;
    const double y1 =
        idx + 1 < input.size() ? static_cast<double>(input[idx + 1]) : 0.0;
    const double y2 =
        idx + 2 < input.size() ? static_cast<double>(input[idx + 2]) : 0.0;

    const double c0 = y0;
    const double c1 = 0.5 * (y1 - ym1);
    const double c2 = ym1 - 2.5 * y0 + 2.0 * y1 - 0.5 * y2;
    const double c3 = 0.5 * (y2 - ym1) + 1.5 * (y0 - y1);
    const double val = ((c3 * frac + c2) * frac + c1) * frac + c0;
    output[i] = static_cast<float>(std::clamp(val, -1.0, 1.0));
  }
  return output;
}

std::vector<float> LoadWavAsMono48000(const std::filesystem::path& file_path,
                                      bool auto_trim_lead_silence) {
  std::ifstream is(file_path, std::ios::binary | std::ios::ate);
  if (!is) {
    throw std::runtime_error("Cannot open WAV file: " + file_path.string());
  }
  const std::streamsize raw_size = is.tellg();
  if (raw_size < 44) {
    throw std::runtime_error("WAV file too short: " + file_path.string());
  }
  is.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> raw(static_cast<std::size_t>(raw_size));
  if (!is.read(reinterpret_cast<char*>(raw.data()), raw_size)) {
    throw std::runtime_error("Failed reading WAV file: " + file_path.string());
  }

  if (std::memcmp(raw.data(), "RIFF", 4) != 0 ||
      std::memcmp(raw.data() + 8, "WAVE", 4) != 0) {
    throw std::runtime_error("Not RIFF/WAVE format: " + file_path.string());
  }

  std::uint16_t audio_format = 0;
  std::uint16_t channels = 0;
  std::int32_t sample_rate = 0;
  std::uint16_t bits_per_sample = 0;
  std::size_t data_offset = 0;
  bool has_data = false;
  std::uint32_t data_length = 0;

  std::size_t pos = 12;
  while (pos + 8 <= raw.size()) {
    const std::uint8_t* hdr = raw.data() + pos;
    const std::int32_t chunk_size_signed = ReadI32LE(hdr + 4);
    const std::size_t payload_pos = pos + 8;
    if (chunk_size_signed < 0) {
      break;
    }
    const std::size_t chunk_size = static_cast<std::size_t>(chunk_size_signed);
    if (payload_pos + chunk_size > raw.size()) {
      break;
    }

    if (std::memcmp(hdr, "fmt ", 4) == 0 && chunk_size >= 16) {
      audio_format = ReadU16LE(raw.data() + payload_pos);
      channels = ReadU16LE(raw.data() + payload_pos + 2);
      sample_rate = ReadI32LE(raw.data() + payload_pos + 4);
      bits_per_sample = ReadU16LE(raw.data() + payload_pos + 14);
    } else if (std::memcmp(hdr, "data", 4) == 0) {
      data_offset = payload_pos;
      data_length = static_cast<std::uint32_t>(chunk_size);
      has_data = true;
      break;
    }

    const std::size_t step = chunk_size + (chunk_size & 1U);
    pos = payload_pos + step;
  }

  if (!has_data || channels == 0 || sample_rate <= 0) {
    throw std::runtime_error("Missing fmt or data chunk: " + file_path.string());
  }
  if (audio_format != 1 && audio_format != 3) {
    throw std::runtime_error("Only PCM or IEEE Float WAV supported: " +
                             file_path.string());
  }

  const int bytes_per_sample = bits_per_sample / 8;
  const int frame_size = bytes_per_sample * channels;
  if (frame_size <= 0) {
    throw std::runtime_error("Invalid WAV bit/channel layout: " +
                             file_path.string());
  }

  std::size_t frame_count = data_length / static_cast<std::size_t>(frame_size);
  const std::size_t max_input_frames =
      static_cast<std::size_t>(sample_rate) * 2U;
  frame_count = std::min(frame_count, max_input_frames);

  std::vector<float> mono(frame_count);
  for (std::size_t f = 0; f < frame_count; ++f) {
    const std::size_t frame_offset = data_offset + f * static_cast<std::size_t>(frame_size);
    float sum = 0.0f;
    for (std::uint16_t ch = 0; ch < channels; ++ch) {
      const std::size_t sample_offset =
          frame_offset + static_cast<std::size_t>(ch) * static_cast<std::size_t>(bytes_per_sample);
      sum += ReadNormalizedSample(raw.data() + sample_offset, audio_format,
                                  bits_per_sample);
    }
    mono[f] = sum / static_cast<float>(channels);
  }

  if (mono.empty()) {
    return {0.0f};
  }

  if (sample_rate != kSampleRate) {
    std::size_t target_len = static_cast<std::size_t>(
        (static_cast<std::int64_t>(mono.size()) * kSampleRate) / sample_rate);
    target_len = std::clamp<std::size_t>(target_len, 1, kMaxWavDurationSamples);

    std::vector<float> resampled(target_len);
    const double ratio =
        static_cast<double>(mono.size() - 1) /
        static_cast<double>(std::max<std::size_t>(1, target_len - 1));
    for (std::size_t i = 0; i < target_len; ++i) {
      const double src_idx = static_cast<double>(i) * ratio;
      const std::size_t idx0 = static_cast<std::size_t>(src_idx);
      const std::size_t idx1 = std::min(idx0 + 1, mono.size() - 1);
      const double frac = src_idx - static_cast<double>(idx0);
      resampled[i] = static_cast<float>(
          mono[idx0] * (1.0 - frac) + mono[idx1] * frac);
    }
    mono = std::move(resampled);
  }

  if (auto_trim_lead_silence) {
    mono = TrimLeadingSilenceAndFade(mono);
  }

  return mono;
}

}  // namespace WavLoader

std::shared_ptr<const SoundBank> LoadProfileBank(
    SoundProfile profile,
    MouseProfile mouse_profile,
    const std::filesystem::path& profiles_dir,
    const std::filesystem::path& mouse_dir,
    const std::filesystem::path& custom_sounds_dir,
    std::string* warnings_out) {
  if (warnings_out) warnings_out->clear();

  const auto fallback = SoundSynthesizer::CreateFallbackSamples();
  auto bank = std::make_shared<SoundBank>();
  LoadKeyboardSounds(*bank, profile, profiles_dir, custom_sounds_dir, fallback,
                     warnings_out);
  LoadMouseSounds(*bank, mouse_profile, mouse_dir, custom_sounds_dir, fallback,
                  warnings_out);
  return bank;
}

}  // namespace ks
