#pragma once

// The frame's bone palette for skinned characters, without a GPU (shaders/actor.vert reads it): which instances get
// bones within the budget (by priority), the distant ones' reuse of an earlier pose (Animation LOD), each instance posed
// and skinned on the workers into its own slice, and the last frame's bones beside them for the temporal upscaler's
// motion (render/bone_history.h). Vulkan's render::ActorRenderer copies it into its bones buffer; it is apart from
// Vulkan so that either renderer can draw the same palette.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "render/bone_history.h"

namespace hailstone::assets { struct AnimationClip; struct CharacterMesh; struct CharacterModel; }

namespace hailstone::render {

struct ActorDraw;

class ActorPalette {
public:
    // Each frame's bones, then from kMaxBones on each instance's bones a frame ago at the same place (actor.vert's
    // kPrevBones; this frame's where none were kept).
    static constexpr std::uint32_t kMaxBones = 65536;
    static constexpr std::size_t kPoseGrain = 4; // instances a worker takes at a time

    enum class Priority { Focus, Visible, Equipment, Shadow };
    // One instance to pose: actors[actor] with `mesh`, into its slice [first, first + count) of the frame's bones.
    struct Job {
        std::size_t actor = 0;
        const assets::CharacterMesh* mesh = nullptr;
        std::uint32_t first = 0, count = 0;
        bool posed = false;
        Priority priority = Priority::Visible;
        glm::mat4* local_cache = nullptr;
        bool reuse = false;
    };

    // Assigns slices within capacity. A rejected job gets first == capacity and no slice.
    static std::uint32_t fit(std::span<Job> jobs, std::uint32_t capacity);
    // Poses, skins (the mesh's skin bones after the skeleton's) and places each job's instance into its own slice of
    // `bones`, on the workers (core::parallel_for). A job whose skin bindings fail, or that makes other than `count`
    // bones, is left posed false and its slice unwritten.
    static void pose(std::span<const ActorDraw> actors, std::span<Job> jobs, std::span<glm::mat4> bones);

    // A new frame. `motion`: keep the last frame's bones (the temporal upscaler); `serial` the frame's number
    // (VkContext::frames_begun, 1 the first).
    void begin_frame(bool motion, std::uint64_t serial);
    void add(std::size_t actor, const assets::CharacterMesh* mesh, std::uint32_t count, Priority priority) {
        jobs_.push_back({actor, mesh, 0, count, false, priority});
    }
    // Fits the jobs into kMaxBones; `rejected` hears each one left out, which is dropped. The bones used.
    std::uint32_t fit(const std::function<void(const Job&)>& rejected);
    // Animation LOD: a distant looping instance keeps its last pose while `interval(job)` (ms, 0: every frame) has not
    // passed since it was sampled.
    void reuse_distant(std::span<const ActorDraw> actors, const std::function<unsigned(const Job&)>& interval);
    // Poses every job into the frame's bones, then keeps the motion history: `posed(job, bones)` hears each one posed
    // with its slice, `failed(job)` each one that was not.
    void pose(std::span<const ActorDraw> actors, const std::function<void(const Job&, std::span<const glm::mat4>)>& posed,
              const std::function<void(const Job&)>& failed);

    // A replacement spawn may reuse both the numeric id and the bone count of its predecessor (BoneHistory::forget).
    void forget(std::uint64_t key) { history_.forget(key); }
    std::span<Job> jobs() { return jobs_; }
    // This frame's bones, and (with motion) the last frame's at the same places.
    std::span<const glm::mat4> bones() const { return bones_; }
    std::span<const glm::mat4> previous() const {
        return motion_ ? std::span<const glm::mat4>(previous_) : std::span<const glm::mat4>();
    }
    bool motion() const { return motion_; }

private:
    struct DistantPose {
        const assets::CharacterModel* model = nullptr;
        const assets::CharacterMesh* mesh = nullptr;
        const assets::AnimationClip* clip = nullptr;
        std::uint64_t frame = 0;
        std::uint32_t sampled = 0;
        std::vector<glm::mat4> bones;
    };
    std::vector<Job> jobs_;
    std::vector<glm::mat4> bones_, previous_; // kept from frame to frame, so they are not reallocated
    BoneHistory history_;
    std::unordered_map<std::uint64_t, DistantPose> distant_;
    std::uint64_t serial_ = 0;
    bool motion_ = false;
};

} // namespace hailstone::render
