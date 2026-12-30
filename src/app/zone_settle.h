#pragma once

// The loading screen's last stretch after a zone-in. The original loads everything it shows before it leaves the
// loading screen (ProcessGame's zone-in runs to "Initialization complete." with the zone, its actors and the UI built),
// so nothing appears afterwards. This client builds some of it as the
// world is first drawn: the characters' appearances (built on render::ActorRenderer's worker, put up within its build
// budget), the light shadows' cubes (one a frame behind the cover, a few faces a frame otherwise), the UI pack's
// windows on their first frame, and the grass nearest the player (render::FloraSelection's helpers). So once the
// network's zone-in is done (OP_ClientReady sent) the game runs and draws as usual behind the loading screen until
// those are done, for at least kMinFrames frames and at most kTimeout seconds (a model or texture that never comes
// cannot keep the player out). The grass nearby holds it up at most kGrassWait after the rest is done. The connection
// is polled every frame meanwhile, as always.

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>

#include "assets/wld.h"

namespace hailstone::app {

// The loading cover keeps the in-game windows from taking mouse presses while the world settles. A native plugin
// question must remain answerable above it; /safelock still owns the mouse even while that question is open.
inline bool ui_mouse_locked(bool in_game, bool interface_locked, bool settling, bool consent_pending) {
    return in_game && (interface_locked || (settling && !consent_pending));
}

// What a frame drawn behind the loading screen still left undone.
struct ZoneSettleFrame {
    std::size_t actors_waiting = 0; // spawns in view drawn without their appearance (ActorRenderer stats, undressed)
    std::size_t shadow_builds = 0;  // light shadow cubes being drawn this frame (render::point_shadows.h)
    bool scene = false;             // the world was drawn (the zone, its objects, flora, sky, spawns)
    bool ui = false;                // the UI pack ran its in-game frame
    std::size_t objects_waiting = 0; // visible world models still streaming
    std::size_t grass_waiting = 0;  // grass tiles nearest the player without a grown result yet
};

// The room for decoded character WLDs (assets::wld::WldFile::set_retain_budget): more behind a loading screen, whether
// the zone loads there or settles, and the usual amount everywhere else, however the loading screen went.
inline std::size_t character_file_room(bool loading_screen, bool settling) {
    using assets::wld::WldFile;
    return loading_screen || settling ? WldFile::kLoadingRetainBudget : WldFile::kDefaultRetainBudget;
}

class ZoneSettle {
public:
    static constexpr int kMinFrames = 3;       // the world drawn this often (the frames in flight see it all)
    static constexpr double kTimeout = 15.0;   // seconds at most behind the loading screen
    static constexpr double kGrassWait = 1.0;  // seconds the grass nearby may hold it up after the rest is done

    void begin(double now) {
        *this = ZoneSettle{};
        active_ = true;
        start_ = now;
    }
    void cancel() { active_ = false; }
    bool active() const { return active_; }
    bool timed_out() const { return timed_out_; }
    double seconds(double now) const { return now - start_; }
    int frames() const { return frames_; }
    std::size_t most_waiting() const { return most_waiting_; } // the most spawns waiting for an appearance at once
    // Seconds since everything but the grass nearby was done (0 until then).
    double grass_wait(double now) const { return rest_at_ ? std::max(0.0, now - *rest_at_) : 0.0; }
    std::size_t grass_left() const { return grass_left_; } // the last frame's grass tiles nearby without a result

    // One frame drawn behind the loading screen; true when the loading screen can go (and the settle ends).
    bool update(const ZoneSettleFrame& f, double now) {
        if (!active_) return false;
        if (f.scene && f.ui) ++frames_;
        waiting_ = f.actors_waiting;
        objects_ = f.objects_waiting;
        shadows_ = f.shadow_builds;
        grass_left_ = f.grass_waiting;
        most_waiting_ = std::max(most_waiting_, waiting_);
        const bool rest_done = frames_ >= kMinFrames && waiting_ == 0 && objects_ == 0 && shadows_ == 0;
        if (rest_done && !rest_at_) rest_at_ = now;
        bool done = false;
        // Once the rest is done, later spawns, objects or shadows arriving do not hold the loading screen again:
        // the grass nearby or the 1 s limit decides.
        if (rest_at_) done = grass_left_ == 0 || now - *rest_at_ >= kGrassWait || now - start_ >= kTimeout;
        if (!rest_at_ && now - start_ >= kTimeout) {
            timed_out_ = true;
            done = true;
        }
        if (done) active_ = false;
        // The bar never goes back: more spawns arriving add to what is left, not to what was done.
        float frames = static_cast<float>(std::min(frames_, kMinFrames)) / kMinFrames;
        float actors = most_waiting_ ? 1.0f - static_cast<float>(waiting_) / static_cast<float>(most_waiting_) : 1.0f;
        float scene = shadows_ || objects_ ? 0.0f : 1.0f;
        progress_ = std::max(progress_, (frames + actors + scene) / 3.0f);
        if (!active_) progress_ = 1.0f;
        return !active_;
    }

    // 0..1 for the loading screen's bar.
    float progress() const { return progress_; }
    // What it is waiting for, for the loading screen's line.
    std::string detail() const {
        if (rest_at_ && grass_left_) return "Growing the grass (" + std::to_string(grass_left_) + " left)";
        if (waiting_) return "Dressing characters (" + std::to_string(waiting_) + " left)";
        if (objects_) return "Loading objects (" + std::to_string(objects_) + " left)";
        if (shadows_) return "Casting shadows";
        return "Entering the world";
    }

private:
    bool active_ = false;
    bool timed_out_ = false;
    double start_ = 0.0;
    int frames_ = 0;
    std::size_t waiting_ = 0, most_waiting_ = 0, objects_ = 0, shadows_ = 0;
    std::size_t grass_left_ = 0;
    std::optional<double> rest_at_; // when the rest was first done
    float progress_ = 0.0f;
};

} // namespace hailstone::app
