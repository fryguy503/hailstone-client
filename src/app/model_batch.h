#pragma once

// The viewer's batch of pictures (--model-batch, docs/m2-models.md "Race images", "Item images"): each look of a job
// list (assets/look_jobs.h, written by m2races --images or m2items --images: a creature or an item) drawn alone, the
// camera fitted to it, and saved as a JPEG with the job's comment, all in one run so the renderer starts once. A picture already there is kept unless --batch-redo.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <glm/glm.hpp>

namespace hailstone::render { class RendererChoice; }

namespace hailstone::app {

struct ModelBatchOptions {
    std::string game_dir;
    std::string classic_dir;
    bool validation = false;
    std::filesystem::path jobs; // the job list; each picture's file is relative to its folder
    int size = 512;             // --batch-size: the pictures' width and height in pixels
    bool redo = false;          // --batch-redo: draw pictures already there again
    int quality = 90;           // JPEG quality
    float heading = 0.0f;       // --model-heading: the model's heading, 0..512 (0 faces +X)
    // --batch-part K/N: this run draws the K-th of N shares of the list (batch_part_takes), so N runs at once share
    // it without drawing a picture twice: the drawing is one model at a time, one CPU core a run.
    int part = 1, parts = 1;
    // --batch-fps: a spell look's video's frames a second (app/model_batch_spells.h), 5 to 30.
    int fps = 10;
};

// "K/N" with 1 <= K <= N <= 64, as --batch-part takes it, or nullopt.
inline std::optional<std::pair<int, int>> parse_batch_part(std::string_view text) {
    const auto slash = text.find('/');
    if (slash == std::string_view::npos) return std::nullopt;
    int k = 0, n = 0;
    const auto a = std::from_chars(text.data(), text.data() + slash, k);
    const auto b = std::from_chars(text.data() + slash + 1, text.data() + text.size(), n);
    if (a.ec != std::errc{} || a.ptr != text.data() + slash || b.ec != std::errc{} ||
        b.ptr != text.data() + text.size() || n < 1 || n > 64 || k < 1 || k > n)
        return std::nullopt;
    return std::pair{k, n};
}

// Whether the K-th of N shares takes the list's job at `index` (every N-th, from the K-th): by its place in the whole
// list, whatever is drawn already, so the shares never overlap; and taking turns, the list's models in name order,
// each share gets as many large and small ones as the next.
inline bool batch_part_takes(std::size_t index, int part, int parts) {
    return parts <= 1 || index % static_cast<std::size_t>(parts) == static_cast<std::size_t>(part - 1);
}

// How far from the middle of a sphere of `radius` the camera stands to see all of it, with `margin` (1: touching)
// left over, for a view whose half-angles have these tangents (game::camera_fov's tan_half_x and tan_half_y).
inline float fit_distance(float radius, float tan_half_x, float tan_half_y, float margin = 1.05f) {
    const float t = std::max(std::min(tan_half_x, tan_half_y), 1e-3f);
    const float sin_half = t / std::sqrt(1.0f + t * t);
    return std::max(radius, 1e-3f) * margin / sin_half;
}

// Where the camera looks at a look from: a three-quarter view from in front and a little above, `facing` the
// model's yaw in radians (0: +X). A unit vector from the model's middle toward the camera.
inline glm::vec3 batch_view_direction(float facing) {
    constexpr float kAround = 0.61f; // 35 degrees round from its front
    constexpr float kAbove = 0.26f;  // 15 degrees above
    const float a = facing + kAround;
    return {std::cos(kAbove) * std::cos(a), std::cos(kAbove) * std::sin(a), std::sin(kAbove)};
}

int run_model_batch(const ModelBatchOptions& options, render::RendererChoice& renderer);

} // namespace hailstone::app
