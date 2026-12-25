// GameConnection: doors (switches) and ground objects. The client rules are
// the original's (game/doors.h); the packets are net/door_packets.h.

#include <algorithm>
#include <cmath>
#include <iterator>

#include <glm/gtc/matrix_transform.hpp>

#include "core/log.h"
#include "game/coords.h"
#include "game/cursor_drop.h"
#include "game/distance.h"
#include "game/merchant.h"
#include "net/game_connection.h"
#include "net/opcodes.h"
#include "net/packet_io.h"

namespace hailstone::net {

namespace {

// eqstr_us.txt 1462 (UseSwitch's token_string_to_client 0x5b6).
constexpr std::uint32_t kCantReach = 1462;
constexpr std::size_t kMaxSceneObjects = 4096;
constexpr float kSplinePacketCorrection = 25.0f;

struct SplineSegment {
    const SplinePoint& from;
    const SplinePoint& to;
    float fraction;
};

glm::vec3 spline_vector(const std::array<float, 3>& v) {
    return {v[0], v[1], v[2]};
}

glm::mat3 spline_rotation(const glm::vec3& angles) {
    auto rotation = glm::rotate(glm::mat4(1.0f), angles.x, glm::vec3(0, 0, 1));
    rotation = glm::rotate(rotation, -angles.y, glm::vec3(0, 1, 0));
    return glm::mat3(glm::rotate(rotation, angles.z, glm::vec3(1, 0, 0)));
}

SplineSegment spline_segment(const SplinePath& path, float distance) {
    const auto next = std::ranges::upper_bound(path.points, distance, {}, &SplinePoint::distance);
    if (next == path.points.begin()) return {*next, *next, 0.0f};
    const auto& from = *std::prev(next);
    if (next != path.points.end()) return {from, *next, (distance - from.distance) / (next->distance - from.distance)};
    if (path.loop && path.closing_distance > 0.0f)
        return {from, path.points.front(), (distance - from.distance) / path.closing_distance};
    return {from, from, 0.0f};
}

float spline_distance(const SplinePath& path, float distance) {
    const float end = path.points.back().distance;
    const float length = end + path.closing_distance;
    if (path.loop && length > 0.0f && distance >= length) return std::fmod(distance, length);
    return std::clamp(distance, 0.0f, path.loop ? length : end);
}

float spline_speed(const SplinePath& path, float distance) {
    const auto segment = spline_segment(path, distance);
    return std::max(0.0f, std::lerp(segment.from.speed, segment.to.speed, segment.fraction));
}

bool object_in_reach(const std::vector<game::GroundObject>& objects, std::uint32_t id, const glm::vec3* at) {
    if (!at) return false;
    auto it = std::find_if(objects.begin(), objects.end(), [&](const game::GroundObject& o) { return o.drop_id == id; });
    // CContainerMgr::Process @0x65d740 checks the world container with 0x4dc160: the 3D distance from the ground
    // item to the player at most 20.0 (0x9c4ec0); a missing item closes it too.
    return it != objects.end() && game::player_distance(at, &it->position) <= game::kGroundItemReach;
}

game::DoorSpawn door_spawn(const DoorRecord& r) {
    game::DoorSpawn s;
    s.name = r.name;
    s.y = r.y;
    s.x = r.x;
    s.z = r.z;
    s.heading = r.heading;
    s.incline = r.incline;
    s.size = r.size;
    s.id = r.door_id;
    s.type = r.open_type;
    s.state = r.state_at_spawn;
    s.default_state = r.invert_state;
    s.param = r.door_param;
    s.usable = r.usable != 0;
    s.remain_open = r.remain_open != 0;
    s.visible = r.visible != 0;
    s.heading_changed = r.heading_changed != 0;
    s.top_speed1 = r.top_speed1;
    s.top_speed2 = r.top_speed2;
    s.stamp_time = r.stamp_time != 0;
    s.adventure_id = r.adventure_door_id;
    s.dyn_door_id = static_cast<std::uint32_t>(r.dyn_door_id);
    s.has_script = r.has_script;
    return s;
}

const game::Spawn* controlled_eye(const game::WorldState& world) {
    if (!world.eye_id || world.controlled_id != world.eye_id) return nullptr;
    const auto eye = world.spawns.find(world.eye_id);
    return eye != world.spawns.end() && !eye->second.is_corpse ? &eye->second : nullptr;
}

} // namespace

const game::GroundObject* GameConnection::ground_object(std::uint32_t drop_id) const {
    for (const game::GroundObject& o : ground_objects_)
        if (o.drop_id == drop_id) return &o;
    return nullptr;
}

const game::Door* GameConnection::door(std::uint8_t id) const {
    for (const auto& d : doors_)
        if (d.id == id) return &d;
    return nullptr;
}

void GameConnection::upsert_door(const DoorRecord& record, bool update_definition) {
    auto it = std::ranges::find(doors_, record.door_id, &game::Door::id);
    auto spawn = door_spawn(record);
    if (update_definition && it != doors_.end()) {
        spawn.top_speed1 = it->top_speed1;
        spawn.top_speed2 = it->top_speed2;
    }
    auto door = game::make_door(spawn, static_cast<std::uint32_t>(session_now_ms()));
    resync_door(record.door_id); // inside a resync bracket (CR2): seen
    if (it == doors_.end()) {
        doors_.push_back(std::move(door));
        return;
    }
    if (update_definition && !spawn.stamp_time && !spawn.remain_open) door.timestamp = it->timestamp;
    if (it->particle && door_particles_ && door_particles_->stop) door_particles_->stop(*it);
    *it = std::move(door);
}

bool GameConnection::handle_scene_object(const AppPacket& p) {
    switch (p.opcode) {
    case kOpAddDoor:
        if (auto d = decode_door_definition(p)) upsert_door(*d);
        return true;
    case kOpDoorDefinition:
        if (zone_ready_) {
            if (auto d = decode_door_definition(p)) {
                if (d->visible != 0) upsert_door(*d, true);
                else if (auto it = std::ranges::find(doors_, d->door_id, &game::Door::id); it != doors_.end()) {
                    if (it->particle && door_particles_ && door_particles_->stop) door_particles_->stop(*it);
                    doors_.erase(it);
                    if (door_target_ == d->door_id) door_target_.reset();
                }
            }
        }
        return true;
    case kOpDoorSpell:
        if (auto update = decode_door_spell(p)) {
            if (auto it = std::ranges::find(doors_, update->door_id, &game::Door::id); it != doors_.end())
                it->param = update->spell;
        }
        return true;
    case kOpDoorText:
        if (auto text = decode_door_text(p); text && !text->empty()) system(1459, {*text}, 15);
        return true;
    case kOpLooseCoin:
        if (auto coin = decode_loose_coin(p)) {
            if (loose_coins_.size() < kMaxSceneObjects || loose_coins_.contains(coin->pile_id)) {
                game::GroundObject actor;
                actor.name = std::move(coin->actor);
                actor.position = game::server_to_world({coin->x, coin->y, coin->z});
                actor.heading = coin->heading;
                loose_coins_.insert_or_assign(coin->pile_id, std::move(actor));
            }
        }
        return true;
    case kOpLooseCoinRemoved:
        if (auto removed = decode_loose_coin_removed(p)) loose_coins_.erase(removed->pile_id);
        return true;
    case kOpNamedSceneObject:
        if (auto object = decode_named_scene_object(p); object && named_scene_objects_.size() < kMaxSceneObjects) {
            game::GroundObject actor;
            actor.name = std::move(object->actor);
            actor.position = game::server_to_world({object->x, object->y, object->z});
            actor.heading = object->heading;
            actor.tilt_y = object->pitch;
            actor.size = object->scale;
            auto existing = std::ranges::find_if(named_scene_objects_, [&](const game::NamedSceneObject& named) {
                if (named.name != object->name) return false;
                const auto change = game::ground_object_change(named.actor, actor);
                return !change.model && !change.placement;
            });
            if (existing == named_scene_objects_.end())
                named_scene_objects_.push_back({std::move(object->name), std::move(actor)});
        }
        return true;
    case kOpSplineControl:
        if (auto control = decode_spline_control(p)) apply_spline_control(*control);
        return true;
    case kOpSplinePaths:
        if (auto paths = decode_spline_paths(p)) replace_spline_paths(std::move(*paths));
        return true;
    default:
        return false;
    }
}

void GameConnection::replace_spline_paths(std::vector<SplinePath> paths) {
    for (const auto& [id, actor] : spline_actors_) {
        if (auto spawn = world_.spawns.find(id); spawn != world_.spawns.end()) spawn->second.spline_motion = false;
    }
    spline_actors_.clear();
    spline_paths_.clear();
    for (auto& path : paths) {
        for (const auto& attach : path.attachments) {
            if (!attach.spawn_id || spline_actors_.size() >= kMaxSceneObjects) continue;
            SplineActor actor;
            actor.path_id = path.id;
            actor.attach = attach;
            actor.paused = attach.paused;
            spline_actors_.insert_or_assign(attach.spawn_id, actor);
        }
        path.attachments.clear();
        spline_paths_.emplace(path.id, std::move(path));
    }
    if (!spline_paths_.contains(spline_display_.path_id)) spline_display_ = {};
    rebuild_spline_lines();
}

void GameConnection::remove_spline_attachment(std::uint32_t id) {
    if (!spline_actors_.erase(id)) return;
    if (auto spawn = world_.spawns.find(id); spawn != world_.spawns.end()) spawn->second.spline_motion = false;
}

void GameConnection::apply_spline_control(const SplineControl& control) {
    if (control.action == SplineAction::ShowSamples || control.action == SplineAction::ShowControlPoints) {
        const auto path = spline_paths_.find(control.spline_id);
        if (path == spline_paths_.end()) {
            spline_display_.path_id = 0;
        } else {
            spline_display_.path_id = control.spline_id;
            spline_display_.origin = spline_vector(control.target == 0 ? path->second.origin : control.origin);
            spline_display_.rotation = control.target == 0 ? glm::vec3(0.0f) : spline_vector(control.rotation);
            if (control.action == SplineAction::ShowSamples) {
                spline_display_.show_samples = control.option != 0;
                constexpr std::uint32_t kMaxSamples = 4096;
                spline_display_.samples = control.sample < path->second.points.size() ? 100u :
                                          std::min(control.sample, kMaxSamples);
            } else {
                spline_display_.show_controls = control.option != 0;
            }
        }
        rebuild_spline_lines();
        return;
    }
    if (control.action == SplineAction::Bind) {
        if (!spline_paths_.contains(control.spline_id) || !control.target ||
            (spline_actors_.size() >= kMaxSceneObjects && !spline_actors_.contains(control.target)))
            return;
        remove_spline_attachment(control.target);
        SplineActor actor;
        actor.path_id = control.spline_id;
        actor.attach.spawn_id = control.target;
        actor.attach.use_path_origin = control.use_path_origin;
        actor.attach.face_travel = control.option != 0;
        actor.attach.distance = control.distance;
        spline_actors_.emplace(control.target, actor);
        return;
    }
    auto it = spline_actors_.find(control.target);
    if (it == spline_actors_.end() || it->second.path_id != control.spline_id) return;
    auto& actor = it->second;
    switch (control.action) {
    case SplineAction::Unbind:
        remove_spline_attachment(control.target);
        break;
    case SplineAction::SetPaused:
        if ((actor.paused || control.paused) && control.distance > 0.0f) actor.attach.distance = control.distance;
        if (actor.paused != control.paused) actor.last_update_ms = session_now_ms();
        actor.paused = control.paused;
        break;
    case SplineAction::SetDistance:
        if (std::abs(actor.attach.distance - control.distance) > kSplinePacketCorrection)
            actor.attach.distance = control.distance;
        break;
    default:
        break;
    }
}

void GameConnection::rebuild_spline_lines() {
    spline_lines_.clear();
    const auto& display = spline_display_;
    const auto path_it = spline_paths_.find(display.path_id);
    if (path_it == spline_paths_.end() || path_it->second.points.size() < 3) return;
    const auto& path = path_it->second;
    const auto rotation = spline_rotation(display.rotation);
    const auto world = [&](const glm::vec3& point) { return display.origin + rotation * point; };
    if (display.show_controls) {
        for (std::size_t i = 1; i < path.points.size(); ++i) {
            spline_lines_.push_back({world(spline_vector(path.points[i - 1].position)),
                                     world(spline_vector(path.points[i].position)), 0xf0f00050});
        }
    }
    if (display.show_samples && display.samples > 1) {
        const float length = path.points.back().distance + (path.loop ? path.closing_distance : 0.0f);
        const auto sample = [&](std::uint32_t i) {
            const auto segment = spline_segment(path, length * static_cast<float>(i) / static_cast<float>(display.samples));
            return world(glm::mix(spline_vector(segment.from.position), spline_vector(segment.to.position), segment.fraction));
        };
        auto previous = sample(0);
        for (std::uint32_t i = 1; i < display.samples; ++i) {
            const auto next = sample(i);
            spline_lines_.push_back({previous, next, 0x5050f0f0});
            previous = next;
        }
    }
}

void GameConnection::update_spline_actors() {
    if (!in_zone_before_exit() || zone_change_pending_ || spline_actors_.empty()) return;
    const auto now = session_now_ms();
    std::erase_if(spline_actors_, [&](const auto& entry) {
        if (!entry.second.incarnation) return false;
        const auto spawn = world_.spawns.find(entry.first);
        return spawn == world_.spawns.end() || spawn->second.incarnation != entry.second.incarnation;
    });
    std::vector<std::uint32_t> completed;
    for (auto& [id, actor] : spline_actors_) {
        auto spawn = world_.spawns.find(id);
        if (spawn == world_.spawns.end()) continue;
        auto& body = spawn->second;
        if (id == world_.player_id || id == world_.controlled_id || id == world_.driven_id || body.is_corpse) {
            body.spline_motion = false;
            actor.last_update_ms = now;
            continue;
        }
        const auto& path = spline_paths_.at(actor.path_id);
        if (path.points.empty()) continue;
        if (!actor.incarnation) {
            actor.incarnation = body.incarnation;
            actor.last_update_ms = now;
            actor.origin = spline_vector(actor.attach.origin);
            actor.rotation = spline_vector(actor.attach.rotation);
            if (actor.origin == glm::vec3(0.0f)) {
                if (actor.attach.use_path_origin) {
                    actor.origin = spline_vector(path.origin);
                    actor.rotation = glm::vec3(0.0f);
                } else {
                    actor.origin = body.position;
                    actor.rotation = {game::heading_to_yaw(body.heading), 0.0f, 0.0f};
                }
            }
        }
        const auto elapsed = now > actor.last_update_ms ? now - actor.last_update_ms : 0;
        float time = static_cast<float>(std::min<std::int64_t>(elapsed, 250)) * 0.001f;
        actor.last_update_ms = now;
        auto& distance = actor.attach.distance;
        distance = spline_distance(path, distance);
        if (!actor.paused) {
            while (time > 0.0f) {
                const float step = std::min(time, 0.05f);
                const float speed = spline_speed(path, distance);
                const float middle = spline_distance(path, distance + speed * step * 0.5f);
                distance = spline_distance(path, distance + spline_speed(path, middle) * step);
                time -= step;
            }
        }
        const auto segment = spline_segment(path, distance);
        const auto from = spline_vector(segment.from.position);
        const auto to = spline_vector(segment.to.position);
        const auto transform = spline_rotation(actor.rotation);
        const auto point = actor.origin + transform * glm::mix(from, to, segment.fraction);
        auto heading = std::lerp(segment.from.heading, segment.to.heading, segment.fraction);
        const auto travel = transform * (to - from);
        if (actor.attach.face_travel && (travel.x != 0.0f || travel.y != 0.0f))
            heading += game::yaw_to_heading(std::atan2(travel.y, travel.x));
        body.spline_motion = true;
        body.position = body.display_position = point;
        body.update_position = point;
        body.heading = body.display_heading = game::yaw_to_heading(game::heading_to_yaw(heading));
        body.velocity = glm::vec3(0.0f);
        body.speed_run = body.speed_heading = 0.0f;
        body.display_valid = true;
        body.update_time = static_cast<double>(now_ms()) * 0.001;
        if (!path.loop && path.points.size() > 1 && distance >= path.points.back().distance) completed.push_back(id);
    }
    for (auto id : completed) remove_spline_attachment(id);
}

void GameConnection::handle_door(Op op, const AppPacket& p) {
    switch (op) {
    case Op::SpawnDoor:
        // HandleWorldMessage case 0x7291: a new switch per record (added to
        // the ones already there; OP_RemoveAllDoors clears them).
        if (auto list = decode_spawn_doors(p)) {
            for (const auto& r : *list) {
                log::debug("door {} {}: ({:.1f}, {:.1f}, {:.1f}) heading {:.0f} size {} type {} state {} visible {}",
                           r.door_id, r.name, r.x, r.y, r.z, r.heading, r.size, r.open_type, r.state_at_spawn,
                           r.visible);
                upsert_door(r);
            }
            log::info("{} doors", doors_.size());
        } else {
            log::warn("could not decode OP_SpawnDoor ({} bytes)", p.data.size());
        }
        break;
    case Op::MoveDoor:
        // GetSwitchById then ChangeState(action).
        if (auto m = decode_move_door(p)) {
            ++door_moves_seen_;
            for (auto& d : doors_)
                if (d.id == m->door_id) {
                    game::change_state(d, m->action, static_cast<std::uint32_t>(session_now_ms()));
                    log::debug("door {} ({}) -> state {}", d.id, d.name, m->action);
                    break;
                }
        }
        break;
    case Op::RemoveAllDoors:
        doors_.clear();
        door_target_.reset();
        break;
    case Op::GroundSpawn:
        if (auto o = decode_ground_object(p)) {
            game::GroundObject g;
            g.drop_id = o->drop_id;
            g.name = o->name;
            g.position = game::server_to_world({o->x, o->y, o->z});
            g.heading = o->heading;
            g.tilt_x = o->tilt_x;
            g.tilt_y = o->tilt_y;
            g.size = o->size;
            g.type = o->object_type;
            std::erase_if(ground_objects_, [&](const game::GroundObject& x) { return x.drop_id == g.drop_id; });
            resync_object(g.drop_id); // inside a resync bracket (CR2): seen
            log::debug("ground object {} {} type {} at ({:.1f} {:.1f} {:.1f})", g.drop_id, g.name, g.type, g.position.x,
                       g.position.y, g.position.z);
            ground_objects_.push_back(std::move(g));
        } else {
            log::warn("could not decode OP_GroundSpawn ({} bytes)", p.data.size());
        }
        break;
    case Op::ClickObject:
        // The object was picked up or decayed: the ground item goes away.
        if (auto c = decode_click_object(p))
            std::erase_if(ground_objects_, [&](const game::GroundObject& x) { return x.drop_id == c->drop_id; });
        break;
    case Op::ClickObjectAction:
        if (auto a = decode_click_object_action(p)) {
            if (a->drop_id == 0xffffffffu) { // someone else is using it (the server says so in chat)
                world_container_requested_.reset(); // the request is answered; nothing was opened to release
                break;
            }
            if (!world_container_requested_ || *world_container_requested_ != a->drop_id) break;
            const auto* me = world_.player();
            const auto* at = me ? (motion_known_ ? &position_ : &me->position) : nullptr;
            // Hailstone: the original opens it and Process closes it within 500 ms when it is out of reach or
            // gone; here it is released at once, with the same packet.
            if (!object_in_reach(ground_objects_, a->drop_id, at)) {
                close_world_container();
                break;
            }
            world_container_requested_.reset();
            world_container_ = game::WorldContainer{a->drop_id, a->type, a->icon, a->name};
            log::debug("tradeskill container {} '{}' type {} opened", a->drop_id, a->name, a->type);
            open_tradeskill_world();
            world_container_->window = !(tradeskill_.open && tradeskill_.world);
            context_tip(0x1b); // CContainerMgr::OpenWorldContainer's last step: the world container's context tip
        }
        break;
    case Op::ClearObject:
        // Handle_OP_ClearObject @0x4b6e20 ({u8 clear, 3, u32 slot}) on the container manager: clear 0 removes the
        // world container's item in that slot (0x65ca80, a slot below the container's count), anything else
        // removes every slot (0x65ca40: RefPtrArray_RemoveAt for each of ItemBase_GetSlots). EQEmu sends
        // clear 1 after a combine emptied the container and when it closes one; the window stays open.
        if (auto c = decode_clear_object(p)) {
            if (c->clear == 0) inventory_.take(ItemSlot{kInvWorld, static_cast<std::int16_t>(c->slot), -1, -1, 0, 0});
            else
                for (std::int16_t i = 0; i < 10; ++i) inventory_.take(ItemSlot{kInvWorld, i, -1, -1, 0, 0});
        }
        break;
    default:
        break;
    }
}

void GameConnection::update_doors() {
    // CContainerMgr::Process @0x65d740: the open world container, once more than 500 ms have passed since the last
    // check (CContainerMgr::Timer). A request still waiting for its answer is not checked; its answer is.
    if (world_container_) {
        const std::int64_t now = now_ms();
        if (now > npc_checks_.world + 500) {
            npc_checks_.world = now;
            const auto* me = world_.player();
            const auto* at = me ? (motion_known_ ? &position_ : &me->position) : nullptr;
            if (!object_in_reach(ground_objects_, world_container_->drop_id, at)) close_world_container();
        }
    }
    const auto now = static_cast<std::uint32_t>(session_now_ms());
    auto use = game::process_doors(doors_, switch_clock_, now, zone_id(), door_riders_, door_particles_);
    // RepopSwitch "uses" types 0x28 and 0x2d again: UseSwitch(0, 0, 0xff, 0),
    // which online is an OP_ClickDoor without a player.
    for (std::uint8_t id : use) {
        const game::Door* d = door(id);
        if (!d || !game::door_can_be_used(*d)) continue;
        ClickDoor c;
        c.door_id = id;
        c.pick_skill = 0xfe;
        c.item_id = 0;
        c.player_id = 0;
        send_zone(encode(c));
    }
}

bool GameConnection::click_door(std::uint8_t door_id, float actor_radius, std::int32_t key, std::int32_t skill,
                                std::optional<glm::vec3> hit) {
    return use_switch(door_id, world_.player_id, actor_radius, key, skill, hit);
}

bool GameConnection::door_in_reach(std::uint8_t door_id, float actor_radius, std::optional<glm::vec3> hit) const {
    const game::Door* d = door(door_id);
    return d && switch_in_reach(*d, controlled_eye(world_), actor_radius, hit);
}

bool GameConnection::switch_in_reach(const game::Door& d, const game::Spawn* eye, float actor_radius,
                                    std::optional<glm::vec3> hit) const {
    if (eye) return game::door_within_reach(d, eye->position, eye->heights.height, actor_radius, hit);
    const game::Spawn* me = world_.player();
    float height = me && me->size > 0.0f ? me->size : 6.0f;
    return game::door_within_reach(d, position_, height, actor_radius, hit);
}

bool GameConnection::use_switch(std::uint8_t door_id, std::uint32_t user, float actor_radius, std::int32_t key,
                                std::int32_t skill, std::optional<glm::vec3> hit) {
    if (!in_zone_before_exit()) return false;
    const game::Door* d = door(door_id);
    if (!d) return false;
    const auto actor = world_.spawns.find(user);
    std::optional<std::int32_t> player_skill;
    if (user != 0 && actor != world_.spawns.end() && !actor->second.is_npc && !actor->second.is_corpse)
        player_skill = skill;
    if (!game::door_can_be_used(*d, player_skill)) return false;
    // RoF2 UseSwitch substitutes the controlled actor for the local PC before testing reach and building the packet.
    const game::Spawn* eye = user != 0 && user == world_.player_id ? controlled_eye(world_) : nullptr;
    if (user != 0 && !switch_in_reach(*d, eye, actor_radius, hit)) {
        chat(ChatEvent::Kind::System, files_->strings.format(kCantReach, {}));
        return false;
    }
    // EQSwitch::UseSwitch(user, key, skill): the key and skill CEverQuest::ClickedSwitch chose.
    ClickDoor c;
    c.door_id = door_id;
    c.item_id = static_cast<std::uint32_t>(key);
    c.pick_skill = skill;
    c.player_id = eye ? eye->id : user;
    send_zone(encode(c));
    log::debug("clicked door {} ({}, type {}, state {}, key {}, skill {}, user {})", d->id, d->name, d->type, d->state,
               key, skill, c.player_id);
    return true;
}

void GameConnection::set_door_state_now(std::uint8_t door_id, std::uint8_t state) {
    for (auto& d : doors_)
        if (d.id == door_id) d.state = state;
}

bool GameConnection::click_object(std::uint32_t drop_id) {
    if (!in_zone_before_exit()) return false;
    auto it = std::find_if(ground_objects_.begin(), ground_objects_.end(),
                           [&](const game::GroundObject& o) { return o.drop_id == drop_id; });
    if (it == ground_objects_.end()) return false;
    const auto* me = world_.player();
    if (!me) return false;
    const auto& at = motion_known_ ? position_ : me->position;
    if (game::player_distance(&at, &it->position) >= game::kGroundItemReach) {
        chat(ChatEvent::Kind::System, files_->strings.format(kCantReach, {}));
        return false;
    }
    ClickObject c;
    c.drop_id = drop_id;
    c.player_id = world_.player_id;
    const auto name = it->name;
    if (it->type != 1) {
        close_world_container();
        world_container_requested_ = drop_id;
    }
    send_zone(encode(c));
    log::debug("clicked object {} ({})", drop_id, name);
    return true;
}

void GameConnection::close_world_container() {
    if (!world_container_ && !world_container_requested_) return;
    send_zone(encode_close_object());
    world_container_requested_.reset();
    world_container_.reset();
    if (quantity_ && quantity_->slot.type == kInvWorld) quantity_.reset();
    discard_questions([](const Confirmation& c) { return c.id == kConfirmMoldCombine && c.slot.type == kInvWorld; });
    if (tradeskill_.world) close_tradeskill();
}

void GameConnection::show_world_container_window() {
    if (!world_container_) return;
    world_container_->window = true;
    if (tradeskill_.world) close_tradeskill();
}

void GameConnection::combine_world_container() {
    if (!world_container_) return;
    // A world container combines as type World, slot -1 (EQEmu
    // RoF2ToServerSlot: SLOT_TRADESKILL_EXPERIMENT_COMBINE).
    send_combine(ItemSlot{kInvWorld, -1, -1, -1, 0, 0}, world_container_->type);
}

namespace {
bool no_ground(const Item& item) { // ItemBase_IsNoGround (the bag's contents too)
    if (item.no_ground) return true;
    for (const auto& c : item.contents)
        if (c.item.no_ground) return true;
    return false;
}
} // namespace

GameConnection::CursorDrop GameConnection::request_cursor_drop() {
    if (!in_zone_before_exit()) return CursorDrop::Refused;
    const Item* item = inventory_.cursor();
    if (!item) return CursorDrop::Empty;
    if (refuse_kept(item, "drop")) return CursorDrop::Refused;
    // LMouseUp's CanDrop(1, 1, 0, 1) @0x538b73 first: a no trade item (or one holding one, or a real estate item)
    // says why (colour 15) and stays on the cursor. The FV rules: the rule set 6 (0xddfd34 is not known here).
    if (auto r = game::can_drop(*item, pvp_rules_ == 6, true, true); r != game::CanDropResult::Droppable) {
        system(game::can_drop_message(r), {item->name}, 15);
        return CursorDrop::Refused;
    }
    switch (game::ground_drop_decision(no_ground(*item), no_safe_drop())) {
    case game::DropDecision::Refused:
        chat(ChatEvent::Kind::System, files_->strings.format(game::kStrNoGround, {}));
        return CursorDrop::Refused;
    case game::DropDecision::Disabled:
        chat(ChatEvent::Kind::System, files_->strings.format(game::kStrDropDisabled, {}));
        return CursorDrop::Refused;
    case game::DropDecision::DropNow:
        return drop_cursor_on_ground(true) ? CursorDrop::Sent : CursorDrop::Refused;
    case game::DropDecision::Confirm:
        return CursorDrop::Confirm;
    }
    return CursorDrop::Refused;
}

std::string GameConnection::drop_confirm_text() const {
    const Item* item = inventory_.cursor();
    return item ? files_->strings.format(game::kStrDropConfirm, std::vector<std::string>{item->name}) : std::string();
}

bool GameConnection::drop_cursor_on_ground(bool announce) {
    if (!in_zone_before_exit()) return false;
    const Item* item = inventory_.cursor();
    if (refuse_kept(item, "drop")) return false;
    game::DropInput in;
    in.announce = announce;
    in.cursor_item = item != nullptr;
    bool sent = false;
    for (const auto& s : game::drop_held_item_steps(in)) {
        switch (s.kind) {
        case game::DropStep::Kind::Chat:
            chat(ChatEvent::Kind::System, files_->strings.format(s.value, std::vector<std::string>{item ? item->name : std::string()}));
            break;
        case game::DropStep::Kind::RemoveCursorItem: inventory_.take(ItemSlot::possessions(kSlotCursor)); break;
        case game::DropStep::Kind::Send:
            send_zone(make_empty(Op::GroundSpawn));
            sent = true;
            break;
        default: break;
        }
    }
    return sent;
}

} // namespace hailstone::net
