#include "render/actor_model.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>
#include <string_view>

#include "assets/actor_model_hooks.h"
#include "assets/character.h"
#include "core/log.h"
#include "game/race_models.h"
#include "game/sine_table.h"
#include "game/spawn_heights.h"
#include "game/view_distance.h"
#include "game/world_state.h"
#include "render/actor_layers.h"

namespace hailstone::render {

std::optional<ActorModelQueue::Choice> ActorModelQueue::lookup_spawn(
    const std::shared_ptr<const assets::CharacterLibrary>& library,
    const std::shared_ptr<const game::HeightTables>& tables, const game::Spawn& spawn, bool defer,
    core::JobPriority urgency) {
    // An extension's model for the race, gender and texture (assets/actor_model_hooks.h: an M2 creature, or a new
    // race's look) comes before the game's. Asked once a look; a look it has none for keeps the game's model.
    const std::uint32_t look = (std::uint32_t{spawn.race} << 16) | (std::uint32_t{spawn.gender} << 8) |
                               spawn.appearance.texture;
    auto [extra, fresh] = by_look_.try_emplace(look);
    if (fresh && assets::has_extra_actor_model(spawn.race)) {
        extra->second.model = assets::find_extra_actor_model(spawn.race, spawn.gender, spawn.appearance.texture,
                                                             game::height_model_code(spawn.race, spawn.gender));
        extra->second.actor = extra->second.model != nullptr;
        log::debug("race {} gender {} texture {}: {}", spawn.race, spawn.gender, spawn.appearance.texture,
                   extra->second.model ? "an extension's model " + extra->second.model->code
                                       : std::string("the extension has no model; the game's"));
    }
    if (extra->second.model) return extra->second;
    return lookup(library, tables, spawn.race, spawn.gender, defer, urgency);
}

core::JobPriority ActorModelQueue::priority(const game::WorldState& world, std::uint32_t id, bool hidden,
                                            float distance, float clip) {
    if (id && (id == world.player_id || id == world.target_id)) return core::JobPriority::Highest;
    if (!hidden && game::spawn_draw(true, true, distance, clip) == game::SpawnDraw::Model)
        return core::JobPriority::High;
    return core::JobPriority::Normal;
}

std::optional<ActorModelQueue::Choice> ActorModelQueue::lookup(
    const std::shared_ptr<const assets::CharacterLibrary>& library,
    const std::shared_ptr<const game::HeightTables>& tables, std::uint16_t race, std::uint8_t gender, bool defer,
    core::JobPriority urgency) {
    const std::uint32_t key = (std::uint32_t{race} << 8) | gender;
    if (auto it = choices_.find(key); it != choices_.end()) return it->second;
    if (defer && jobs_ && jobs_->prioritize_pending(key, urgency)) return std::nullopt;
    auto build = [library, tables, race, gender] {
        const auto start = std::chrono::steady_clock::now();
        const std::string_view human = gender == 1 ? "HUF" : "HUM";
        const auto* rm = game::find_race_model(race, gender);
        std::string code(rm ? rm->code : std::string_view{});
        // A live asset folder renamed many models (Kael's frost giants are FSG there, GAM in RoF2): when the
        // client's code has no model, the live racedata.txt's codes for the race are tried, the spawn's gender first
        // (race 233's male GSM has no model in live; its GSN, for both genders, has).
        if (tables && (code.empty() || !library->has_model(code))) {
            for (int g : {static_cast<int>(gender), 2, 0, 1}) {
                std::string_view live = tables->racedata_code(race, static_cast<std::uint8_t>(g));
                if (!live.empty() && library->has_model(live)) {
                    code = live;
                    break;
                }
            }
        }
        Choice c;
        if (!code.empty()) {
            c.model = library->model(code);
            c.actor = c.model || library->has_model(code);
        }
        if (!c.actor) {
            c.human_fallback = true;
            c.model = library->model(human);
            c.actor = c.model != nullptr;
        }
        log::debug("race {} gender {}: model {} {}", race, gender, code,
                   c.human_fallback ? (c.model ? "not loaded, drawn as " + std::string(human) : std::string("not loaded"))
                                    : (c.model ? "loaded" : "has nothing to draw"));
        using Ms = std::chrono::duration<double, std::milli>;
        return Result{std::move(c), Ms(std::chrono::steady_clock::now() - start).count()};
    };
    if (defer) {
        if (!jobs_) jobs_ = std::make_unique<core::LatestJobs<std::uint32_t, Result>>("actor models");
        jobs_->submit(key, std::move(build), urgency);
        return std::nullopt;
    }
    // An immediate request may overtake a queued one. The library serializes builds and caches the result.
    if (jobs_) jobs_->cancel(key);
    auto result = build();
    ++stats_.synchronous;
    stats_.synchronous_ms += result.ms;
    choices_.emplace(key, result.choice);
    return result.choice;
}

void ActorModelQueue::poll() {
    if (!jobs_) return;
    for (auto& [key, result] : jobs_->take()) {
        ++stats_.resolved;
        stats_.worker_ms += result.ms;
        choices_.emplace(key, std::move(result.choice));
    }
}

ActorModelQueue::Stats ActorModelQueue::stats() const {
    Stats out = stats_;
    if (jobs_) out.pending = jobs_->pending_count();
    return out;
}

void ActorModelQueue::stop() {
    jobs_.reset(); // discard queued work and join before the library changes
    choices_.clear();
    by_look_.clear();
    stats_ = {};
}

bool actor_spawn_pose(const assets::CharacterModel& m, const assets::CharacterMesh& mesh,
                      const PoseInput& pose, const glm::mat4& instance, SpawnPose& out) {
    std::vector<assets::BonePose> local, previous;
    std::vector<glm::mat4> world;
    pose_actor(m, pose, local, previous, world);
    for (std::size_t b = 0; b < world.size() && b < m.parents.size(); ++b) {
        if (m.parents[b] < 0) continue;
        glm::vec3 child(instance * world[b][3]);
        glm::vec3 parent(instance * world[static_cast<std::size_t>(m.parents[b])][3]);
        out.bones.emplace_back(parent, child);
    }
    m.skin(world);
    if (!mesh.append_skin_bones(world)) return false;
    for (auto& w : world) w = instance * w;
    std::vector<glm::vec3> skinned(mesh.vertices.size());
    for (std::size_t v = 0; v < mesh.vertices.size(); ++v) {
        const auto& sv = mesh.vertices[v];
        glm::mat4 bone(0.0f);
        for (int k = 0; k < 4; ++k) {
            if (k > 0 && !(sv.weights[k] > 0.0f)) continue;
            std::size_t b = sv.bones[static_cast<std::size_t>(k)];
            if (b < world.size()) bone += world[b] * sv.weights[k];
        }
        skinned[v] = glm::vec3(bone * glm::vec4(sv.position, 1.0f));
    }
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    out.triangles.reserve(mesh.indices.size());
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        std::uint32_t ia = mesh.indices[i], ib = mesh.indices[i + 1], ic = mesh.indices[i + 2];
        if (ia >= skinned.size() || ib >= skinned.size() || ic >= skinned.size()) continue;
        // EQG models are drawn with the opposite front face (create_pipelines / draw).
        if (m.eqg) std::swap(ib, ic);
        for (auto k : {ia, ib, ic}) {
            out.triangles.push_back(skinned[k]);
            lo = glm::min(lo, skinned[k]);
            hi = glm::max(hi, skinned[k]);
        }
    }
    if (out.triangles.empty()) return false;
    out.center = (lo + hi) * 0.5f;
    for (const auto& p : out.triangles) out.radius = std::max(out.radius, glm::length(p - out.center));
    return true;
}

void actor_local_triangles(const SpawnPose& pose, const glm::vec3& origin, float heading, std::vector<glm::vec3>& out) {
    out.clear();
    const float sh = game::cmath_sin_interp(heading), ch = game::cmath_cos_interp(heading);
    out.reserve(pose.triangles.size());
    for (const auto& p : pose.triangles) {
        const glm::vec3 d = p - origin;
        out.emplace_back(ch * d.x + sh * d.y, -sh * d.x + ch * d.y, d.z);
    }
}

} // namespace hailstone::render
