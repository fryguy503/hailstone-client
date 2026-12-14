#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "assets/character.h"
#include "core/latest_jobs.h"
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
    Ready& ready_;
    std::unordered_map<const assets::CharacterModel*, std::vector<Job>> groups_;
    std::unordered_map<std::uint32_t, Job> requests_;
    Worker worker_;
};

} // namespace hailstone::render
