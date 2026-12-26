#include "app/zone_ahead.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <utility>

#include "core/game_dir.h"
#include "core/log.h"
#include "platform/crash_log.h"
#include "platform/thread_name.h"

namespace hailstone::app {

namespace {
using Clock = std::chrono::steady_clock;
long long ms(Clock::duration d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); }
} // namespace

struct ZoneAhead::Job {
    ZoneInputs inputs;
    GameDir game; // a copy: the files as they were when the zone was named
    const Clock::time_point began = Clock::now();
    std::atomic<bool> dropped{false}; // set under the mutex
    std::atomic<bool> idle{false};    // the thread is about to end, with nothing left to free
    std::mutex mutex; // guards everything below
    std::condition_variable changed;
    // Kept here, not on the thread's stack, so it is still whole for take when preparing it throws.
    std::unique_ptr<PreparedZone> zone;
    bool land_ready = false;
    bool done = false;
    std::exception_ptr error;
    Clock::time_point ended;
};

ZoneAhead::~ZoneAhead() { wait_ended(); }

bool ZoneAhead::ready() const {
    if (!job_) return false;
    std::lock_guard lock(job_->mutex);
    return job_->done;
}

bool ZoneAhead::failed() const {
    if (!job_) return false;
    std::lock_guard lock(job_->mutex);
    return job_->done && job_->error != nullptr;
}

void ZoneAhead::wait_ended() {
    drop("wait ended");
    if (thread_.joinable()) thread_.join();
}

bool ZoneAhead::start(ZoneInputs inputs, const GameDir& game, render::ZoneRenderer::Prepare build,
                      core::WorkerPool* pool) {
    drop("another zone was named");
    if (thread_.joinable()) {
        if (!running_->idle) return false;
        thread_.join();
    }
    auto job = std::make_shared<Job>();
    job->inputs = std::move(inputs);
    job->game = game;
    job->zone = std::make_unique<PreparedZone>(pool);
    log::info("zone ahead: {} begun", job->inputs.zone);
    thread_ = std::thread([job, build, pool] {
        const platform::CrashStack crash_stack; // a report even when the stack runs out
        platform::name_thread("zone loader");
        ZonePrepareHooks hooks;
        hooks.cancelled = [&job] { return job->dropped.load(std::memory_order_relaxed); };
        hooks.land_ready = [&job](PreparedZone&) {
            std::lock_guard lock(job->mutex);
            job->land_ready = true;
            job->changed.notify_all();
        };
        std::exception_ptr error;
        try {
            // take reads the pointer only after land_ready or done, and changes it only after done.
            prepare_zone(*job->zone, job->inputs, job->game, build, pool, hooks);
        } catch (...) {
            error = std::current_exception();
        }
        std::unique_ptr<PreparedZone> unwanted; // freed here, off the main thread
        {
            std::lock_guard lock(job->mutex);
            job->error = error;
            job->ended = Clock::now();
            if (job->dropped) unwanted = std::move(job->zone);
            job->done = true;
            job->changed.notify_all();
        }
        unwanted.reset();
        job->idle = true;
    });
    running_ = job;
    job_ = std::move(job);
    return true;
}

std::unique_ptr<PreparedZone> ZoneAhead::take(const ZoneInputs& now,
                                              const std::function<void(PreparedZone&)>& land_ready) {
    if (!job_) return nullptr;
    if (job_->inputs.zone != now.zone) {
        drop("the server sent another zone");
        return nullptr;
    }
    if (!(job_->inputs == now)) {
        drop("settings or files changed since");
        return nullptr;
    }
    const auto job = std::exchange(job_, nullptr);
    const auto asked = Clock::now();
    std::unique_lock lock(job->mutex);
    job->changed.wait(lock, [&] { return job->land_ready || job->done; });
    if (job->land_ready && land_ready) {
        // The thread goes on with the build. What it and this touch of the zone are different members.
        lock.unlock();
        try {
            land_ready(*job->zone);
        } catch (...) {
            job_ = job;
            drop("its plants could not be started");
            throw;
        }
        lock.lock();
    }
    job->changed.wait(lock, [&] { return job->done; });
    auto zone = std::move(job->zone);
    lock.unlock();
    if (job->error) std::rethrow_exception(job->error);
    log::info("zone ahead: {} built in {} ms, {} ms of them waited for", job->inputs.zone, ms(job->ended - job->began),
              ms(Clock::now() - asked));
    return zone;
}

void ZoneAhead::drop(std::string_view why) {
    const auto job = std::exchange(job_, nullptr);
    if (!job) return;
    log::info("zone ahead: {} dropped after {} ms: {}", job->inputs.zone, ms(Clock::now() - job->began), why);
    std::unique_ptr<PreparedZone> built;
    std::lock_guard lock(job->mutex);
    job->dropped = true;
    if (job->done) built = std::move(job->zone);
}

} // namespace hailstone::app
