#pragma once

#include "types.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace ks {

struct SoundBank {
  SoundProfile profile = SoundProfile::HayyothMastered;
  MouseProfile mouse_profile = MouseProfile::Default;
  std::array<std::vector<std::vector<float>>, kSoundKindCount> variants;
};

namespace SoundSynthesizer {

std::vector<std::int16_t> SynthesizeThockInt16(SoundKind kind);
std::vector<float> SynthesizeThockFloat(SoundKind kind);
std::array<std::vector<float>, kSoundKindCount> CreateFallbackSamples();
void WriteWavFile(const std::filesystem::path& path,
                  const std::vector<std::int16_t>& samples,
                  int sample_rate = kSampleRate);
void EnsureDefaultWavFiles(const std::filesystem::path& sounds_dir);

}  // namespace SoundSynthesizer

namespace WavLoader {

std::vector<float> LoadWavAsMono48000(const std::filesystem::path& file_path,
                                      bool auto_trim_lead_silence = true);
std::vector<float> TrimLeadingSilenceAndFade(const std::vector<float>& mono);
std::vector<float> PitchShiftHermite(const std::vector<float>& input,
                                     double pitch_ratio);

}  // namespace WavLoader

std::shared_ptr<const SoundBank> LoadProfileBank(
    SoundProfile profile,
    MouseProfile mouse_profile,
    const std::filesystem::path& profiles_dir,
    const std::filesystem::path& mouse_dir,
    const std::filesystem::path& custom_sounds_dir,
    std::string* warnings_out = nullptr);

}  // namespace ks
