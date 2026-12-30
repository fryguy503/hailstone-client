#pragma once
#include "app/settings_profile.h"
#include <map>
#include <optional>
#include <span>
#include <string_view>

namespace hailstone::app {

// Logical names (including ui-<pack>.txt) with their most recent contents. No filesystem access.
using ProfileFiles = std::map<std::string, std::optional<std::string>>;
// For a capture-only copy of the files. Never use this copy as a merge destination.
void add_profile_defaults(ProfileFiles& files);
std::vector<ProfileField> capture_profile_fields(const ProfileFiles& files, std::string_view pack);
std::string profile_field_id(const ProfileField& field);
std::string profile_field_label(const ProfileField& field);
// Display only. The first line fits a row, the rest is available in its tooltip.
std::string profile_field_value(const ProfileField& field);
bool valid_profile_field(const ProfileField& field, bool portable);
bool automatic_profile_field(const ProfileField& field);
// Zero-based slot for matching a selected plain social against the character's Lua socials.
std::optional<int> profile_social_slot(const ProfileField& field);
// Merge into existing contents, preserving unrelated values. On error discard the local copy.
bool merge_profile_fields(ProfileFiles& files, std::string_view pack, std::span<const ProfileField> fields,
                          std::string& error);

} // namespace hailstone::app
