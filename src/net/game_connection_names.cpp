// GameConnection: the name change windows (CNameChangeWnd, CNameChangePetWnd, CNameChangeMercWnd, their
// commands and the rename answer's handler). The
// three are one window with its own strings, opcodes and ini key; the window models are app/lua_ui_names.cpp.

#include <algorithm>
#include <format>
#include <limits>

#include "core/ascii_case.h"
#include "core/byte_io.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "game/slash_commands.h"
#include "net/game_connection.h"
#include "net/packet_io.h"

namespace hailstone::net {

namespace {

// Opcodes not in EQEmu's RoF2 table: the mercenary's rename (both ways, Handle_Opcode_0x36db @0x4b91e0) and its
// two invitations (Handle_Opcode_0x63d7 @0x4b9020, the case at 0x4cd445 for 0x4cd9 @0x4b9040).
constexpr std::uint16_t kOpChangeMercName = 0x36db, kOpInvokeMercNameImmediate = 0x63d7, kOpInvokeMercNameLazy = 0x4cd9;

struct NameStrings {
    const char* ini_key;        // Preferences/<key> (0x6fb160 and the window's dialog handler 0x6fb6a0)
    std::uint32_t remind, open; // the prompt Open(1) / Open(0) shows (0x144a / 0x144b ...)
    std::uint32_t disable;      // the Disable Reminder question (dialog 100, 20 s)
    std::uint32_t confirm;      // the command's question (%1 the name; dialog 0x7c / 0x8c / 0x8d, 10 s)
    std::uint32_t dialog;
};
constexpr NameStrings kNames[GameConnection::kNameKinds] = {
    {"DisableNameChangeReminder", 5194, 5195, 5192, 5971, kConfirmNameChange},
    {"DisablePetNameChangeReminder", 4627, 4625, 4630, 4633, kConfirmPetNameChange},
    {"DisableMercNameChangeReminder", 4628, 4629, 4631, 4634, kConfirmMercNameChange},
};
constexpr std::string_view kRaceReminderKey = "DisableRaceChangeReminder";

} // namespace

void GameConnection::load_name_change_flags() {
    // The windows' constructors: CharacterIni_GetInt("Preferences", key, 0) > 0.
    for (int k = 0; k < kNameKinds; ++k)
        name_change_[static_cast<std::size_t>(k)].reminder_disabled =
            char_ini_get_ && char_ini_get_("Preferences", kNames[k].ini_key, 0) > 0;
}

void GameConnection::reset_identity_for_character() {
    race_change_ = {};
    skill_rank_text_.clear();
    character_fallback_pending_ = false;
    discard_questions([](const Confirmation& c) {
        return c.id == kConfirmCharacterNameApproval || c.id == kConfirmNameChangeApproval ||
               c.id == kConfirmRaceChange || c.id == kConfirmRaceReminderOff || c.id == kConfirmCharacterFallback;
    });
}

void GameConnection::show_character_fallback_notice() {
    character_fallback_pending_ = false;
    Confirmation c;
    c.id = kConfirmCharacterFallback;
    c.text = files_->strings.format(5119, {});
    c.timeout_ms = 6000;
    c.ok_only = true;
    ask(std::move(c));
}

bool GameConnection::handle_identity_packet(const AppPacket& p, bool world) {
    if (p.opcode == kOpServiceEndpointText) {
        if (world) {
            if (auto text = decode_service_endpoint_text(p)) service_endpoint_text_ = std::move(*text);
        }
        return true;
    }
    if (p.opcode == kOpCharacterSelectionFallback) {
        character_fallback_pending_ = true;
        if (!world && in_zone_before_exit()) show_character_fallback_notice();
        return true;
    }
    if (world && p.opcode != kOpCharacterGenderUpdate) return false;
    switch (p.opcode) {
    case kOpCharacterNameApprovalRequest:
    case kOpNameChangeApprovalRequest:
        if (auto request = decode_identity_approval_request(p); in_zone_before_exit() && request &&
            !request->proposed.empty()) {
            const bool rename = p.opcode == kOpNameChangeApprovalRequest;
            Confirmation c;
            c.id = rename ? kConfirmNameChangeApproval : kConfirmCharacterNameApproval;
            c.text = rename ? files_->strings.format(5974, std::vector<std::string>{request->handle, request->name, request->proposed})
                            : files_->strings.format(2167, std::vector<std::string>{request->handle, request->proposed});
            c.text += '\n' + files_->strings.format(2168, std::vector<std::string>{race_desc(request->race),
                                                                           class_desc(static_cast<std::int32_t>(request->class_id))});
            c.plain_text = true;
            c.timeout_ms = 25000;
            c.value = character_;
            c.offer = p;
            ask(std::move(c));
        }
        return true;
    case kOpCharacterTime:
        if (auto request = decode_character_time(p); in_zone_before_exit() && profile_ && request &&
            iequals(profile_->name, character_) && iequals(request->target, character_) &&
            !request->requester.empty() && request->birthday == 0 && request->minutes == 0) {
            send_zone(encode_character_time({request->requester, character_, profile_->birthday, profile_->time_played_min}));
        }
        return true;
    case kOpCharacterTitleUpdate:
        if (auto update = decode_local_character_title(p); profile_ && update && update->apply &&
            iequals(update->name, character_) && iequals(profile_->name, character_)) {
            if (auto me = world_.spawns.find(world_.player_id); me != world_.spawns.end() &&
                iequals(me->second.name, update->name)) {
                profile_->character_title = update->title;
            }
        }
        return true;
    case kOpCharacterGenderUpdate:
        if (auto update = decode_character_gender(p); update && update->gender <= 2) {
            auto spawn = world_.spawns.find(update->spawn_id);
            if (spawn != world_.spawns.end() && !update->name.empty() && !iequals(update->name, spawn->second.name))
                return true;
            const bool local = spawn != world_.spawns.end() ? spawn->first == world_.player_id
                : !update->name.empty() && iequals(update->name, character_);
            if (spawn == world_.spawns.end() && local) spawn = world_.spawns.find(world_.player_id);
            if (spawn != world_.spawns.end() && spawn->second.gender != update->gender) {
                spawn->second.gender = update->gender;
                world_.set_heights(spawn->second, 0.0f, 1.0f);
                spawn->second.actor_made = false;
            }
            if (local && profile_ && iequals(profile_->name, character_)) profile_->gender = update->gender;
            const std::string_view roster_name = world ? std::string_view(update->name)
                : local ? std::string_view(character_) : std::string_view{};
            if (!roster_name.empty()) {
                auto entry = std::ranges::find_if(characters_, [&](const auto& pc) { return iequals(pc.name, roster_name); });
                if (entry != characters_.end() && entry->gender != update->gender) {
                    entry->gender = update->gender;
                    characters_serial_ = core::next_process_serial();
                }
            }
        }
        return true;
    default:
        if (from_wire(p.opcode) != Op::CustomTitles) return false;
        if (auto ranks = decode_skill_rank_text(p); ranks && profile_ && iequals(profile_->name, character_)) {
            std::stable_sort(ranks->begin(), ranks->end(), [](const SkillRankText& a, const SkillRankText& b) {
                return std::pair{a.skill, a.threshold} < std::pair{b.skill, b.threshold};
            });
            skill_rank_text_ = std::move(*ranks);
        }
        return true;
    }
}

std::string GameConnection::skill_rank_text(std::uint32_t skill, std::uint32_t value) const {
    auto rank = std::upper_bound(skill_rank_text_.begin(), skill_rank_text_.end(), std::pair{skill, value},
        [](auto key, const SkillRankText& entry) { return key < std::pair{entry.skill, entry.threshold}; });
    if (rank == skill_rank_text_.begin()) return {};
    --rank;
    return rank->skill == skill && rank->threshold > 0 ? rank->text : std::string();
}

void GameConnection::load_race_change_reminder() {
    IniFile ini;
    ini.load(own_files().options_ini());
    race_change_.reminder_disabled = ini.get_int("Preferences", kRaceReminderKey, 0) > 0;
}

void GameConnection::request_race_change_options() {
    if (in_zone_before_exit() && !race_change_.requested && !zone_change_pending_)
        race_change_.requested = send_zone(AppPacket(kOpRaceChangeQuery));
}

bool GameConnection::can_change_race() {
    if (!in_zone_before_exit() || zone_change_pending_ || !profile_ || !iequals(profile_->name, character_))
        return false;
    if (profile_->shroud_type != 0) {
        system(6410);
        return false;
    }
    if (own_effect_with(58) >= 0) {
        system(6411);
        return false;
    }
    return true;
}

void GameConnection::set_race_reminder_disabled(bool disabled) {
    if (race_change_.reminder_disabled == disabled) return;
    race_change_.reminder_disabled = disabled;
    if (!save_chat_setting(own_files().options_ini(), "Preferences", kRaceReminderKey, disabled ? "1" : "0"))
        log::warn("Race change: could not save the reminder preference");
}

void GameConnection::open_race_change(bool force_reminder) {
    if (force_reminder) set_race_reminder_disabled(false);
    if (!can_change_race()) return;
    race_change_.open = true;
    request_race_change_options();
}

void GameConnection::close_race_change() {
    race_change_.open = false;
    discard_questions([](const Confirmation& c) {
        return c.id == kConfirmRaceChange || c.id == kConfirmRaceReminderOff;
    });
}

bool GameConnection::race_change_option_available(std::size_t choice) const {
    if (!profile_ || !iequals(profile_->name, character_) || choice >= race_change_.choices.size()) return false;
    const auto& option = race_change_.choices[choice];
    return option.race != 0 && option.race <= std::numeric_limits<std::uint16_t>::max() &&
           option.class_ == profile_->class_ && char_create_allowed(option, profile_->expansions);
}

bool GameConnection::select_race_change_option(std::size_t choice) {
    if (!race_change_.open || race_change_.pending || !race_change_option_available(choice)) return false;
    race_change_.selected = choice;
    return true;
}

void GameConnection::request_race_change_confirmation() {
    if (!race_change_.open || race_change_.pending || !race_change_.selected ||
        !race_change_option_available(*race_change_.selected) || !can_change_race()) return;
    discard_questions([](const Confirmation& c) { return c.id == kConfirmRaceChange; });
    const auto choice = *race_change_.selected;
    Confirmation c;
    c.id = kConfirmRaceChange;
    c.data = static_cast<std::uint32_t>(choice);
    c.value = character_;
    c.text = files_->strings.format(6407, std::vector<std::string>{race_desc(race_change_.choices[choice].race)});
    c.timeout_ms = 20000;
    ask(std::move(c));
}

void GameConnection::ask_disable_race_reminder() {
    if (!race_change_.open || race_change_.pending || race_change_.reminder_disabled) return;
    discard_questions([](const Confirmation& c) { return c.id == kConfirmRaceReminderOff; });
    Confirmation c;
    c.id = kConfirmRaceReminderOff;
    c.value = character_;
    c.text = files_->strings.format(6838, {});
    c.timeout_ms = 20000;
    ask(std::move(c));
}

void GameConnection::answer_identity_question(const Confirmation& c, bool yes) {
    if (!in_zone_before_exit() || zone_change_pending_ || !iequals(character_, c.value)) return;
    if (c.id == kConfirmCharacterNameApproval || c.id == kConfirmNameChangeApproval) {
        send_zone(encode_identity_approval_reply(c.offer, yes));
        return;
    }
    if (!yes || !race_change_.open || race_change_.pending) return;
    if (c.id == kConfirmRaceReminderOff) {
        set_race_reminder_disabled(true);
        close_race_change();
        return;
    }
    if (!can_change_race() || race_change_.selected != c.data || !race_change_option_available(c.data)) return;
    const auto& choice = race_change_.choices[c.data];
    race_change_.pending = send_zone(encode_race_change(choice.race, choice.deity, choice.zone));
}

bool GameConnection::handle_race_change_packet(const AppPacket& p) {
    switch (p.opcode) {
    case kOpRaceChangeOpen:
        if (in_zone_before_exit()) open_race_change(true);
        return true;
    case kOpRaceChangeReminder:
        if (!race_change_.reminder_disabled) open_race_change(false);
        return true;
    case kOpRaceChangeOptions:
        if (auto options = decode_race_change_options(p); options && profile_ && iequals(profile_->name, character_) &&
            !race_change_.pending) {
            discard_questions([](const Confirmation& c) { return c.id == kConfirmRaceChange; });
            race_change_.choices = std::move(*options);
            race_change_.received = true;
            race_change_.selected.reset();
            for (std::size_t i = 0; i < race_change_.choices.size(); ++i) {
                if (!race_change_option_available(i)) continue;
                race_change_.selected = i;
                break;
            }
        }
        return true;
    case kOpRaceChangeConfirm:
        if (auto result = decode_race_change_result(p); result && race_change_.pending && profile_ &&
            iequals(profile_->name, character_) && !zone_change_pending_) {
            if (result->refused) {
                race_change_.pending = false;
                system(6409, {}, 0xd);
                return true;
            }
            if (!result->race || result->race > std::numeric_limits<std::uint16_t>::max()) return true;
            race_change_.pending = false;
            close_race_change();
            // Handle_RaceChangeResult @0x4ba750: race, deity and heritage go to the profile and the spawn, and
            // bind point 0's zone becomes 202 (SetBindZoneID(0, 202); its coordinates are left). The starting
            // city (+8) goes to a character field the client does not model yet (docs/unknowns.md).
            profile_->race = result->race;
            profile_->deity = result->deity;
            profile_->drakkin_heritage = result->heritage;
            if (!profile_->binds.empty()) profile_->binds[0].zone_id = 202;
            if (auto me = world_.spawns.find(world_.player_id); me != world_.spawns.end()) {
                me->second.race = static_cast<std::uint16_t>(result->race);
                me->second.deity = result->deity;
                me->second.appearance.drakkin_heritage = result->heritage;
                me->second.heights.height = -1.0f;
                world_.set_heights(me->second, 0.0f, 1.0f);
                me->second.actor_made = false;
            }
            auto entry = std::ranges::find_if(characters_, [&](const auto& pc) { return iequals(pc.name, character_); });
            if (entry != characters_.end()) {
                entry->race = result->race;
                entry->deity = result->deity;
                characters_serial_ = core::next_process_serial();
            }
            invalidate_character();
            system(6408, {}, 0xa);
        }
        return true;
    default:
        return false;
    }
}

void GameConnection::set_name_reminder_disabled(int kind, bool disabled) {
    // 0x6fb160 (and the dialog handler's inline copy): a change is written as "%u".
    auto& w = name_change_[static_cast<std::size_t>(kind)];
    if (w.reminder_disabled == disabled) return;
    w.reminder_disabled = disabled;
    if (char_ini_put_) char_ini_put_("Preferences", kNames[kind].ini_key, disabled ? "1" : "0");
}

void GameConnection::open_name_change(int kind, bool remind) {
    // CNameChangeWnd_Open @0x6fae40: the Disable Reminder button shown by `remind`, the first button "Remind Me
    // Later" or "Close" and the prompt to match (the window model shows them); centred and shown.
    auto& w = name_change_[static_cast<std::size_t>(kind)];
    w.remind = remind;
    w.open = true;
}

bool GameConnection::handle_name_change(const AppPacket& p) {
    int kind = -1;
    switch (from_wire(p.opcode)) {
    case Op::InvokeNameChangeImmediate: // Handle_OP_InvokeNameChangeImmediate @0x4b6bb0: the reminder back on
        set_name_reminder_disabled(kNameCharacter, false);
        open_name_change(kNameCharacter, true);
        return true;
    case Op::InvokeNameChangeLazy: // Handle_OP_InvokeNameChangeLazy @0x4b6bd0: unless the reminder is off
        if (!name_change_[kNameCharacter].reminder_disabled) open_name_change(kNameCharacter, true);
        return true;
    case Op::InvokeChangePetNameImmediate: // 0x4b8fe0
        set_name_reminder_disabled(kNamePet, false);
        open_name_change(kNamePet, true);
        return true;
    case Op::InvokeChangePetName: // Handle_OP_InvokeChangePetName @0x4b9000
        if (!name_change_[kNamePet].reminder_disabled) open_name_change(kNamePet, true);
        return true;
    case Op::GMNameChange: kind = kNameCharacter; break; // Handle_OP_GMNameChange @0x4b7e50
    case Op::ChangePetName: kind = kNamePet; break;      // Handle_OP_ChangePetName @0x4b9060
    default:
        if (p.opcode == kOpInvokeMercNameImmediate) {
            set_name_reminder_disabled(kNameMerc, false);
            open_name_change(kNameMerc, true);
            return true;
        }
        if (p.opcode == kOpInvokeMercNameLazy) {
            if (!name_change_[kNameMerc].reminder_disabled) open_name_change(kNameMerc, true);
            return true;
        }
        if (p.opcode != kOpChangeMercName) return false;
        kind = kNameMerc;
    }
    // The rename answer (RenameResult): the result at +0x80 (0 refused 5167, 1 done
    // 5976, -1 5977 and -2 5978 for character names only, -3 5979, -4 5980, -5 5193) printed in colour 0xf; the
    // request is no longer pending; the string shown again as dialog 0xb (OK, 10 s); a successful rename closes the
    // window.
    if (p.data.size() < 0x84) return true;
    ByteReader r(p.data);
    r.skip(0x80);
    auto result = static_cast<std::int32_t>(r.le<std::uint32_t>());
    struct Answer {
        std::int32_t result;
        std::uint32_t eqstr;
        bool character_only;
    };
    static constexpr Answer kAnswers[] = {
        {1, 5976, false}, {0, 5167, false}, {-1, 5977, true}, {-2, 5978, true},
        {-3, 5979, false}, {-4, 5980, false}, {-5, 5193, false},
    };
    std::uint32_t id = 0;
    for (const Answer& ans : kAnswers) {
        if (ans.result != result) continue;
        if (!ans.character_only || kind == kNameCharacter) id = ans.eqstr;
        break;
    }
    if (id) system(id, {}, 0xf);
    auto& w = name_change_[static_cast<std::size_t>(kind)];
    w.pending = false;
    if (id) {
        Confirmation c;
        c.id = kConfirmNameResult;
        c.text = files_->strings.format(id, std::vector<std::string>{});
        c.timeout_ms = 10000;
        c.ok_only = true;
        ask(std::move(c));
    }
    if (w.open && result == 1) w.open = false;
    return true;
}

void GameConnection::name_change_command(int kind, const std::string& args) {
    // ChangeName (name_commands.cpp): no argument opens the window (Open(0)); a name of 4..15 characters (else 5983,
    // or 5972 in colour 0xf) is cut to its first word (19 characters) and asked about (10 s); the yes is
    // answer_name_change.
    if (args.empty()) {
        open_name_change(kind, false);
        return;
    }
    if (args.size() < 4) {
        system(5983);
        return;
    }
    if (args.size() > 0xf) {
        system(5972, {}, 0xf);
        return;
    }
    std::string_view rest = args;
    std::string name = game::next_cmd_arg(rest).substr(0, 0x13);
    Confirmation c;
    c.id = kNames[kind].dialog;
    c.text = files_->strings.format(kNames[kind].confirm, std::vector<std::string>{name});
    c.value = name;
    c.timeout_ms = 10000;
    ask(std::move(c));
}

void GameConnection::ask_disable_name_reminder(int kind) {
    // CNameChangeWnd::WndNotification's Disable Reminder: ConfirmationDialog(window, 100, string, Yes / No, 20 s).
    Confirmation c;
    c.id = kConfirmNameReminderOff;
    c.text = files_->strings.format(kNames[kind].disable, std::vector<std::string>{});
    c.timeout_ms = 20000;
    c.data = static_cast<std::uint32_t>(kind);
    ask(std::move(c));
}

void GameConnection::answer_name_change(const Confirmation& c, bool yes) {
    if (!yes) return;
    if (c.id == kConfirmNameReminderOff) {
        // 0x6fb6a0 (the window's dialog handler, dialog 100): the reminder off, saved, and the window closed.
        int kind = static_cast<int>(c.data);
        if (kind < 0 || kind >= kNameKinds) return;
        set_name_reminder_disabled(kind, true);
        name_change_[static_cast<std::size_t>(kind)].open = false;
        return;
    }
    // ConfirmationDialog_HandleResponse 0x7c / 0x8c / 0x8d: the window's request pending (0x6fb130(1)), then
    // {new name[64], the character's name[64], i32 0} as OP_GMNameChange, OP_ChangePetName or 0x36db; the
    // character's rename also prints 5973.
    if (!in_zone_before_exit()) return;
    int kind = c.id == kConfirmNameChange ? kNameCharacter : c.id == kConfirmPetNameChange ? kNamePet : kNameMerc;
    name_change_[static_cast<std::size_t>(kind)].pending = true;
    ByteWriter w;
    // Both names keep their NUL inside the field: EQEmu's ChangeFirstName / ChangePetName read new_name as a C
    // string.
    w.fixed_string(std::string_view(c.value).substr(0, 0x3f), 0x40);
    w.fixed_string(std::string_view(character_).substr(0, 0x3f), 0x40);
    w.le(std::uint32_t{0});
    if (kind == kNameMerc) send_zone(AppPacket(kOpChangeMercName, w.take()));
    else send_zone(make_packet(kind == kNameCharacter ? Op::GMNameChange : Op::ChangePetName, std::move(w)));
    if (kind == kNameCharacter) system(5973, {}, 0xf);
}

} // namespace hailstone::net
