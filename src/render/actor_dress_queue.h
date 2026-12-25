#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "assets/character.h"
#include "core/latest_jobs.h"
#include "core/worker_pool.h"
#include "game/appearance.h"

namespace hailstone::render {

// In first person the local player's mesh supplies only the two hands' effects. Keep both when
// the hidden body changes. If one item is still coming, let it finish even while the other changes.
enum class HandDress { Replace, Keep, Finish };

inline HandDress hand_dress(const game::Appearance& requested, const game::Appearance& desired, bool installed) {
    const auto& a = requested.material;
    const auto& b = desired.material;
    if (a[game::kSlotPrimary] == b[game::kSlotPrimary] && a[game::kSlotSecondary] == b[game::kSlotSecondary])
        return HandDress::Keep;
    if (!installed)
        for (auto slot : {game::kSlotPrimary, game::kSlotSecondary})
            if (a[slot] && a[slot] == b[slot]) return HandDress::Finish;
    return HandDress::Replace;
}

// Only while a visible spawn has no mesh. One change can supersede the initial outfit normally.
// From the second change on, finish a stable unarmed body before chasing the latest outfit again.
// Owned by the spawn state so neither a replacement spawn nor a different rig inherits the wait.
class FirstAppearance {
public:
    bool needs_body(const game::Appearance& requested, const game::Appearance& desired) {
        if (requested == desired) return false;
        return std::exchange(superseded_, true);
    }

private:
    bool superseded_ = false;
};

// How many of the frame's workers may dress beside the queue's own thread behind the loading screen: half of them, so
// the frame keeps the rest, and no more than kMaxDressHelpers (dressing itself is one at a time, CharacterLibrary's
// mutex: more would mostly wait). None with one worker: a PC with two hardware threads.
inline constexpr unsigned kMaxDressHelpers = 3;
inline unsigned dress_helper_count(unsigned pool_workers) { return std::min(pool_workers / 2, kMaxDressHelpers); }

// What a finished look does next about the textures it needs that are neither on the GPU nor in its plan: another job
// claimed them first (TextureClaims) and has not had them installed, or that job was dropped, or they were evicted.
// Reading them on the render thread would hold the frame for as long as they take: tens of milliseconds for some.
enum class DressStep {
    Install, // all there (or, as a last resort, the render thread reads the rest)
    Wait,    // another job has them: look again next frame
    Fetch,   // back to the worker, which reads them
};
// Frames a look may wait for a texture another job is reading, about half a second; then it reads its own.
inline constexpr int kMaxDressDefer = 30;
// Times it may go back to the worker. One is enough unless a texture it counted on goes meanwhile.
inline constexpr int kMaxDressFetches = 3;
// `unclaimed`, `claimed`: whether such textures are missing that no job has, and that another job has; `deferred` and
// `fetches`: the frames it waited and the times it went back so far.
inline DressStep dress_step(bool unclaimed, bool claimed, int deferred, int fetches) {
    if (!unclaimed && !claimed) return DressStep::Install;
    if (!unclaimed && deferred < kMaxDressDefer) return DressStep::Wait;
    return fetches < kMaxDressFetches ? DressStep::Fetch : DressStep::Install;
}

// A request belongs to a model and its effective look, not to the first spawn that asked for it.
// The render thread alone manages subscribers, even while the worker holds the request as an opaque key.
// Keep the group together through the wait for upload budget, so late arrivals join the same result.
template <class Result>
class ActorDressQueue {
    struct Request {
        std::shared_ptr<const assets::CharacterModel> model;
        game::Appearance look;
        std::unordered_set<std::uint32_t> subscribers;
        std::shared_ptr<Result> result;
    };
    using Job = std::shared_ptr<Request>;
    using Worker = core::LatestJobs<Job, Result>;

public:
    using Ready = std::unordered_map<std::uint32_t, std::shared_ptr<Result>>;
    explicit ActorDressQueue(Ready& ready) : ready_(ready) {}
    // The order matters: a helper no worker has started yet runs here when its handle goes, and must find nothing
    // to do.
    ~ActorDressQueue() {
        helper_limit_ = 0;
        worker_.stop();
        helpers_.clear(); // waits for the helpers, which use worker_
    }
    ActorDressQueue(const ActorDressQueue&) = delete;
    ActorDressQueue& operator=(const ActorDressQueue&) = delete;

    // Up to `count` workers of the frame's pool (core::workers) take jobs too, from now on. 0, the default: none, and
    // a helper at work stops after the job it has.
    void set_helpers(unsigned count) {
        helper_limit_ = count;
        start_helpers();
    }

    void submit(std::uint32_t id, const std::shared_ptr<const assets::CharacterModel>& model,
                const game::Appearance& look, typename Worker::Work work, core::JobPriority priority) {
        cancel(id);
        auto& group = groups_[model.get()];
        auto it = std::find_if(group.begin(), group.end(), [&](const Job& job) { return job->look == look; });
        Job job;
        if (it == group.end()) {
            job = std::make_shared<Request>();
            job->model = model;
            job->look = look;
            group.push_back(job);
            worker_.submit(job, std::move(work), priority);
            start_helpers();
        } else {
            job = *it;
            if (job->result) ready_[id] = job->result;
            else worker_.prioritize_pending(job, priority);
        }
        job->subscribers.insert(id);
        requests_.emplace(id, std::move(job));
    }

    void cancel(std::uint32_t id) {
        auto it = requests_.find(id);
        if (it == requests_.end()) return;
        Job job = std::move(it->second);
        requests_.erase(it);
        ready_.erase(id);
        job->subscribers.erase(id);
        if (!job->subscribers.empty()) return;
        if (!job->result) worker_.cancel(job);
        auto group = groups_.find(job->model.get());
        std::erase(group->second, job);
        if (group->second.empty()) groups_.erase(group);
    }

    void poll() {
        for (auto& [job, result] : worker_.take()) {
            job->result = std::make_shared<Result>(std::move(result));
            for (auto id : job->subscribers) ready_[id] = job->result;
        }
        start_helpers();
    }

    // Sends `id`'s finished request back to the worker for `work`, whose result takes the old one's place for every
    // subscriber. The caller takes what it needs of the old result along in `work`.
    void redo(std::uint32_t id, typename Worker::Work work, core::JobPriority priority) {
        auto it = requests_.find(id);
        if (it == requests_.end() || !it->second->result) return;
        const Job job = it->second;
        job->result.reset();
        for (auto subscriber : job->subscribers) ready_.erase(subscriber);
        worker_.submit(job, std::move(work), priority);
        start_helpers();
    }

    bool prioritize_pending(std::uint32_t id, core::JobPriority priority) {
        auto it = requests_.find(id);
        if (it == requests_.end()) return false;
        if (it->second->result || worker_.prioritize_pending(it->second, priority)) return true;
        cancel(id); // worker threw, allow a new request
        return false;
    }
    void wait_idle() { worker_.wait_idle(); } // tests

private:
    // A helper for each job waiting, within the limit. Only a finished helper's handle is replaced: dropping one still
    // queued would run it on this thread.
    void start_helpers() {
        const unsigned limit = helper_limit_;
        core::WorkerPool* pool = limit ? core::workers() : nullptr;
        if (!pool || pool->workers() == 0) return; // a pool without threads would run it here, at once
        if (helpers_.size() < limit) helpers_.resize(limit);
        std::size_t waiting = worker_.queued();
        for (unsigned i = 0; i < limit && waiting > 0; ++i) {
            if (!helpers_[i].ready()) continue;
            helpers_[i] = pool->run([this, i] {
                while (i < helper_limit_ && worker_.run_one()) {}
            });
            --waiting;
        }
    }

    Ready& ready_;
    std::unordered_map<const assets::CharacterModel*, std::vector<Job>> groups_;
    std::unordered_map<std::uint32_t, Job> requests_;
    Worker worker_{"appearances"};
    std::atomic<unsigned> helper_limit_{0};
    std::vector<core::WorkerPool::Task> helpers_;
};

} // namespace hailstone::render
