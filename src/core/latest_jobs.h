#pragma once

// Work done on one background thread for an owner on another (render::ActorRenderer's new appearances), each job
// under a key (a spawn): only the latest job of a key counts. A newer job for the key supersedes the older (whose
// result is never handed back, and which is skipped if it has not started), cancel() drops the key's, and take()
// hands back each current result once, on the owner's thread. The work must not touch the owner's state: it runs
// while the owner goes on.
//
// The thread starts with the object; stop() (and the destructor) drops the jobs not started, waits for the one
// running and joins, so whatever the work uses may go once it returns. Other threads can help it with run_one().

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/profile.h"
#include "platform/crash_log.h"
#include "platform/thread_name.h"

namespace hailstone::core {

enum class JobPriority : std::uint8_t { Normal, High, Highest };

template <class Key, class Result>
class LatestJobs {
public:
    using Work = std::function<Result()>;

    // `name`: the thread's (platform/thread_name.h) and its jobs' on a profiler's timeline, static storage.
    explicit LatestJobs(const char* name = "jobs") : name_(name), thread_([this] { run(); }) {}
    ~LatestJobs() { stop(); }
    LatestJobs(const LatestJobs&) = delete;
    LatestJobs& operator=(const LatestJobs&) = delete;

    // Queues `work` for `key`, superseding the key's job before it. Ignored after stop().
    void submit(const Key& key, Work work, JobPriority priority = JobPriority::Normal) {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) return;
            const std::uint64_t ticket = ++next_ticket_;
            current_[key] = {ticket, priority};
            enqueue({key, ticket, std::move(work), priority});
        }
        wake_.notify_one();
    }
    // Drops the key's job: not started, it is skipped; running or done, its result is not handed back. The result of
    // one dropped while it runs goes on the thread that made it, before that thread's next job: what it holds is free
    // for that job.
    void cancel(const Key& key) {
        std::lock_guard lock(mutex_);
        current_.erase(key);
    }
    // Whether the key has a job whose result take() has not handed back yet (queued, running or done). A job whose
    // work threw is not pending: it has no result.
    bool pending(const Key& key) const {
        std::lock_guard lock(mutex_);
        return current_.contains(key);
    }
    // Same answer as pending(). Raise an existing queued job in place without superseding its work. Requests
    // sharing a key keep their highest priority. Running and completed results are already on their way.
    bool prioritize_pending(const Key& key, JobPriority priority) {
        std::lock_guard lock(mutex_);
        auto it = current_.find(key);
        if (it == current_.end()) return false;
        if (priority <= it->second.priority) return true;
        it->second.priority = priority;
        auto queued = std::find_if(queue_.begin(), queue_.end(),
                                   [&](const Job& job) { return job.ticket == it->second.ticket; });
        if (queued != queue_.end()) {
            Job job = std::move(*queued);
            queue_.erase(queued);
            job.priority = priority;
            enqueue(std::move(job));
        }
        return true;
    }
    std::size_t pending_count() const {
        std::lock_guard lock(mutex_);
        return current_.size();
    }
    // The results of the current jobs done since the last call, each with its key.
    std::vector<std::pair<Key, Result>> take() {
        std::vector<std::pair<Key, Result>> out;
        std::lock_guard lock(mutex_);
        for (auto& d : done_) {
            auto it = current_.find(d.key);
            if (it == current_.end() || it->second.ticket != d.ticket) continue; // superseded or cancelled meanwhile
            current_.erase(it);
            out.emplace_back(std::move(d.key), std::move(d.result));
        }
        done_.clear();
        return out;
    }
    // Whether stop() has begun.
    bool stopping() const {
        std::lock_guard lock(mutex_);
        return stopping_;
    }
    // Waits until no job is queued or running (tests; the owner never needs to).
    void wait_idle() {
        std::unique_lock lock(mutex_);
        idle_.wait(lock, [this] { return idle() || stopped_; });
    }
    // Runs the next job on the calling thread, beside the object's own: how a caller lends another thread. False when
    // none is queued, stop() has begun, or `wanted` is set and returns false. `wanted` is called with the queue's
    // lock held, before a job is taken: it must not call into the queue. A key's jobs may then run at once, the
    // superseded one's result still dropped. stop() waits for a job run here, not for the call to return: the caller
    // must be done with the object before it goes.
    bool run_one(const std::function<bool()>& wanted = {}) {
        std::unique_lock lock(mutex_);
        if (stopping_ || queue_.empty()) return false;
        if (wanted && !wanted()) return false;
        run_next(lock);
        return true;
    }
    // The jobs not started yet, superseded and cancelled ones included.
    std::size_t queued() const {
        std::lock_guard lock(mutex_);
        return queue_.size();
    }
    // Drops the jobs not started, waits for those running and joins the thread. Pending results are dropped too.
    void stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            queue_.clear();
            current_.clear();
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
        std::unique_lock lock(mutex_);
        idle_.wait(lock, [this] { return running_ == 0; }); // run_one's
        done_.clear();
    }

private:
    struct Pending {
        std::uint64_t ticket;
        JobPriority priority;
    };
    struct Job {
        Key key;
        std::uint64_t ticket = 0;
        Work work;
        JobPriority priority;
    };
    struct Done {
        Key key;
        std::uint64_t ticket = 0;
        Result result;
    };

    void enqueue(Job job) {
        // FIFO within each priority. The ordinary all-normal queue still just appends.
        if (queue_.empty() || queue_.back().priority >= job.priority) {
            queue_.push_back(std::move(job));
            return;
        }
        auto pos = std::upper_bound(queue_.begin(), queue_.end(), job.priority,
                                    [](JobPriority p, const Job& queued) { return p > queued.priority; });
        queue_.insert(pos, std::move(job));
    }

    void run() {
        platform::name_thread(name_);
        platform::CrashStack crash_stack;
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) break;
            run_next(lock);
        }
        stopped_ = true;
        idle_.notify_all();
    }

    // Takes a job off the queue, which has one, and runs it without `lock` (held at the call and again after it).
    void run_next(std::unique_lock<std::mutex>& lock) {
        auto next = queue_.begin();
        // Even under a continuous stream of urgent work, give the oldest request a turn.
        if (burst_ >= 8) {
            next = std::min_element(queue_.begin(), queue_.end(),
                                    [](const Job& a, const Job& b) { return a.ticket < b.ticket; });
            burst_ = 0;
        }
        Job job = std::move(*next);
        queue_.erase(next);
        if (auto it = current_.find(job.key); it == current_.end() || it->second.ticket != job.ticket) {
            // Superseded or cancelled before it started. What it holds can be large (an appearance's images): it goes
            // without the lock, which the owner may want.
            ++running_;
            lock.unlock();
            job.work = nullptr;
            lock.lock();
            --running_;
            if (idle()) idle_.notify_all();
            return;
        }
        burst_ = queue_.empty() || job.priority == JobPriority::Normal ? 0 : burst_ + 1;
        ++running_;
        lock.unlock();
        bool ok = true;
        Result result{};
        try {
            const profile::Zone zone(name_);
            result = job.work();
        } catch (...) {
            ok = false;
        }
        job.work = nullptr; // what it held goes here, on this thread, before the owner can stop()
        lock.lock();
        auto it = current_.find(job.key);
        const bool current = it != current_.end() && it->second.ticket == job.ticket;
        if (ok && current) {
            done_.push_back({std::move(job.key), job.ticket, std::move(result)});
        } else if (current) {
            current_.erase(it);
        } else if (ok) { // superseded or cancelled while it ran: nobody takes it
            lock.unlock();
            result = Result{};
            lock.lock();
        }
        --running_;
        if (idle()) idle_.notify_all();
    }
    bool idle() const { return queue_.empty() && running_ == 0; } // with the mutex held

    const char* name_;
    mutable std::mutex mutex_; // guards everything below but thread_
    std::condition_variable wake_, idle_;
    std::deque<Job> queue_;
    std::vector<Done> done_;
    std::unordered_map<Key, Pending> current_; // key -> its latest job's ticket and highest priority
    std::uint64_t next_ticket_ = 0;
    int burst_ = 0;            // urgent jobs taken since the oldest had its turn
    std::size_t running_ = 0; // jobs being run, by the thread and by run_one's callers
    bool stopping_ = false;
    bool stopped_ = false;
    std::thread thread_; // last: starts after the members above are made
};

} // namespace hailstone::core
