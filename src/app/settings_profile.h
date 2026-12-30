#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hailstone::app {

// Persisted IDs refer to settings, never to files supplied by a profile.
enum class ProfileGroup : std::uint8_t {
    Layout, Chat, Keys, Hotbars, Socials, Game, Graphics, Audio, Addons, Alerts, Count
};

struct ProfileField {
    ProfileGroup group = ProfileGroup::Game;
    std::string section;
    std::string key;
    std::string value;
    bool operator==(const ProfileField&) const = default;
};

struct SettingsProfile {
    std::string name;
    std::string pack;
    std::vector<ProfileField> fields;
    bool operator==(const SettingsProfile&) const = default;
};

using ProfileSelection = std::vector<std::string>; // canonical field IDs
struct ProfileQuickGroup {
    std::string name;
    ProfileSelection ids;
    bool operator==(const ProfileQuickGroup&) const = default;
};

enum class ProfileEvent : std::uint8_t { Login, JoinGroup, JoinRaid, LeaveRaid, LeaveGroup, Count };
enum class ProfileMode : std::uint8_t { Paused, Ask, Automatic };
struct ProfileRule {
    ProfileEvent event = ProfileEvent::Login;
    ProfileMode mode = ProfileMode::Ask;
    std::string profile;
    ProfileSelection ids;
    // Binds prior consent to a particular snapshot. Replacing it requires another review.
    std::string revision;
    bool operator==(const ProfileRule&) const = default;
};

struct ProfilePreferences {
    std::vector<ProfileQuickGroup> groups;
    std::vector<ProfileRule> rules;
    bool operator==(const ProfilePreferences&) const = default;
};

} // namespace hailstone::app
