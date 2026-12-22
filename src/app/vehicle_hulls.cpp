#include "app/vehicle_hulls.h"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

#include "assets/character.h"
#include "core/log.h"
#include "game/race_models.h"
#include "game/spawn_heights.h"
#include "net/game_connection.h"

namespace hailstone::app {

void VehicleHull::set_triangles(std::vector<glm::vec3> t, std::chrono::steady_clock::time_point now) {
    triangles = std::move(t);
    taken = now;
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (const auto& p : triangles) {
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    center = (lo + hi) * 0.5f;
    radius = 0.0f;
    for (const auto& p : triangles) radius = std::max(radius, glm::length(p - center));
    probes = game::hull_probes(triangles);
}

void VehicleHulls::clear() {
    hulls.clear();
    placed.clear();
    spare.clear();
}

void VehicleHulls::update(const net::GameConnection& conn, const glm::vec3& feet, const Take& take) {
    spare.swap(placed);
    placed.clear();
    auto reuse = [&](std::uint32_t id) -> std::optional<ZoneMoveWorld::Vehicle> {
        for (auto& v : spare)
            if (v.id == id) {
                v.id = 0;
                return std::move(v);
            }
        return std::nullopt;
    };
    constexpr float kVehicleReach = 400.0f;
    const auto& spawns = conn.world().spawns;
    std::erase_if(hulls, [&](const auto& kv) { return !spawns.contains(kv.first); });
    for (const auto& [id, s] : spawns) {
        if (id == conn.world().player_id || !game::is_vehicle_race(s.race, s.gender)) continue;
        const game::BoatPose pose = game::drawn_pose(s);
        if (glm::distance(pose.position, feet) > kVehicleReach) continue;
        VehicleHull& m = hulls[id];
        const void* was = m.model;
        if (take) take(id, s, m);
        if (m.model != was && !m.triangles.empty())
            log::info("vehicle: {} ({}) has {} triangles, {:.1f} across", game::display_name(s.name), id,
                      m.triangles.size() / 3, m.radius * 2.0f);
        if (m.triangles.empty()) continue;
        auto last = reuse(id);
        ZoneMoveWorld::Vehicle v = last ? std::move(*last) : ZoneMoveWorld::Vehicle{};
        v.id = id;
        if (!last || m.placed_taken != m.taken || m.placed_pose.position != pose.position ||
            m.placed_pose.heading != pose.heading) {
            v.center = game::boat_to_world(pose, m.center);
            v.radius = m.radius;
            v.triangles.clear();
            v.triangles.reserve(m.triangles.size() / 3);
            for (std::size_t i = 0; i + 2 < m.triangles.size(); i += 3)
                v.triangles.push_back(game::CollisionTriangle::make(game::boat_to_world(pose, m.triangles[i]),
                                                                    game::boat_to_world(pose, m.triangles[i + 1]),
                                                                    game::boat_to_world(pose, m.triangles[i + 2]), 0));
            m.placed_taken = m.taken;
            m.placed_pose = pose;
        }
        placed.push_back(std::move(v));
    }
}

std::optional<std::vector<glm::vec3>> rest_pose_hull(const assets::CharacterLibrary& library,
                                                     const game::HeightTables* tables, const game::Spawn& s) {
    // The model as the renderer chooses it for the race (ActorRenderer::lookup_model's build): the client's code,
    // else the live racedata.txt's for the race. No human stand-in: a boat drawn as a human is no deck.
    const auto* rm = game::find_race_model(s.race, s.gender);
    std::string code(rm ? rm->code : std::string_view{});
    if (tables && (code.empty() || !library.has_model(code))) {
        for (int g : {static_cast<int>(s.gender), 2, 0, 1}) {
            std::string_view live = tables->racedata_code(s.race, static_cast<std::uint8_t>(g));
            if (!live.empty() && library.has_model(live)) {
                code = live;
                break;
            }
        }
    }
    if (code.empty()) return std::nullopt;
    const auto model = library.model(code);
    if (!model) return std::nullopt;
    const assets::AnimationClip* rest = model->clip("");
    if (!rest) return std::nullopt;
    const assets::CharacterMesh mesh = model->default_mesh();
    // The bones at rest, skinned as ActorRenderer::spawn_pose skins a drawn pose.
    std::vector<glm::mat4> bones;
    model->sample(*rest, 0.0f, false, bones);
    model->skin(bones);
    if (!mesh.append_skin_bones(bones)) return std::nullopt;
    // The renderer's instance matrix less the turn and the place (the hull is in the vehicle's frame): the spawn's
    // model scale, then the model origin's height above the spawn's z (ActorRenderer::model_z_offset).
    const float scale = s.heights.model_scale;
    const float z_offset =
        model->eqg ? -game::eqg_root_drop(tables, model->root_offset_code.empty() ? model->code : model->root_offset_code,
                                          scale)
                   : 0.0f;
    std::vector<glm::vec3> skinned(mesh.vertices.size());
    for (std::size_t v = 0; v < mesh.vertices.size(); ++v) {
        const auto& sv = mesh.vertices[v];
        glm::mat4 bone(0.0f);
        for (int k = 0; k < 4; ++k) {
            if (k > 0 && !(sv.weights[k] > 0.0f)) continue;
            std::size_t b = sv.bones[static_cast<std::size_t>(k)];
            if (b < bones.size()) bone += bones[b] * sv.weights[k];
        }
        skinned[v] = glm::vec3(0.0f, 0.0f, z_offset) + scale * glm::vec3(bone * glm::vec4(sv.position, 1.0f));
    }
    std::vector<glm::vec3> out;
    out.reserve(mesh.indices.size());
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        std::uint32_t ia = mesh.indices[i], ib = mesh.indices[i + 1], ic = mesh.indices[i + 2];
        if (ia >= skinned.size() || ib >= skinned.size() || ic >= skinned.size()) continue;
        // EQG models are drawn with the opposite front face (as the renderer's pose takes them).
        if (model->eqg) std::swap(ib, ic);
        out.push_back(skinned[ia]);
        out.push_back(skinned[ib]);
        out.push_back(skinned[ic]);
    }
    if (out.empty()) return std::nullopt;
    return out;
}

} // namespace hailstone::app
