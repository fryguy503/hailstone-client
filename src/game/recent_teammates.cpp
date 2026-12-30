#include "game/group.h"

#include <algorithm>
#include <charconv>
#include <utility>

#include "core/ascii_case.h"
#include "core/ini_file.h"
#include "core/process_serial.h"
#include "game/combat.h"
#include "game/social.h"
#include "game/world_state.h"

namespace hailstone::game {

namespace {

// Names double as note keys and destinations in a GroupInvite's 64-byte field.
bool player_name(std::string_view name) {
    return !name.empty() && name.size() < 64 && std::all_of(name.begin(), name.end(), [](char c) {
        return (ascii_lower(c) >= 'a' && ascii_lower(c) <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '\'';
    });
}

std::string key(std::string_view name) {
    std::string result(name);
    std::transform(result.begin(), result.end(), result.begin(), ascii_lower);
    return result;
}

const RecentTeammate* member(const RecentGroup& group, std::string_view name) {
    for (const auto& m : group.members)
        if (iequals(m.name, name)) return &m;
    return nullptr;
}

} // namespace

bool RecentTeammates::valid_note(std::string_view text) {
    // Count Unicode code points, rejecting controls, overlong encodings,
    // surrogates and partial UTF-8 at the end of an edit.
    int count = 0;
    while (!text.empty()) {
        const auto lead = static_cast<unsigned char>(text.front());
        if (++count > kMaxNoteChars || lead < 32 || lead == 127) return false;
        text.remove_prefix(1);
        if (lead < 0x80) continue;
        if (lead < 0xc2 || lead > 0xf4) return false;
        const std::size_t rest = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (text.size() < rest) return false;
        const auto second = static_cast<unsigned char>(text.front());
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) return false;
        for (std::size_t i = 0; i < rest; ++i)
            if ((text[i] & 0xc0) != 0x80) return false;
        text.remove_prefix(rest);
    }
    return true;
}

bool RecentTeammates::contains(std::string_view name) const {
    return std::any_of(groups_.begin(), groups_.end(), [&](const RecentGroup& g) { return member(g, name); });
}

const std::string& RecentTeammates::note(std::string_view name) const {
    static const std::string empty;
    const auto it = notes_.find(key(name));
    return it == notes_.end() ? empty : it->second;
}

bool RecentTeammates::set_note(std::string_view name, std::string_view text) {
    if (!contains(name) || !valid_note(text)) return false;
    if (note(name) == text) return true;
    if (text.empty()) notes_.erase(key(name));
    else notes_[key(name)] = text;
    changed();
    return true;
}

void RecentTeammates::observe(const GroupState& group, const WorldState& world, const GuildState& guild,
                              std::string_view me, std::int64_t now) {
    if (!group.active || me.empty()) {
        grouped_ = false;
        return;
    }
    RecentGroup next;
    next.zone = world.zone_long_name.empty() ? world.zone_short_name : world.zone_long_name;
    next.when = now;
    std::size_t shared = 0;
    bool corrected = false;
    for (const auto& slot : group.slots) {
        if (!player_name(slot.name) || iequals(slot.name, me) || member(next, slot.name)) continue;
        const auto* spawn = slot.merc ? nullptr : group.member_spawn(world, slot);
        if (slot.merc || (spawn && spawn->mercenary)) {
            // A roster can omit the mercenary flag. If a later spawn clears up
            // its identity, drop this entry instead of keeping it as a leaver.
            const auto matches = [&](const auto& m) { return iequals(m.name, slot.name); };
            if (grouped_ && std::erase_if(groups_.front().members, matches)) {
                corrected = true;
                if (!contains(slot.name)) notes_.erase(key(slot.name));
            }
            continue;
        }
        if (spawn && (spawn->is_npc || (world.player_id && spawn->id == world.player_id))) continue;
        const auto* old = grouped_ ? member(groups_.front(), slot.name) : nullptr;
        if (old) ++shared;
        auto& m = next.members.emplace_back();
        m.name = slot.name;
        // EQEmu sends placeholder levels in the roster. Keep only what was visible
        // on a player spawn, including across a zone change or a disconnect.
        if (!spawn || spawn->is_corpse || slot.offline) {
            if (old) m = *old;
        } else {
            if (spawn->anon == 0) {
                m.level = spawn->level;
                m.class_id = spawn->class_id;
                m.race = spawn->race;
                m.gender = spawn->gender;
            }
            if (name_sprite_shows_guild(*spawn, 3)) m.guild = guild.name_of(spawn->guild_id);
        }
        if (next.members.size() == kGroupSlots - 1) break;
    }
    if (corrected && groups_.front().members.empty()) {
        groups_.erase(groups_.begin());
        grouped_ = false;
    }
    if (next.members.empty()) {
        grouped_ = false;
        if (corrected) changed();
        return;
    }
    // One entry while a party fills up. Keep people who leave as it winds
    // down. A replacement starts a new roster, as does a confirmed disband.
    if (grouped_ && shared == next.members.size()) {
        auto& last = groups_.front();
        bool dirty = corrected;
        for (auto& m : last.members) {
            if (const auto* current = member(next, m.name); current && *current != m) {
                m = *current;
                dirty = true;
            }
        }
        if (!next.zone.empty() && last.zone != next.zone) {
            last.zone = std::move(next.zone);
            last.when = now;
            dirty = true;
        }
        if (!dirty) return;
    } else if (grouped_ && shared == groups_.front().members.size()) {
        groups_.front() = std::move(next);
    } else {
        groups_.insert(groups_.begin(), std::move(next));
        grouped_ = true;
        if (groups_.size() > kMaxGroups) {
            auto expired = std::move(groups_.back().members);
            groups_.pop_back();
            for (const auto& m : expired)
                if (!contains(m.name)) notes_.erase(key(m.name));
        }
    }
    changed();
}

void RecentTeammates::load(const std::filesystem::path& path) {
    groups_.clear();
    notes_.clear();
    grouped_ = false;
    path_ = path;
    character_id_ = core::next_process_identity();
    ++revision_;
    IniFile ini;
    if (path.empty() || !ini.load(path, IniFile::ValueWhitespace::Preserve)) return;
    for (int i = 0; i < kMaxGroups; ++i) {
        const std::string section = "Group" + std::to_string(i);
        const auto when = ini.get_string(section, "When");
        if (when.empty()) continue; // (none, or a damaged one: the groups after it still count)
        RecentGroup group;
        const auto result = std::from_chars(when.data(), when.data() + when.size(), group.when);
        if (result.ec != std::errc{} || result.ptr != when.data() + when.size() || group.when < 0) continue;
        group.zone = ini.get_string(section, "Zone");
        for (int j = 0; j < kGroupSlots - 1; ++j) {
            const std::string suffix = std::to_string(j);
            const auto name = ini.get_string(section, "Name" + suffix);
            if (!player_name(name) || member(group, name)) continue;
            const auto number = [&](const char* field, int max, int unknown = 0) {
                const int n = ini.get_int(section, field + suffix, unknown);
                return static_cast<std::uint32_t>(n >= 0 && n <= max ? n : unknown);
            };
            auto& m = group.members.emplace_back();
            m.name = name;
            m.guild = ini.get_string(section, "Guild" + suffix);
            m.level = number("Level", 255);
            m.class_id = number("Class", 255);
            m.race = number("Race", 65535);
            m.gender = number("Gender", 2, 2);
            if (auto text = ini.get("Notes", name); text && !text->empty() && valid_note(*text))
                notes_[key(name)] = std::move(*text);
        }
        if (!group.members.empty()) groups_.push_back(std::move(group));
    }
}

void RecentTeammates::changed() {
    ++revision_;
    if (path_.empty()) return;
    IniFile ini;
    for (std::size_t i = 0; i < groups_.size(); ++i) {
        const auto& group = groups_[i];
        const std::string section = "Group" + std::to_string(i);
        ini.set(section, "When", std::to_string(group.when));
        ini.set(section, "Zone", group.zone);
        for (std::size_t j = 0; j < group.members.size(); ++j) {
            const auto& m = group.members[j];
            const std::string suffix = std::to_string(j);
            ini.set(section, "Name" + suffix, m.name);
            ini.set(section, "Guild" + suffix, m.guild);
            ini.set(section, "Level" + suffix, std::to_string(m.level));
            ini.set(section, "Class" + suffix, std::to_string(m.class_id));
            ini.set(section, "Race" + suffix, std::to_string(m.race));
            ini.set(section, "Gender" + suffix, std::to_string(m.gender));
        }
    }
    for (const auto& [name, text] : notes_) ini.set("Notes", name, text);
    ini.save_later(path_);
}

} // namespace hailstone::game
