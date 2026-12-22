// Boats: OP_ControlBoat.
#include "core/byte_io.h"
#include "core/log.h"
#include "net/game_connection.h"
#include "net/opcodes.h"
#include "game/boats.h"
#include "game/coords.h"
#include "game/race_models.h"
#include "net/directed_motion_packets.h"
#include "net/zone_packets.h"

namespace hailstone::net {

namespace {
constexpr std::size_t kControlBoatSize = 8; // {u32 boat id, u8 take control, 3 bytes}
constexpr std::uint32_t kStrHaveTheHelm = 1407; // 0x57f
} // namespace

void GameConnection::handle_control_boat(const AppPacket& p) {
    // @004cba83: take_control 1 makes the spawn the controlled player (a small boat) and says 1407.
    if (p.data.size() < 5) return;
    ByteReader r(p.data);
    std::uint32_t id = r.le<std::uint32_t>();
    std::uint8_t take = r.le<std::uint8_t>();
    if (take != 1 || !world_.spawns.count(id)) return;
    controlled_boat_ = world_.driven_id = id;
    helm_ = {};
    chat(ChatEvent::Kind::System, files_->strings.format(kStrHaveTheHelm, {}));
    log::debug("controlling boat {}", id);
}

void GameConnection::set_standing_on(std::uint32_t vehicle_id) {
    standing_on_ = vehicle_id;
    // ProcessControls: CP has vf58 but is not the local player's +0x150.
    if (controlled_boat_ && controlled_boat_ != standing_on_) release_boat();
    if (!in_zone_before_exit() || zone_change_pending_ || announced_boat_ == vehicle_id) return;
    if (announced_boat_) {
        if (!send_zone(AppPacket(to_wire(Op::LeaveBoat)))) return;
        announced_boat_ = 0;
    }
    const auto boat = world_.spawns.find(vehicle_id);
    if (boat == world_.spawns.end() || !boat->second.is_npc || boat->second.is_corpse ||
        !game::is_small_boat_race(boat->second.race, boat->second.gender)) return;
    if (auto packet = encode_board_boat(boat->second.name); packet && send_zone(*packet))
        announced_boat_ = vehicle_id;
}

void GameConnection::reset_vehicle_session() {
    announced_boat_ = 0;
    vehicle_transfer_pending_ = false;
}

bool GameConnection::handle_vehicle_transfer(const AppPacket& p) {
    if (p.opcode != kOpVehicleTransfer && p.opcode != kOpVehicleTransferError) return false;
    if (!in_zone_before_exit()) return true;
    if (p.opcode == kOpVehicleTransferError) {
        if (vehicle_transfer_pending_ && zone_change_pending_) {
            vehicle_transfer_pending_ = false;
            zone_change_pending_ = false;
            zone_change_request_ = {};
            zone_change_retry_at_ = {};
            ui_message("The vehicle could not transfer you to the next zone.");
        }
        return true;
    }
    const auto transfer = decode_vehicle_transfer_request(p);
    if (!transfer || zone_change_pending_ || !zone_session_ ||
        (transfer->keep_position && transfer->name != vehicle_transfer_name_)) return true;
    if (transfer->zone == zone_id() && transfer->instance == zone_instance()) return true;
    ZoneChange request;
    request.char_name = character_;
    request.zone_id = transfer->zone;
    request.instance_id = transfer->instance;
    const glm::vec3 dest = game::world_to_server(transfer->keep_position ? position_ : transfer->destination);
    request.x = dest.x;
    request.y = dest.y;
    request.z = dest.z;
    request.zone_reason = 2;
    vehicle_transfer_name_ = transfer->name;
    start_zone_change(request);
    vehicle_transfer_pending_ = true;
    return true;
}

bool GameConnection::right_click_boat(std::uint32_t id) {
    auto it = world_.spawns.find(id);
    if (it == world_.spawns.end()) return false;
    const game::Spawn& s = it->second;
    if (!s.is_npc || s.is_corpse || !game::is_small_boat_race(s.race, s.gender)) return false;
    if (state_ != ConnectionState::InZone) return true;
    if (controlled_boat_ == id) {
        release_boat();
    } else if (standing_on_ == id) {
        ByteWriter w;
        w.le<std::uint32_t>(id);
        w.le<std::uint8_t>(1);
        w.zeros(kControlBoatSize - 5);
        send_zone(AppPacket(to_wire(Op::ControlBoat), w.take()));
        log::debug("boat: asking for the helm of {}", id);
    }
    return true;
}

void GameConnection::release_boat() {
    // Letting go (right click @00537325, or ProcessControls): OP_ControlBoat {id, 0}, control back to the player.
    if (!controlled_boat_ || state_ != ConnectionState::InZone) return;
    ByteWriter w;
    w.le<std::uint32_t>(controlled_boat_);
    w.zeros(kControlBoatSize - 4);
    send_zone(AppPacket(to_wire(Op::ControlBoat), w.take()));
    log::debug("boat: letting go of {}", controlled_boat_);
    if (helm_moving_) {
        // Stopped where it is: the last update says so (EQEmu keeps the boat where the helm left it).
        helm_ = {};
        steer_boat(false, false, false, false, 0.0f, {});
    }
    controlled_boat_ = world_.driven_id = 0;
}

void GameConnection::steer_boat(bool forward, bool back, bool left, bool right, float dt,
                                const game::HelmClearFn& clear) {
    auto it = controlled_boat_ ? world_.spawns.find(controlled_boat_) : world_.spawns.end();
    if (it == world_.spawns.end() || state_ != ConnectionState::InZone) return;
    game::Spawn& s = it->second;
    const game::BoatPose from = game::drawn_pose(s);
    const game::BoatPose to = game::helm_resolve(helm_, from, game::steer_boat(helm_, from, forward, back, left, right, dt),
                                                 clear);
    const glm::vec3 per_tick = (to.position - from.position) * (dt > 0.0f ? 0.05f / dt : 0.0f);
    s.position = s.display_position = to.position;
    s.heading = s.display_heading = to.heading;
    s.display_error = glm::vec3(0.0f);
    s.display_heading_error = 0.0f;
    s.display_valid = true;
    s.velocity = per_tick;
    s.speed_heading = helm_.turn * 0.05f;
    const bool moving = helm_.speed != 0.0f || helm_.turn != 0.0f;
    const auto now = std::chrono::steady_clock::now();
    // While it moves, ten updates a second (others extrapolate between them from the deltas); one more when it stops.
    if (!(moving ? now - last_helm_send_ >= std::chrono::milliseconds(100) : helm_moving_)) return;
    ClientPositionUpdate u;
    u.sequence = position_tracker_.sequence();
    u.spawn_id = static_cast<std::uint16_t>(s.id);
    const glm::vec3 p = game::world_to_server(s.position), v = game::world_to_server(per_tick);
    u.motion.x = p.x;
    u.motion.y = p.y;
    u.motion.z = p.z;
    u.motion.heading = s.heading;
    u.motion.delta_x = v.x;
    u.motion.delta_y = v.y;
    u.motion.delta_z = v.z;
    u.motion.delta_heading = s.speed_heading;
    send_zone(encode(u), false);
    last_helm_send_ = now;
    helm_moving_ = moving;
}

} // namespace hailstone::net
