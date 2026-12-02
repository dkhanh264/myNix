#pragma once

#include "types.hpp"

#include <filesystem>

namespace ks {

std::filesystem::path DefaultConfigPath();
std::filesystem::path DefaultCustomSoundsDir();
std::filesystem::path DefaultProfilesDir();
std::filesystem::path DefaultMouseDir();
std::filesystem::path DefaultIconsDir();
std::filesystem::path DefaultSocketPath();
std::filesystem::path DefaultLockPath();

bool LoadConfig(const std::filesystem::path& config_path, AppConfig& cfg);
bool SaveConfigAtomic(const std::filesystem::path& config_path,
                      const AppConfig& cfg);

}  // namespace ks
