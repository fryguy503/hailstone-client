#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/settings_profile.h"

namespace hailstone::app {

inline constexpr std::size_t kMaxSettingsProfileCode = 64 * 1024;

// Absolute paths under the client's data folder. Use the reader thread for background loads.
std::vector<std::string> list_settings_profiles(const std::filesystem::path& dir);
std::optional<SettingsProfile> read_settings_profile(const std::filesystem::path& dir, std::string_view name,
                                                     std::string& error);
bool save_settings_profile(const std::filesystem::path& dir, const SettingsProfile& profile, bool overwrite,
                           std::string& error);
bool remove_settings_profile(const std::filesystem::path& dir, std::string_view name, std::string& error);
// Empty for invalid profiles. Consent refers to this exact snapshot, including its name and interface.
std::string settings_profile_revision(const SettingsProfile& profile);

// Sharing checks the portable subset on both sides. The caller selects it before encoding.
std::string encode_settings_profile(const SettingsProfile& profile, std::string& error);
std::optional<SettingsProfile> decode_settings_profile(std::string_view code, std::string& error);

// Quick groups and trigger consent are local. A missing file loads empty. A bad file fails with no active rules.
bool load_profile_preferences(const std::filesystem::path& file, ProfilePreferences& out, std::string& error);
bool save_profile_preferences(const std::filesystem::path& file, const ProfilePreferences& preferences,
                              std::string& error);

} // namespace hailstone::app
