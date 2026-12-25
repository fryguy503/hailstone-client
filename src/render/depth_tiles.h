#pragma once

// Characters hidden behind the zone (docs/graphics.md, "Hidden characters"). While the view stands still the zone's
// depth cannot change, so it is read back once, as the farthest depth of each tile, and the processor tests each
// character's box of the very frame it draws against it. When anything the depth depends on changes, the tiles are
// dropped in that same frame. No GPU objects here: the reading back is render/depth_tiles_pass.h.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"

namespace hailstone::render {

// HAILSTONE_HIDDEN_ACTORS (for developers): "0" tests nothing; "count" tests and counts, but draws them all; "check"
// also draws the hidden ones first inside an occlusion query and logs an error when one of their samples passes.
enum class HiddenActors : std::uint8_t { Off, On, Count, Check };
HiddenActors hidden_actors_named(const char* value); // null, or not one of the above: On
HiddenActors hidden_actors();

// The developer check needs occlusion queries. Without them keep the counts and draw every actor.
constexpr HiddenActors hidden_actor_mode(HiddenActors requested, bool queries) {
    return requested == HiddenActors::Check && !queries ? HiddenActors::Count : requested;
}

// The farthest depth (reverse Z: the least) of each kTile x kTile pixels of a frame, and of kTile x kTile of those.
class DepthTiles {
public:
    static constexpr std::uint32_t kTile = 8;
    static std::uint32_t across(std::uint32_t pixels) { return (pixels + kTile - 1) / kTile; }
    static std::size_t count(std::uint32_t width, std::uint32_t height) {
        return std::size_t{across(width)} * across(height);
    }

    // Takes the tiles (count(width, height) of them, by rows) of a frame drawn with `view_proj`.
    void fill(std::uint32_t width, std::uint32_t height, const glm::mat4& view_proj, std::span<const float> tiles);
    // Something that moves within `box` is in the depth: the tiles it can have changed, or can yet change, hide
    // nothing from now on. A tile whose every pixel is nearer than the box keeps its depth. Before finish.
    void forget(const Box& box);
    // Makes the coarse level hides reads.
    void finish();

    // Whether nothing drawn within `box` can pass the depth test anywhere. False where that is not certain: a box
    // that reaches the near plane, or lies outside the view.
    bool hides(const Box& box) const;
    const glm::mat4& view_proj() const { return view_proj_; }
    std::span<const float> tiles() const { return fine_; }

private:
    enum class Where : std::uint8_t { Outside, Inside, Unbounded };
    struct Area {
        Where where = Where::Unbounded;
        glm::uvec2 first{0}, last{0}; // the tiles it touches, one pixel wider
        float nearest = 0.0f;         // its nearest depth
    };
    Area area(const Box& box) const;

    std::uint32_t width_ = 0, height_ = 0;
    glm::mat4 view_proj_{1.0f};
    std::vector<float> fine_, coarse_;
};

// All that the zone's depth depends on besides its moving parts (DepthTiles::forget).
struct StillView {
    glm::mat4 view_proj{1.0f};
    glm::vec3 eye{0.0f};
    float lod_scale = 1.0f;
    std::uint32_t width = 0, height = 0;
    bool distant = false, hide_flames = false;
    std::uint64_t changes = 0; // counts every change of a texture or of a block's level of detail
    bool operator==(const StillView&) const = default;
};

// When the tiles are read back, and for how long they hold.
class StillDepth {
public:
    static constexpr std::uint64_t kStillFrames = 4;    // the view has stood still for so many before a capture
    static constexpr std::size_t kLeastDraws = 400;     // fewer character draws are not worth one
    static constexpr double kLeastSeconds = 0.25;       // between two captures
    enum class Step : std::uint8_t { None, Capture, Collect };

    // `delay`: a capture can be read back so many frames after its own.
    explicit StillDepth(std::uint64_t delay) : delay_(delay) {}
    // Once a frame, before the characters are drawn: `frame` counts them (from 1), `draws` the characters' last
    // frame. A view that changed, `movable` (it may change without the rest showing it) or a frame left out drops the
    // tiles. Capture: record it in this frame. Collect: read the capture back now, then call collected.
    Step next(const StillView& view, bool movable, std::uint64_t frame, double seconds, std::size_t draws);
    void collected(bool good);
    void drop();
    // The frame of the capture under way (0: none).
    std::uint64_t pending() const { return pending_; }
    // Whether the tiles hold in `frame`, the last one `next` was called for.
    bool holds(std::uint64_t frame) const { return holds_ && frame == frame_; }

private:
    std::uint64_t delay_;
    StillView view_;
    std::uint64_t frame_ = 0, still_since_ = 0, pending_ = 0;
    double captured_at_ = -kLeastSeconds;
    bool holds_ = false;
};

} // namespace hailstone::render
