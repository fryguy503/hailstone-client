#include "net/game_connection.h"

#include "core/ascii_case.h"
#include "net/packet_io.h"
#include "net/staff_action_packets.h"

namespace hailstone::net {
void GameConnection::reset_staff_actions() {
    staff_lookup_pending_.reset();
    staff_corpse_pending_.reset();
    staff_goto_pending_.reset();
    staff_zone_pending_.reset();
    staff_approval_.reset();
}

void GameConnection::reset_staff_tools() {
    reset_staff_actions();
    petitions_ = {};
    reset_soulmarks();
}

void GameConnection::apply_staff_travel(const game::TeleportBArgs& travel) {
    if (teleport_handler_) {
        teleport_handler_(travel);
    } else if (static_cast<std::uint32_t>(travel.zone) != current_zone_dword()) {
        move_to_zone({travel.zone, 0, travel.reason, travel.x, travel.y, travel.z,
                      static_cast<std::int32_t>(travel.heading), travel.arg8});
    }
}

bool GameConnection::handle_staff_action(const AppPacket& packet) {
    switch (from_wire(packet.opcode)) {
    case Op::GMKick: {
        const auto kick = decode_staff_kick(packet);
        if (kick && in_zone() && hailstone::iequals(character_, kick->target))
            fail(files_->strings.has(1392) ? files_->strings.format(1392, {}) : "You have been disconnected by staff.");
        return true;
    }
    case Op::GMBecomeNPC: {
        const auto mode = decode_staff_become_npc(packet);
        if (mode && in_zone_before_exit() && mode->spawn != 0 &&
            mode->spawn == world_.player_id && mode->max_level > 0 && mode->max_level <= 255) {
            const auto player = world_.spawns.find(mode->spawn);
            if (player == world_.spawns.end() || player->second.is_corpse) return true;
            player->second.npc_combat_level_cap = static_cast<std::uint8_t>(mode->max_level);
            if (files_->strings.has(1382)) system(1382);
            else chat(ChatEvent::Kind::System, "Staff placed you in NPC combat mode.");
        }
        return true;
    }
    case Op::GMZoneRequest: {
        const auto reply = decode_staff_zone_reply(packet);
        if (!reply || !in_zone_before_exit() || zone_change_pending_ || !player_is_gm() ||
            !staff_zone_pending_ || session_now_ms() >= staff_zone_pending_->expires_ms ||
            reply->zone != staff_zone_pending_->zone || !hailstone::iequals(reply->character, character_))
            return true;
        staff_zone_pending_.reset();
        if (reply->result == 1 && !player_down()) {
            const auto zone = reply->zone == zone_id() ? current_zone_dword() : reply->zone;
            apply_staff_travel({static_cast<std::int32_t>(zone), reply->y, reply->x, reply->z,
                                game::wrap_heading(reply->heading), 2});
        } else {
            chat(ChatEvent::Kind::System, "The server declined your staff travel request.");
        }
        return true;
    }
    case Op::GMGoto:
    case Op::GMSummon: {
        if (!in_zone_before_exit() || zone_change_pending_ || player_down() || !world_.player()) return true;
        const auto move = decode_staff_travel(packet);
        if (!move) return true;
        const bool going = is_op(packet, Op::GMGoto);
        if (going) {
            if (!player_is_gm() || !staff_goto_pending_ || session_now_ms() >= staff_goto_pending_->expires_ms ||
                !hailstone::iequals(move->names.staff, character_) ||
                !hailstone::iequals(move->names.target, staff_goto_pending_->target))
                return true;
            staff_goto_pending_.reset();
        } else {
            if (!hailstone::iequals(move->names.target, character_)) return true;
            if (files_->strings.has(1393)) system(1393);
            else chat(ChatEvent::Kind::System, "You have been summoned.");
        }
        const auto zone = move->zone == 0xffffffffu ? current_zone_dword() : move->zone;
        apply_staff_travel({static_cast<std::int32_t>(zone), move->y, move->x, move->z, going ? 0.0f : heading_,
                            going ? 5 : 3});
        return true;
    }
    default:
        return false;
    }
}

} // namespace hailstone::net
