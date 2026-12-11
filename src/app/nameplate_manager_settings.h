// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy. See THIRD_PARTY.md and licenses/nameplate-manager.txt.
#pragma once

#include <cstdint>
#include <filesystem>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace hailstone::app::nameplates {

inline constexpr std::size_t max_profile_bytes = 32768;
inline constexpr std::size_t max_profiles = 16;
inline constexpr std::size_t max_rules = 64;

constexpr char lowercase_ascii(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

struct Rule {
    std::string name, kind = "any";
    bool exact = false, enabled = true, hide = false;
    std::uint32_t color = 0xe5b454;
    double scale = 1;
    std::string folded_name;
};

class Settings {
public:
    Settings();
    bool boolean(std::string_view key) const;
    double number(std::string_view key) const;
    std::string_view text(std::string_view key) const;
    const std::vector<Rule>& rules() const { return rules_; }
    bool set(std::string_view key, bool value);
    bool set_text(std::string_view key, std::string_view value);
    static std::optional<Settings> import(std::string_view text);
    std::string export_text() const;

private:
    using Value = std::variant<bool, double, std::string>;
    std::unordered_map<std::string_view, Value> values_;
    std::vector<Rule> rules_;
};

using Profiles = std::map<std::string, Settings, std::less<>>;

struct SettingsData {
    Settings settings;
    Profiles profiles;
};

std::filesystem::path legacy_crest_lua_path(const std::filesystem::path& data_dir, std::string_view world_host,
                                          std::string_view world_name, std::string_view character);

class Store {
public:
    // A path change drops the old character state immediately. A late read only owns its result.
    void open(const std::filesystem::path& character_dir, const std::filesystem::path& legacy_lua = {});
    void poll();
    const Settings& settings() const { return data_.settings; }
    const Profiles& profiles() const { return data_.profiles; }
    const std::string& profile_text() const { return text_; }
    std::uint64_t revision() const { return revision_; }
    bool ready() const { return !loading_.valid(); }
    bool enabled() const { return enabled_; }
    bool apply(std::string_view text);
    bool save_profile(std::string_view name, std::string_view text);
    bool rename_profile(std::string_view name, std::string_view replacement);
    bool delete_profile(std::string_view name);
    // The layout picker checks for a source file without decoding it. Copy validates it before saving.
    bool has_saved_layout(const std::filesystem::path& character_dir) const;
    bool copy_from(const std::filesystem::path& character_dir);

private:
    SettingsData data_;
    std::string text_ = data_.settings.export_text();
    std::filesystem::path file_;
    std::filesystem::path legacy_lua_;
    std::future<SettingsData> loading_;
    std::uint64_t revision_ = 1;
    bool enabled_ = false;

    bool is_other_character(const std::filesystem::path& character_dir) const;
    std::filesystem::path legacy_copy_source(const std::filesystem::path& character_dir) const;
    bool save(SettingsData data, bool replace_pending_load = false);
};

} // namespace hailstone::app::nameplates
