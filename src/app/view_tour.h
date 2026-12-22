#pragma once

// --tour FILE (the zone viewer): many stops in one run, so a zone is loaded once for all of them. Here, without a GPU:
// the file's stops, which frames save a picture and how long the viewer holds between two stops. The viewer
// (app/zone_viewer_vulkan.cpp) starts each stop as a new run would.
//
// One stop a line, `#` starts a comment:
//   TAG  X Y Z  YAW PITCH  HOUR  FRAMES  MODE  [stand] [pan=D] [fly=X,Y,Z] [shots=20,40,80]
// MODE is `time` (mean GPU time as --frames logs it) or `shot` (a picture at the last frame, or at each of shots=).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

namespace hailstone::app {

inline constexpr std::size_t kMaxTourStops = 256;
inline constexpr std::size_t kMaxTourShots = 32;
inline constexpr int kMaxTourFrames = 100000;
inline constexpr std::size_t kMaxTourTag = 64; // a tag names a picture file
// Frames held between two stops at least: the last one's GPU times and picture have been read back.
inline constexpr std::uint32_t kTourMinHeld = 3;
// The dither's, the AO's and the lighting's own cycle, in frames.
inline constexpr std::uint32_t kTourFrameCycle = 8;
// A hold longer than this has stopped drawing (a minimized window): the tour fails rather than spin.
inline constexpr double kTourHoldSeconds = 30.0;

struct TourStop {
    std::string tag;
    glm::vec3 position{0.0f};
    float yaw_deg = 0.0f, pitch_deg = 0.0f;
    float hour = 0.0f;
    int frames = 0;
    bool shot = false;
    bool stand = false;
    float pan = 0.0f;       // degrees a second, as --pan
    glm::vec3 fly{0.0f};    // units a second, as --fly
    std::vector<int> shots; // rising, 1 .. frames; empty: the last frame
};

struct ViewTour {
    std::vector<TourStop> stops;
    std::string error; // "line N: why"; empty when the whole text was read
};

ViewTour parse_view_tour(std::string_view text);

// The picture to save while drawing frame `frame` (from 0) of `stop`: TAG.png, or TAG-<n>.png for a number of shots=.
// As --frames n --screenshot, the picture of n is taken at frame n - 1.
std::optional<std::string> tour_shot_name(const TourStop& stop, int frame);

// Whether the next stop may begin: `held` frames were drawn since the last one ended, and `frames_since_first` (frames
// begun since the first stop's) is a whole number of cycles, so the temporal jitter (`jitter_phases` long) and the
// 8-frame patterns stand where a new run's stand.
bool tour_can_begin(std::uint32_t held, std::uint64_t frames_since_first, std::uint32_t jitter_phases);

} // namespace hailstone::app
