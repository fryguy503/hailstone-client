#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

#include "app/frame_pace.h"

namespace hailstone::app {

// Never take the character preview, the scene behind a loading screen or a previous connection's world.
struct StreamScene {
    bool in_world = false;
    bool pre_game = false;
    bool settling = false;
    bool minimized = false;
    std::uint32_t world = 0; // nonzero only for the connection and zone actually on screen
    bool vitals = false;
    int resolution = 720;
};

class StreamSession {
public:
    // Return true when the window needs clearing, even if no game frame can be acquired.
    bool update(StreamScene scene) {
        if (!scene.in_world || scene.pre_game || scene.settling || scene.minimized) scene.world = 0;
        if (scene.world == world_ && (!world_ || (scene.vitals == vitals_ && scene.resolution == resolution_)))
            return false;
        const bool clear = world_ != 0;
        world_ = scene.world;
        vitals_ = scene.vitals;
        resolution_ = scene.resolution;
        cadence_ = {};
        // A readback may return several frames later. Reopening in the same zone is a new session too.
        if (world_ && ++serial_ == 0) ++serial_;
        return clear;
    }

    std::uint64_t epoch() const { return world_ ? serial_ : 0; }
    bool show_vitals() const { return world_ && vitals_; }
    bool capture_due(std::chrono::steady_clock::time_point tick, int fps, bool available = true) {
        // Reuse the game's fractional cadence with at most half a millisecond of scheduling tolerance.
        if (!world_ || !cadence_.due({1000, fps}, tick)) return false;
        cadence_.acquired(tick);
        return available; // A missed deadline is dropped, never repaid by an extra copy on the next game frame.
    }

private:
    DrawCadence cadence_;
    std::uint64_t serial_ = 0;
    std::uint32_t world_ = 0;
    bool vitals_ = false;
    int resolution_ = 720;
};

// Only proportions travel to the output window. An unavailable maximum leaves the bar out.
inline int stream_percent(std::int64_t current, std::int64_t maximum) {
    if (maximum <= 0) return -1;
    if (current >= maximum) return 100;
    return static_cast<int>(100.0 * static_cast<double>(std::max<std::int64_t>(0, current)) /
                            static_cast<double>(maximum));
}

} // namespace hailstone::app
