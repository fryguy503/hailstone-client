#pragma once

// The next zone prepared (app/zone_prepare.h) on a thread of its own while the server still moves the player there:
// started when the server names the zone, taken by the load once OP_NewZone is here. It holds copies of all it reads
// and owns no GPU object, so nothing that happens meanwhile (a lost device, a camp, a refused zone) has to wait for it.

#include <functional>
#include <memory>
#include <string_view>
#include <thread>

#include "app/zone_prepare.h"

namespace hailstone::app {

// When a zone the server named may be begun (ClientApp::start_zone_ahead).
struct ZoneAheadStart {
    bool zoning = false;           // a zone change; else a login, on the way from character select
    bool zone_held = false;        // a zone is still loaded
    bool character_select = false; // and it is character select's small scene, which stays until the load
    bool server_files = false;     // the server has files of its own over the game's
};
constexpr bool zone_ahead_may_start(const ZoneAheadStart& s) {
    // Two zones would need the memory of both.
    if (s.zone_held && !s.character_select) return false;
    // A login checks the server's files before the zone loads and may replace its archives: they are not opened
    // before that (Windows does not replace a mapped file). By a zone change they are settled.
    return s.zoning || !s.server_files;
}

class ZoneAhead {
public:
    ZoneAhead() = default;
    // Drops what is left and waits for the thread, at most for the step in hand. The pool and the renderer's module
    // must outlive this.
    ~ZoneAhead();
    ZoneAhead(const ZoneAhead&) = delete;
    ZoneAhead& operator=(const ZoneAhead&) = delete;

    // Replaces an earlier zone nobody took. False, and nothing starts, while a dropped one is still ending: two at once
    // would need the memory of both.
    bool start(ZoneInputs inputs, const GameDir& game, render::ZoneRenderer::Prepare build, core::WorkerPool* pool);
    // Whether a zone was started and neither taken nor dropped.
    bool started() const { return job_ != nullptr; }
    // Whether the job has finished, with a result or with an error.
    bool ready() const;
    // Whether the job has finished with an error (ready and the zone did not build).
    bool failed() const;
    // Lets what is left go and joins the thread.
    void wait_ended();
    // The zone, waited for, when it is the one `now` would give; else it is dropped and this is null: the caller
    // prepares it itself. `land_ready` as ZonePrepareHooks's, but on this thread. Rethrows what preparing it threw.
    std::unique_ptr<PreparedZone> take(const ZoneInputs& now, const std::function<void(PreparedZone&)>& land_ready);
    // Lets the zone go without waiting: the thread frees it when its step in hand is done. Nothing without one.
    void drop(std::string_view why);

private:
    struct Job;
    std::shared_ptr<Job> job_;     // shared with the thread
    std::shared_ptr<Job> running_; // the thread's, also once taken or dropped
    std::thread thread_;
};

} // namespace hailstone::app
