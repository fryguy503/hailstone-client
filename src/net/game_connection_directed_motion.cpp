#include "net/game_connection.h"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>

#include "net/directed_motion_packets.h"
#include "net/packet_io.h"

namespace hailstone::net {

namespace {
constexpr std::size_t kMaxSpawnPhysicsEffects = 128;
}

bool GameConnection::handle_directed_motion(const AppPacket& p) {
    if (p.opcode == kOpApplyPhysicsEffect || p.opcode == kOpRemovePhysicsEffect) {
        const auto update = decode_spawn_physics_update(p);
        if (!update) return true;
        const auto entry = world_.spawns.find(update->spawn_id);
        if (entry == world_.spawns.end()) return true;
        auto& spawn = entry->second;
        auto& effects = spawn.physics_effects;
        auto matches = [&](const auto& effect) { return effect.same_effect(update->effect); };
        if (p.opcode == kOpRemovePhysicsEffect) {
            std::erase_if(effects, matches);
            if (effects.empty()) spawn.physics_effect_offset = glm::vec3(0.0f);
        } else if (auto old = std::ranges::find_if(effects, matches); old != effects.end()) {
            old->magnitude = update->effect.magnitude;
        } else if (effects.size() < kMaxSpawnPhysicsEffects) {
            effects.push_back(update->effect);
        }
        return true;
    }
    const bool start = p.opcode == kOpSpawnFlingStart;
    if (!start && p.opcode != kOpSpawnArc && !is_op(p, Op::Fling)) return false;
    if (!in_zone_before_exit() || zone_change_pending_) return true;

    std::optional<SpawnArc> arc;
    std::uint32_t id = 0;
    if (start) {
        id = decode_spawn_fling_start(p).value_or(0);
    } else {
        arc = decode_spawn_arc(p);
        if (!arc) return true;
        id = p.opcode == kOpSpawnArc ? arc->spawn_id : world_.player_id;
    }
    const auto entry = world_.spawns.find(id);
    if (entry == world_.spawns.end() || entry->second.is_corpse) return true;
    auto& spawn = entry->second;
    const bool local = id == world_.player_id;
    if (local && (player_down() || server_frozen())) return true;
    const glm::vec3 origin = local && motion_known_ ? position_ : spawn.position;
    std::optional<game::FlingMotion> flight;
    if (arc) flight = game::fling_launch(*arc, origin);
    else {
        if ((local && local_fling_motion_) || (!local && spawn.fling)) return true;
        flight.emplace();
        flight->velocity = spawn.velocity;
    }
    if (!flight) return true;
    if (local) {
        local_fling_motion_ = flight;
    } else if (id != world_.controlled_id && id != world_.driven_id) {
        spawn.fling = flight;
        spawn.velocity = flight->velocity;
        spawn.on_vehicle = 0;
        spawn.speed_run = 0;
        spawn.update_time = static_cast<double>(now_ms()) * 0.001;
    }
    return true;
}

glm::vec3 GameConnection::physics_effect_offset(std::uint32_t id) const {
    const auto target = world_.spawns.find(id);
    if (target == world_.spawns.end() || target->second.is_corpse) return glm::vec3(0.0f);
    glm::vec3 offset(0.0f);
    for (const auto& effect : target->second.physics_effects) {
        const auto caster = world_.spawns.find(effect.caster);
        const auto* spell = spell_table_->get(effect.spell);
        if (caster == world_.spawns.end() || effect.caster == id || !spell) continue;
        const auto slot = std::ranges::find(spell->effect, 424);
        if (slot == spell->effect.end()) continue;
        const auto delta = target->second.position - caster->second.position;
        const float distance = glm::length(delta);
        const float radius = static_cast<float>(spell->base2[static_cast<std::size_t>(slot - spell->effect.begin())]);
        if (!(distance > 0.01f) || (radius > 0.0f && distance > radius)) continue;
        const float force = std::clamp(static_cast<float>(effect.magnitude) * 0.01f, -5.0f, 5.0f);
        offset += delta * (force / distance);
    }
    return glm::clamp(offset, glm::vec3(-5.0f), glm::vec3(5.0f));
}

} // namespace hailstone::net
