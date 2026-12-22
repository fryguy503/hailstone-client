#include "app/character_keys.h"

#include "app/actions_ui.h"
#include "game/keymap.h"
#include "game/option_commands.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

using C = game::KeyCommand;
constexpr int id(C c) { return static_cast<int>(c); }

bool in(int command, C first, C last) { return command >= id(first) && command <= id(last); }

// The potion belt's slot of a POTION_SLOT_n command (slot 5 is not beside the others in the table), -1 none.
int potion_slot(int command) {
    if (in(command, C::POTION_SLOT_1, C::POTION_SLOT_4)) return command - id(C::POTION_SLOT_1);
    return command == id(C::POTION_SLOT_5) ? 4 : -1;
}

} // namespace

bool is_character_key(int command) {
    if (in(command, C::TARGET_XTARGET_1, C::TARGET_XTARGET_20) || in(command, C::CMD_OPENING_ATTACK1, C::CMD_OPENING_ATTACK8) ||
        in(command, C::CAST1, C::CAST12) || in(command, C::PARTY1, C::PARTY5) || potion_slot(command) >= 0)
        return true;
    for (const C c : {C::ADD_XTARGET, C::REMOVE_XTARGET, C::CYCLE_XTARGET, C::REMOVE_XTARGET_BY_SLOT, C::TARGETME,
                      C::CLEAR_TARGET, C::CMD_LOCK_AGGRO, C::CONSIDER, C::HAIL, C::SIT_STAND, C::RUN_WALK, C::CAMP,
                      C::AUTOPRIM, C::CMD_STOP_CAST, C::CMD_STOP_ACTION, C::WHO, C::INVITE_FOLLOW, C::DISBAND})
        if (command == id(c)) return true;
    return false;
}

bool character_key_command(net::GameConnection& conn, ActionsUi& actions, int command) {
    if (!is_character_key(command)) return false;
    // __ExecuteCmd with the interface locked (/safelock): the commands that need control of the player do nothing.
    if (conn.interface_locked() && game::key_command_needs_control(command)) return true;
    if (in(command, C::TARGET_XTARGET_1, C::TARGET_XTARGET_20)) {
        conn.target_xtarget(command - id(C::TARGET_XTARGET_1)); // ExtendedTargetList_TargetSlot
        return true;
    }
    if (in(command, C::CMD_OPENING_ATTACK1, C::CMD_OPENING_ATTACK8)) {
        // __ExecuteCmd case 103: the combat ability window's button n (0x659c80).
        actions.use_combat_ability_button(conn, command - id(C::CMD_OPENING_ATTACK1));
        return true;
    }
    if (in(command, C::CAST1, C::CAST12)) {
        conn.cast_gem(command - id(C::CAST1));
        return true;
    }
    if (in(command, C::PARTY1, C::PARTY5)) {
        conn.target_group_member(command - id(C::PARTY1) + 1);
        return true;
    }
    if (const int slot = potion_slot(command); slot >= 0) {
        conn.potion_belt_use(slot);
        return true;
    }
    const auto& world = conn.world();
    switch (static_cast<C>(command)) {
    // __ExecuteCmd cases 0x89..0x8c: the extended target keys.
    case C::ADD_XTARGET: conn.add_xtarget(); break;
    case C::REMOVE_XTARGET: conn.remove_last_xtarget(); break;
    case C::CYCLE_XTARGET: conn.target_next_xtarget(); break;
    case C::REMOVE_XTARGET_BY_SLOT: conn.remove_target_xtargets(); break;
    case C::TARGETME: conn.target_group_member(0); break; // LocalPlayer_TargetSelfOrPet(0)
    case C::CLEAR_TARGET:
        // Escape while placing ends the placement (this client's: the original's cancel paths are not traced).
        if (conn.placement().active()) conn.placement_cancel();
        else conn.set_target(0);
        break;
    case C::CMD_LOCK_AGGRO: conn.aggro_lock_toggle(); break;
    case C::CONSIDER: conn.consider(); break;
    case C::HAIL:
        if (auto it = world.spawns.find(world.target_id); it != world.spawns.end() && it->first != world.player_id)
            conn.say("Hail, " + game::display_name(it->second.name));
        else
            conn.say("Hail");
        break;
    case C::SIT_STAND: conn.sit_toggle(); break;
    case C::RUN_WALK: conn.set_running(!conn.running()); break;
    case C::CAMP: conn.camp(); break;
    case C::AUTOPRIM: conn.toggle_auto_attack(); break;
    case C::CMD_STOP_CAST: conn.stop_cast(); break;
    // __ExecuteCmd case 161: Cmd_stopcast, Cmd_stopsong and Social_Stop(-1, 0) (the queued social).
    case C::CMD_STOP_ACTION:
        conn.stop_cast();
        conn.stop_song();
        actions.stop_social();
        break;
    // __ExecuteCmd cases 44..46: Who_BuildAndSendRequest (as the Actions window's Who button), the invite or follow
    // of Cmd_invite (GameConnection::group_invite: follows while invited), CEverQuest::Disband.
    case C::WHO: conn.send_command("/who"); break;
    case C::INVITE_FOLLOW: conn.group_invite(); break;
    case C::DISBAND: conn.group_disband(); break;
    default: break;
    }
    return true;
}

} // namespace hailstone::app
