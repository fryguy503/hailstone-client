#include "app/settings_profile_session.h"

#include <algorithm>
#include <map>
#include <set>

#include "app/settings_profile_fields.h"
#include "app/settings_profile_store.h"
#include "core/ascii_case.h"
#include "core/character_import_transaction.h"
#include "core/file_writer.h"
#include "core/path_utf8.h"
#include "core/windows_names.h"
#include "game/lua_social.h"
#include "platform/read_only_directory.h"

namespace hailstone::app {
namespace {

namespace fs = std::filesystem;
using Action = SettingsProfilesUi::Action;
using Directory = platform::ReadOnlyDirectory;

std::vector<std::string> filenames(const std::string& pack) {
    return {"hailstone.ini", "options.ini", "chat.ini", "hotbuttons.ini", "UI.ini", "ui-" + pack + ".txt"};
}

CharacterImportDestination destinations(const ProfileLocation& location) {
    return [dir = location.character, names = filenames(location.pack)](std::string_view id) -> std::optional<fs::path> {
        if (std::ranges::find(names, id) == names.end()) return {};
        return dir / id;
    };
}

bool read_files(const fs::path& dir, const std::string& pack, ProfileFiles& files, std::string& error,
                bool config_only = false) {
    for (const auto& name : filenames(pack)) {
        if (config_only && name != "hailstone.ini") continue;
        const auto path = dir / name;
        if (!core::file_writer().flush(path)) {
            error = "Wait for the character's settings to save and try again.";
            return false;
        }
        if (!read_character_import_target(path, files[name], error)) return false;
    }
    return true;
}

std::vector<ProfileField> capture(ProfileFiles files, const std::string& pack, const fs::path& dir,
                                  const std::string& layout = {}) {
    if (!layout.empty() && !files["UI.ini"]) files["UI.ini"] = layout;
    add_profile_defaults(files);
    auto result = capture_profile_fields(files, pack);
    // A Lua file takes precedence over the plain social. Never offer the shadowed commands as active.
    std::erase_if(result, [&](const ProfileField& field) {
        const auto slot = profile_social_slot(field);
        if (!slot) return false;
        std::string error;
        std::optional<std::string> script;
        return !read_character_import_target(dir / "socials" / game::lua_social_file_name(*slot), script, error) ||
               script.has_value();
    });
    return result;
}

using Values = std::map<std::string, std::string>;
Values values(std::span<const ProfileField> fields) {
    Values out;
    for (const auto& field : fields) out.emplace(profile_field_id(field), field.value);
    return out;
}

std::vector<ProfileField> select_fields(const SettingsProfile& source, const ProfileSelection& ids) {
    std::set<std::string> wanted(ids.begin(), ids.end());
    std::vector<ProfileField> selected;
    if (wanted.size() != ids.size()) return {};
    for (const auto& field : source.fields)
        if (wanted.erase(profile_field_id(field))) selected.push_back(field);
    if (!wanted.empty()) return {};
    return selected;
}

bool has_actions(const ProfileField& field) {
    return field.group == ProfileGroup::Hotbars || field.group == ProfileGroup::Socials;
}

} // namespace

bool ProfileLocation::valid() const {
    if (!data.is_absolute() || !character.is_absolute() || pack.empty() || pack.size() > 128 ||
        is_windows_aliased_part(pack) || !std::ranges::all_of(pack, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '.' || c == '-' || c == '_';
        })) return false;
    const auto relative = character.lexically_relative(data);
    return !relative.empty() && relative != "." && relative == relative.lexically_normal() &&
           *relative.begin() != "..";
}

fs::path ProfileLocation::library() const { return data / "settings-profiles" / pack; }
fs::path ProfileLocation::preferences() const { return character / ("settings-profiles-" + pack + ".hsgrp"); }
fs::path ProfileLocation::backups() const { return character / "settings-profile-backups" / pack; }

std::vector<ProfileEvent> ProfileEvents::observe(bool grouped, bool raiding, TimePoint now) {
    std::vector<ProfileEvent> events;
    if (login_) events.push_back(ProfileEvent::Login);
    login_ = false;
    if (!entered_) entered_ = now;
    const bool settled = now - *entered_ >= kRosterWait;
    const auto update = [&](Membership& last, bool member, ProfileEvent join, ProfileEvent leave) {
        if (!member && !settled) return; // the roster may still be on its way
        if (last.known && member != last.member) events.push_back(member ? join : leave);
        // A roster seen while the login's wait runs is the one the character came with.
        last = {true, member};
    };
    update(group_, grouped, ProfileEvent::JoinGroup, ProfileEvent::LeaveGroup);
    update(raid_, raiding, ProfileEvent::JoinRaid, ProfileEvent::LeaveRaid);
    return events;
}

bool SettingsProfileSession::fail(std::string message) {
    view_.message = std::move(message);
    view_.error = true;
    return false;
}

bool SettingsProfileSession::start(std::optional<ProfileEvent> event, std::string inherited_layout) {
    if (!location_.valid()) return fail("The character or user interface folder is unavailable.");
    std::string error;
    if (!load_profile_preferences(location_.preferences(), view_.preferences, error)) return fail(error);
    std::optional<SettingsProfile> triggered;
    if (event) {
        const auto& rules = view_.preferences.rules;
        const auto rule = std::ranges::find(rules, *event, &ProfileRule::event);
        if (rule == rules.end() || rule->mode == ProfileMode::Paused) return false;
        triggered = read_settings_profile(location_.library(), rule->profile, error);
        if (!triggered || triggered->pack != location_.pack || settings_profile_revision(*triggered) != rule->revision)
            return fail("Trigger skipped. The profile changed or is missing. Review and save the trigger again.");
        auto selected = select_fields(*triggered, rule->ids);
        if (selected.empty()) return fail("Trigger skipped. Review its selection again.");
        pending_rule_ = *rule;
        if (rule->mode == ProfileMode::Automatic) {
            if (!std::ranges::all_of(selected, automatic_profile_field))
                return fail("Trigger skipped. These settings need review.");
            automatic_ = std::move(selected);
            source_ = std::move(*triggered);
            return true;
        }
    }

    layout_ = std::move(inherited_layout);
    if (!refresh()) return false;
    view_.character = path_utf8(location_.character.filename());
    view_.profiles = list_settings_profiles(location_.library());
    const auto world = location_.character.parent_path();
    if (const auto folder = Directory::open(world, Directory::Sharing::Writes)) {
        if (const auto entries = folder->list(4096)) {
            for (const auto& entry : *entries) {
                if (entry.type != Directory::EntryType::Directory ||
                    iequals(path_utf8(entry.name), view_.character)) continue;
                characters_.push_back(world / entry.name);
            }
            std::ranges::sort(characters_);
            for (const auto& dir : characters_) view_.characters.push_back(path_utf8(dir.filename()));
        }
    }
    if (triggered) {
        view_.prompted = true;
        view_.message = "A saved trigger is ready. Review the changes or skip this time.";
        return inspect(std::move(*triggered), Source::Saved, &pending_rule_->ids);
    }
    return inspect({"", location_.pack, current_}, Source::Current);
}

bool SettingsProfileSession::refresh() {
    ProfileFiles files;
    std::string error;
    if (!read_files(location_.character, location_.pack, files, error)) return fail(error);
    current_ = capture(std::move(files), location_.pack, location_.character, layout_);
    view_.can_undo = has_character_import_backup(location_.backups(), destinations(location_));
    return true;
}

void SettingsProfileSession::rebuild(const ProfileSelection* selection) {
    Values before;
    for (const auto& field : current_) before.emplace(profile_field_id(field), profile_field_value(field));
    std::set<std::string> wanted;
    if (selection) wanted.insert(selection->begin(), selection->end());
    view_.rows.clear();
    for (const auto& field : source_.fields) {
        const auto id = profile_field_id(field);
        const auto existing = before.find(id);
        const bool selected = selection ? wanted.contains(id) : field.group != ProfileGroup::Socials;
        view_.rows.push_back({field.group, id, profile_field_label(field),
                              existing == before.end() ? std::string{} : existing->second, profile_field_value(field),
                              valid_profile_field(field, true), automatic_profile_field(field), selected});
    }
}

bool SettingsProfileSession::inspect(SettingsProfile profile, Source source, const ProfileSelection* selection) {
    if (profile.pack != location_.pack) return fail("Switch to the profile's user interface before importing it.");
    view_.source = source;
    source_ = std::move(profile);
    view_.name = source_.name;
    rebuild(selection);
    return true;
}

bool SettingsProfileSession::check_source() {
    if (view_.source != Source::Saved && !pending_rule_) return true;
    std::string error;
    const auto saved = read_settings_profile(location_.library(), source_.name, error);
    if (!saved || *saved != source_) return fail("The saved profile changed. Select it again to review it.");
    if (pending_rule_) {
        ProfilePreferences prefs;
        if (!load_profile_preferences(location_.preferences(), prefs, error) ||
            std::ranges::find(prefs.rules, *pending_rule_) == prefs.rules.end())
            return fail("The trigger changed. Review it again.");
    }
    return true;
}

// Re-read at commit. A moved window must not prevent an unrelated audio change or be overwritten by it.
bool SettingsProfileSession::apply(std::span<const ProfileField> fields) {
    ProfileFiles files;
    std::string error;
    const bool automatic = !automatic_.empty();
    if (!check_source() || fields.empty()) return false;
    if (!read_files(location_.character, location_.pack, files, error, automatic)) return fail(error);
    std::vector<CharacterImportChange> changes;
    const auto seen = values(current_);
    const auto now = values(capture(files, location_.pack, location_.character, layout_));
    std::vector<ProfileField> updates;
    for (const auto& field : fields) {
        const auto id = profile_field_id(field);
        const auto fresh = now.find(id);
        if (!automatic) {
            const auto old = seen.find(id);
            if ((old == seen.end()) != (fresh == now.end()) || (old != seen.end() && old->second != fresh->second))
                return fail("A selected setting changed. Select the source again to review the new values.");
            if (const auto slot = profile_social_slot(field)) {
                const auto file = "socials/" + game::lua_social_file_name(*slot);
                const auto path = location_.character / file;
                std::optional<std::string> script;
                if (!read_character_import_target(path, script, error) || script)
                    return fail("A Lua social occupies this slot. Deselect the plain social to continue.");
                changes.push_back({file, path, {}, {}});
            }
        }
        // An inherited default already in effect should stay inherited. In particular, a trigger
        // that changes nothing must not replace the player's last useful backup.
        if (fresh == now.end() || fresh->second != field.value) updates.push_back(field);
    }
    auto merged = files;
    if (!layout_.empty() && !automatic && !merged["UI.ini"]) merged["UI.ini"] = layout_;
    const auto base = merged;
    if (!merge_profile_fields(merged, location_.pack, updates, error)) return fail(error);
    const auto resolve = destinations(location_);
    std::vector<std::string> edited;
    for (auto& [name, text] : merged) {
        const auto path = resolve(name);
        if (!path || !base.contains(name)) return fail("Unknown profile destination.");
        if (base.at(name) == text) continue;
        changes.push_back({name, *path, files.at(name), std::move(text)});
        edited.push_back(name);
    }
    if (edited.empty()) {
        view_.message = "The selected settings already match.";
        return true;
    }
    if (!commit_character_import(location_.backups(), changes, error)) return fail(error);
    changed_ = std::move(edited);
    view_.message = "Applied the selected settings. Undo is available until those files change.";
    return true;
}

bool SettingsProfileSession::commit_automatic() {
    if (!pending_rule_ || pending_rule_->mode != ProfileMode::Automatic || automatic_.empty() ||
        !std::ranges::all_of(automatic_, automatic_profile_field))
        return fail("This trigger needs review.");
    return apply(automatic_);
}

bool SettingsProfileSession::involves_actions(const Request& request) const {
    if (request.action == Action::Undo) return true;
    return request.action == Action::Apply &&
           std::ranges::any_of(select_fields(source_, request.ids), has_actions);
}

bool SettingsProfileSession::change_preferences(const Request& request) {
    std::string error;
    ProfilePreferences prefs;
    if (!load_profile_preferences(location_.preferences(), prefs, error)) return fail(error);
    if (prefs != view_.preferences) return fail("Quick groups or triggers changed. Reopen Settings Profiles.");
    if (request.action == Action::SaveGroup || request.action == Action::RemoveGroup) {
        auto it = std::ranges::find_if(prefs.groups, [&](const auto& g) { return iequals(g.name, request.text); });
        if (request.action == Action::RemoveGroup) {
            if (it == prefs.groups.end()) return fail("Quick group not found.");
            prefs.groups.erase(it);
            view_.message = "Deleted quick group.";
        } else {
            if (it != prefs.groups.end() && !request.overwrite) return fail("A quick group already has this name.");
            if (it == prefs.groups.end()) it = prefs.groups.emplace(prefs.groups.end());
            *it = {request.text, request.ids};
            view_.message = "Saved quick group for this character.";
        }
    } else {
        auto it = std::ranges::find(prefs.rules, request.event, &ProfileRule::event);
        if (request.action == Action::RemoveRule) {
            if (it == prefs.rules.end()) return fail("Trigger not found.");
            prefs.rules.erase(it);
            view_.message = "Deleted trigger.";
        } else {
            if (view_.source != Source::Saved) return fail("Save a profile before setting up a trigger.");
            if (!check_source()) return false;
            if (request.mode == ProfileMode::Automatic &&
                !std::ranges::all_of(select_fields(source_, request.ids), automatic_profile_field))
                return fail("These settings need review before applying.");
            if (it != prefs.rules.end() && !request.overwrite) return fail("This event already has a trigger.");
            if (it == prefs.rules.end()) it = prefs.rules.emplace(prefs.rules.end());
            *it = {request.event, request.mode, source_.name, request.ids, settings_profile_revision(source_)};
            view_.message = "Saved trigger for this character.";
        }
    }
    if (!save_profile_preferences(location_.preferences(), prefs, error)) return fail(error);
    view_.preferences = std::move(prefs);
    return true;
}

bool SettingsProfileSession::handle(const Request& r, std::string inherited_layout) {
    changed_.clear();
    view_.error = false;
    view_.message.clear();
    view_.code.clear();
    if (!location_.valid() || !automatic_.empty()) return fail("Reopen Settings Profiles.");
    layout_ = std::move(inherited_layout);
    std::string error;
    if (r.action == Action::Current || r.action == Action::SelectCharacter || r.action == Action::SelectProfile ||
        r.action == Action::PreviewCode || r.action == Action::TestRule) {
        SettingsProfile incoming;
        Source source = Source::Current;
        const ProfileRule* rule = nullptr;
        if (r.action == Action::SelectCharacter) {
            if (r.index >= characters_.size()) return fail("Unknown character.");
            const auto& dir = characters_[r.index];
            ProfileFiles files;
            if (!read_files(dir, location_.pack, files, error)) return fail(error);
            source = Source::Character;
            incoming = {view_.characters[r.index], location_.pack, capture(std::move(files), location_.pack, dir)};
        } else if (r.action == Action::PreviewCode) {
            auto decoded = decode_settings_profile(r.text, error);
            if (!decoded) return fail(error);
            incoming = std::move(*decoded);
            source = Source::Code;
        } else if (r.action != Action::Current) {
            if (r.action == Action::TestRule) {
                if (r.index >= view_.preferences.rules.size()) return fail("Unknown trigger.");
                rule = &view_.preferences.rules[r.index];
                if (rule->mode == ProfileMode::Paused) return fail("This trigger is disabled.");
            }
            auto saved = read_settings_profile(location_.library(), rule ? rule->profile : r.text, error);
            if (!saved) return fail(error);
            if (rule && (settings_profile_revision(*saved) != rule->revision || select_fields(*saved, rule->ids).empty()))
                return fail("The profile changed. Review and save the trigger again.");
            incoming = std::move(*saved);
            source = Source::Saved;
        }
        if (incoming.pack != location_.pack && source != Source::Current)
            return fail("Switch to the profile's user interface before importing it.");
        if (!refresh()) return false;
        pending_rule_.reset();
        view_.prompted = rule != nullptr;
        if (rule) {
            pending_rule_ = *rule;
            view_.message = "Test preview. No settings have changed.";
        }
        if (source == Source::Current) incoming = {"", location_.pack, current_};
        return inspect(std::move(incoming), source, rule ? &rule->ids : nullptr);
    }
    auto fields = select_fields(source_, r.ids);
    if (fields.empty() && (r.action == Action::Share || r.action == Action::Save || r.action == Action::Apply ||
                           r.action == Action::SaveGroup || r.action == Action::SaveRule))
        return fail("Select at least one valid setting.");
    switch (r.action) {
        case Action::Share: {
            const auto name = view_.source == Source::Saved ? source_.name : "Shared settings";
            view_.code = encode_settings_profile({name, location_.pack, std::move(fields)}, error);
            if (view_.code.empty()) return fail(error);
            break;
        }
        case Action::Save: {
            SettingsProfile profile{r.text, location_.pack, std::move(fields)};
            if (r.overwrite && view_.source == Source::Saved && iequals(r.text, source_.name) && !check_source())
                return false;
            if (!save_settings_profile(location_.library(), profile, r.overwrite, error)) return fail(error);
            view_.profiles = list_settings_profiles(location_.library());
            view_.message = "Saved profile. Apply it when you're ready.";
            pending_rule_.reset();
            view_.prompted = false;
            return inspect(std::move(profile), Source::Saved);
        }
        case Action::Remove:
            if (view_.source != Source::Saved || r.text != source_.name) return fail("Select the profile again.");
            if (!check_source()) return false;
            if (!remove_settings_profile(location_.library(), r.text, error)) return fail(error);
            view_.profiles = list_settings_profiles(location_.library());
            view_.message = "Deleted profile. Its triggers will skip this profile while it is missing.";
            pending_rule_.reset();
            view_.prompted = false;
            return inspect({"", location_.pack, current_}, Source::Current);
        case Action::Apply:
            if (view_.source != Source::Saved && view_.source != Source::Character)
                return fail("Save the profile and review it before applying.");
            if (!apply(fields)) return false;
            break;
        case Action::Undo:
            if (!restore_character_import(location_.backups(), destinations(location_), error, &changed_))
                return fail(error);
            view_.message = "Restored the previous character settings.";
            break;
        case Action::SaveGroup:
        case Action::RemoveGroup:
        case Action::SaveRule:
        case Action::RemoveRule:
            if (!change_preferences(r)) return false;
            break;
        default: return fail("Unknown profile request.");
    }
    if (r.action == Action::Apply || r.action == Action::Undo) {
        pending_rule_.reset();
        view_.prompted = false;
        if (!refresh()) return false;
        if (view_.source == Source::Current) source_.fields = current_;
    }
    rebuild(r.ids.empty() ? nullptr : &r.ids);
    return true;
}

} // namespace hailstone::app
