#pragma once

// Shared character lookup and pose queries for drawing, picking, movement and vehicle collision.

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "core/latest_jobs.h"

namespace hailstone::assets {
class CharacterLibrary;
struct CharacterMesh;
struct CharacterModel;
}

namespace hailstone::game {
struct HeightTables;
struct Spawn;
struct WorldState;
}

namespace hailstone::render {

struct PoseInput;

// A race/gender is resolved once per renderer. No spawn or renderer references cross to the worker.
class ActorModelQueue {
public:
    struct Choice {
        std::shared_ptr<const assets::CharacterModel> model;
        bool actor = false;
        bool human_fallback = false;
    };
    struct Stats {
        std::size_t resolved = 0, synchronous = 0, pending = 0;
        double worker_ms = 0.0, synchronous_ms = 0.0;
    };
    static core::JobPriority priority(const game::WorldState& world, std::uint32_t id, bool hidden,
                                      float distance, float clip);
    // nullopt means not ready. A completed lookup (even a missing model) always has a Choice.
    std::optional<Choice> lookup(const std::shared_ptr<const assets::CharacterLibrary>& library,
                                 const std::shared_ptr<const game::HeightTables>& tables,
                                 std::uint16_t race, std::uint8_t gender, bool defer,
                                 core::JobPriority urgency = core::JobPriority::Normal);
    std::optional<Choice> lookup_spawn(const std::shared_ptr<const assets::CharacterLibrary>& library,
                                       const std::shared_ptr<const game::HeightTables>& tables,
                                       const game::Spawn& spawn, bool defer,
                                       core::JobPriority urgency = core::JobPriority::Normal);
    void poll();
    Stats stats() const;
    void stop();
    void wait_idle() { if (jobs_) jobs_->wait_idle(); } // tests

private:
    struct Result {
        Choice choice;
        double ms = 0.0;
    };
    // choose_model's extension models by race, gender and texture (race << 16 | gender << 8 | texture); a choice with
    // no model: the game's.
    std::unordered_map<std::uint32_t, Choice> by_look_;
    Stats stats_;
    std::unordered_map<std::uint32_t, Choice> choices_;
    std::unique_ptr<core::LatestJobs<std::uint32_t, Result>> jobs_;
};

// The local player's motion as its controller knows it (the world's spawn
// has no speeds or water levels for it): drives its animation.
struct PlayerMotion {
    bool valid = false;
    glm::vec3 velocity{0.0f}; // units per tick
    float speed_run = 0.0f;
    std::uint8_t feet_wet = 0, body_wet = 0;
    float speed_heading = 0.0f; // +0x8c
    bool attacking = false;     // __Attack (auto attack on)
    bool first_person = false;  // CDisplay::cameraType 0
    std::int32_t colliding_type = 0; // CollidingType +0x24 (6: on a ladder)
};

// The pose a spawn was last drawn in (read-only), for the mouse pick
// (game/picking.h): its triangles in world space, each wound so that
// normalize((v0 - v1) x (v2 - v1)) faces out of the front face (the zone
// records' rule), and each bone that has a parent as (parent, bone) world
// positions.
struct SpawnPose {
    std::vector<glm::vec3> triangles; // 3 vertices each
    std::vector<std::pair<glm::vec3, glm::vec3>> bones;
    glm::vec3 center{0.0f}; // bounding sphere of the triangles
    float radius = 0.0f;
};

bool actor_spawn_pose(const assets::CharacterModel& model, const assets::CharacterMesh& mesh,
                      const PoseInput& pose, const glm::mat4& instance, SpawnPose& out);
void actor_local_triangles(const SpawnPose& pose, const glm::vec3& origin, float heading, std::vector<glm::vec3>& out);

} // namespace hailstone::render
