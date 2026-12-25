#include "render/actor_palette.h"

#include <algorithm>

#include "assets/character.h"
#include "core/worker_pool.h"
#include "render/actor_draw.h"
#include "render/actor_layers.h"

namespace hailstone::render {

std::uint32_t ActorPalette::fit(std::span<Job> jobs, std::uint32_t capacity) {
    std::uint32_t used = 0;
    // The ordinary case stays a single linear pass. Under pressure, assign only the slices in priority
    // order. Keep the instance order stable for mounts, translucency and history.
    for (auto& job : jobs) {
        if (job.count > capacity - used) {
            used = 0;
            for (auto priority : {Priority::Focus, Priority::Visible, Priority::Equipment, Priority::Shadow}) {
                for (auto& candidate : jobs) {
                    if (candidate.priority != priority) continue;
                    if (candidate.count > capacity - used) {
                        candidate.first = capacity;
                        continue;
                    }
                    candidate.first = used;
                    used += candidate.count;
                }
            }
            return used;
        }
        job.first = used;
        used += job.count;
    }
    return used;
}

void ActorPalette::pose(std::span<const ActorDraw> actors, std::span<Job> jobs, std::span<glm::mat4> bones) {
    core::parallel_for(jobs.size(), kPoseGrain, [&](std::size_t begin, std::size_t end) {
        thread_local std::vector<assets::BonePose> local, previous;
        thread_local std::vector<glm::mat4> world;
        const ActorDraw* cached = nullptr;
        const assets::CharacterMesh* cached_mesh = nullptr;
        for (std::size_t j = begin; j < end; ++j) {
            Job& job = jobs[j];
            job.posed = false;
            const ActorDraw& a = actors[job.actor];
            const glm::mat4 instance = actor_draw_matrix(a);
            if (job.reuse && job.local_cache && std::size_t{job.first} + job.count <= bones.size()) {
                for (std::size_t b = 0; b < job.count; ++b)
                    bones[job.first + b] = instance * job.local_cache[b];
                job.posed = true;
                continue;
            }
            // The worker's immediately preceding model-space skin is reusable for synchronised
            // copies. Never share camera-driven bones, layered actions or moving equipment.
            const bool simple = !a.upper_clip && !a.upper_previous_clip && !a.previous_clip &&
                                a.model->live_bones.empty() && job.mesh->posed.empty();
            if (!(simple && cached && cached_mesh == job.mesh && cached->model == a.model &&
                  cached->clip == a.clip && cached->time == a.time && cached->loop == a.loop &&
                  cached->global_ms == a.global_ms)) {
                cached = nullptr;
                pose_actor(*a.model, actor_pose_input(a), local, previous, world);
                a.model->skin(world);
                assets::CharacterMesh::PoseClock clock;
                clock.time_ms = a.global_ms;
                clock.camera_view = a.camera_view ? &*a.camera_view : nullptr;
                clock.instance = instance;
                if (!job.mesh->append_skin_bones(world, job.mesh->posed.empty() ? nullptr : &clock)) continue;
                if (simple) {
                    cached = &a;
                    cached_mesh = job.mesh;
                }
            }
            if (world.size() != job.count || std::size_t{job.first} + job.count > bones.size()) continue;
            if (job.local_cache) std::copy(world.begin(), world.end(), job.local_cache);
            glm::mat4* out = bones.data() + job.first;
            for (std::size_t b = 0; b < world.size(); ++b) out[b] = instance * world[b];
            job.posed = true;
        }
    });
}

void ActorPalette::begin_frame(bool motion, std::uint64_t serial) {
    jobs_.clear();
    bones_.clear();
    previous_.clear();
    serial_ = serial;
    motion_ = motion;
    // The temporal upscaler's motion: a new frame makes this frame's bones the last frame's.
    if (motion)
        history_.begin_frame(serial);
    else if (history_.size())
        history_.clear();
}

std::uint32_t ActorPalette::fit(const std::function<void(const Job&)>& rejected) {
    const std::uint32_t used = fit(jobs_, kMaxBones);
    std::erase_if(jobs_, [&](const Job& job) {
        if (job.first < kMaxBones) return false;
        rejected(job);
        return true;
    });
    bones_.resize(used);
    return used;
}

void ActorPalette::reuse_distant(std::span<const ActorDraw> actors, const std::function<unsigned(const Job&)>& interval) {
    // A cache is valid only for a continuously visible looping action with unchanged bindings.
    std::erase_if(distant_, [&](const auto& kv) { return kv.second.frame + 1 < serial_; });
    for (auto& job : jobs_) {
        const auto& a = actors[job.actor];
        if (!a.motion_key || !a.loop || a.attached || a.upper_clip || a.previous_clip || a.upper_previous_clip ||
            !a.model->live_bones.empty() || !job.mesh->posed.empty()) continue;
        const auto every = interval(job);
        if (!every) continue;
        auto& cache = distant_[a.motion_key];
        if (cache.frame == serial_) continue; // a duplicate key never shares writable storage
        job.reuse = cache.frame + 1 == serial_ && cache.model == a.model && cache.mesh == job.mesh &&
                    cache.clip == a.clip && cache.bones.size() == job.count && a.global_ms - cache.sampled < every;
        cache.frame = serial_;
        if (!job.reuse) {
            cache.model = a.model;
            cache.mesh = job.mesh;
            cache.clip = a.clip;
            cache.sampled = a.global_ms;
            cache.bones.resize(job.count);
        }
        job.local_cache = cache.bones.data();
    }
}

void ActorPalette::pose(std::span<const ActorDraw> actors,
                        const std::function<void(const Job&, std::span<const glm::mat4>)>& posed,
                        const std::function<void(const Job&)>& failed) {
    pose(actors, jobs_, bones_);
    if (motion_) previous_.resize(bones_.size());
    for (const Job& job : jobs_) {
        if (!job.posed) {
            if (job.local_cache) distant_.erase(actors[job.actor].motion_key);
            failed(job);
            continue;
        }
        const std::span<const glm::mat4> now(bones_.data() + job.first, job.count);
        posed(job, now);
        // A frame ago, beside them (the same bones, or this frame's for an instance new or changed since).
        if (motion_) {
            const auto key = actors[job.actor].motion_key;
            const std::vector<glm::mat4>* before = key ? history_.keep(key, now.data(), job.count) : nullptr;
            glm::mat4* out = previous_.data() + job.first;
            if (before && before->size() == job.count) std::copy(before->begin(), before->end(), out);
            else std::copy(now.begin(), now.end(), out);
        }
    }
}

} // namespace hailstone::render
