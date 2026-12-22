// Movement packets the client sends on its own (net/movement_packets.h).

#include <cmath>

#include "game/mechanics/character.h"
#include "net/game_connection.h"
#include "net/movement_packets.h"

namespace hailstone::net {

bool GameConnection::keep_motion_event(box::MotionEventKind kind, std::int32_t a, std::int32_t b, const glm::vec3* at) {
    if (!capturing_motion_) return false;
    if (motion_events_.size() < box::kMaxMotionEvents) {
        box::MotionEvent e{kind, a, b};
        if (at) {
            e.x = at->x;
            e.y = at->y;
            e.z = at->z;
        }
        motion_events_.push_back(e);
    }
    return true;
}

void GameConnection::report_jump(std::int32_t endurance_cost) {
    if (keep_motion_event(box::MotionEventKind::Jump, endurance_cost)) return;
    if (!in_zone_before_exit()) return;
    send_zone(encode_jump());
    std::int64_t left = static_cast<std::int64_t>(pstatus_.endurance) - endurance_cost;
    pstatus_.endurance = static_cast<std::uint32_t>(left < 0 ? 0 : left);
}

void GameConnection::report_env_damage(std::uint32_t damage, std::uint8_t type) {
    if (damage != 0 && keep_motion_event(box::MotionEventKind::EnvDamage, static_cast<std::int32_t>(damage), type))
        return;
    if (!in_zone_before_exit() || world_.player_id == 0 || damage == 0) return;
    send_zone(encode(EnvDamage{world_.player_id, damage, type}));
    pstatus_.hp -= damage;
    update_player_consciousness(true);
    // ApplyDamage's hit report (its callers pass report 1):
    // unless the HP fell to the floor (-10 - SPA 0x148: the knock-out path), OP_Damage (0x6f15) with the hit {the
    // player, no attacker, the type, spell -1, the damage}, which EQEmu passes on to the clients close by (back to
    // the sender too, but for a fall), and CEverQuest::ReportSuccessfulHit(hit, 1) on it here: the line, the
    // sounds and the animation.
    std::int32_t below = 0;
    with_character([&](game::mechanics::Character& ch) { below = ch.total_effect(0x148, true, 0, true, true); });
    if (own_hp().cur <= -10 - static_cast<std::int64_t>(below)) return; // Cur_HP: the items' HP included
    CombatDamage hit;
    hit.target = static_cast<std::uint16_t>(world_.player_id);
    hit.type = type;
    hit.spell_id = 0xffffffffu;
    hit.damage = static_cast<std::int32_t>(damage);
    send_zone(encode(hit));
    report_successful_hit(hit, true);
}

void GameConnection::report_safe_fall() {
    if (keep_motion_event(box::MotionEventKind::SafeFall)) return;
    if (in_zone_before_exit()) send_zone(encode_safe_fall_success());
}

void GameConnection::report_fling_landing() {
    if (keep_motion_event(box::MotionEventKind::FlingLanding)) return;
    if (in_zone_before_exit() && world_.player_id != 0 && !pstatus_.dead && !zone_change_pending_)
        send_zone(AppPacket(kOpFlingLanding));
}

std::optional<game::TeleportBArgs> GameConnection::report_underworld_crossing() {
    if (!in_zone_before_exit() || !new_zone_ || world_.player_id == 0 || pstatus_.dead || zone_change_pending_ ||
        new_zone_->underworld_teleport_index == 0 || !std::isfinite(new_zone_->underworld) ||
        !std::isfinite(position_.x) || !std::isfinite(position_.y) || !std::isfinite(position_.z))
        return std::nullopt;
    if (position_.z >= new_zone_->underworld) {
        underworld_state_ = UnderworldState::Above;
        return std::nullopt;
    }
    if (underworld_state_ == UnderworldState::Above && send_zone(encode_underworld(world_.player_id, position_)))
        underworld_state_ = UnderworldState::Reported;
    if (underworld_state_ != UnderworldState::Reported || waiting_for_port_ || pstatus_.stand_state == kStandFreeze)
        return std::nullopt;
    underworld_state_ = UnderworldState::RecoveryChecked;
    for (const auto& point : zone_points_) {
        if (point.number != new_zone_->underworld_teleport_index) continue;
        if (point.zone_id == 0 || !std::isfinite(point.x) || !std::isfinite(point.y) ||
            !std::isfinite(point.z) || !std::isfinite(point.heading)) return std::nullopt;
        const auto zone = static_cast<std::int32_t>(static_cast<std::uint32_t>(point.zone_id) |
                                                   (static_cast<std::uint32_t>(point.instance_id) << 16));
        return game::TeleportBArgs{zone, point.y, point.x, point.z, point.heading, 22};
    }
    return std::nullopt;
}

void GameConnection::set_running(bool running) {
    if (running == running_) return;
    running_ = running;
    if (in_zone_before_exit()) send_zone(encode_set_run_mode(running));
}

} // namespace hailstone::net
