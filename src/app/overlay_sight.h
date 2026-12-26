#pragma once

// Whether a name plate or a chat bubble over a head is in sight of the camera, kept between frames
// (ClientApp::visible_head): a ray against the zone's collision (world_line_of_sight) is cast again only when the
// camera or the head has moved a quarter of a unit, a tenth of a second has passed, or the spawn or the collision
// changed. Name plates use it with a renderer module that does not test them against its scene depth
// (rhi::kDepthTestsPlates, which the Direct3D 12 module does, app/nameplate_module.h); chat bubbles with any renderer.
//
// The rays cast in a frame are capped (OverlaySightBudget): every plate in view was cast in the same frame, so they all
// fell due together (the camera moved a quarter of a unit) and were cast again together, a crowd's worth in one frame
// (5.6 ms in the Temple of Marr with Direct3D 12). Past the cap a plate keeps its last answer until its turn. While the
// camera moves every plate is due every frame, so the turns go by age: the ones cast longest ago first, a new plate
// before any, and the bubbles' in the same order. Each is cast again within (plates / cap) frames.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::app {

struct OverlaySight {
    std::uint64_t incarnation = 0, checked_ms = 0;
    std::uint64_t turn = 0; // OverlaySightBudget's frame it was cast in (0 never)
    std::uint32_t revision = 0;
    glm::vec3 camera{0.0f}, head{0.0f};
    bool visible = false;
};

// Whether `sight` is to be cast again for this spawn (`incarnation`), the collision's `revision`, the clock `time` in
// milliseconds, the camera and the head.
inline bool overlay_sight_due(const OverlaySight& sight, std::uint64_t incarnation, std::uint32_t revision,
                              std::uint64_t time, const glm::vec3& camera, const glm::vec3& head) {
    const auto moved = [](const glm::vec3& a, const glm::vec3& b) {
        const glm::vec3 delta = a - b;
        return glm::dot(delta, delta) > 0.0625f;
    };
    return sight.incarnation != incarnation || sight.revision != revision || time < sight.checked_ms ||
           time - sight.checked_ms >= 100 || moved(sight.camera, camera) || moved(sight.head, head);
}

// The rays a frame may cast (kOverlaySightsPerFrame): begin() at the frame's first plate, take() before each cast with
// the frame the sight was last cast in (0 never). The ages asked for in one frame set who comes first in the next:
// when they were more than the cap, the cap's worth of oldest ones, so the order the plates are walked in does not
// matter.
inline constexpr std::uint32_t kOverlaySightsPerFrame = 24;
class OverlaySightBudget {
public:
    void begin(std::uint32_t rays = kOverlaySightsPerFrame) {
        left_ = rays;
        ++frame_;
        crowded_ = rays > 0 && asked_.size() > rays;
        if (crowded_) {
            const auto last = asked_.begin() + static_cast<std::ptrdiff_t>(rays - 1);
            std::nth_element(asked_.begin(), last, asked_.end());
            newest_ = *last;
            const auto older = std::count_if(asked_.begin(), last, [this](std::uint64_t t) { return t < newest_; });
            newest_left_ = rays - static_cast<std::uint32_t>(older);
        }
        asked_.clear();
    }
    bool take(std::uint64_t turn) {
        const bool turn_come = !crowded_ || turn < newest_ || (turn == newest_ && newest_left_ > 0);
        const bool cast = left_ > 0 && turn_come;
        asked_.push_back(cast ? frame_ : turn);
        if (!cast) return false;
        --left_;
        if (crowded_ && turn == newest_) --newest_left_;
        return true;
    }
    std::uint64_t frame() const { return frame_; }
    std::uint32_t left() const { return left_; }

private:
    std::uint32_t left_ = kOverlaySightsPerFrame;
    std::uint64_t frame_ = 1;
    std::vector<std::uint64_t> asked_; // this frame's due sights, by the frame each was last cast in
    bool crowded_ = false;             // the last frame's were more than its rays: by age
    std::uint64_t newest_ = 0;         // then: the newest age that gets a ray this frame, and how many of that age
    std::uint32_t newest_left_ = 0;
};

// The answer for `sight` this frame: cast again (`cast`, the ray) when it is due and the frame has a ray left;
// else its last answer, none for a spawn it was not cast for.
template <class Cast>
bool overlay_sight(OverlaySight& sight, OverlaySightBudget& budget, std::uint64_t incarnation, std::uint32_t revision,
                   std::uint64_t time, const glm::vec3& camera, const glm::vec3& head, Cast&& cast) {
    if (overlay_sight_due(sight, incarnation, revision, time, camera, head) &&
        budget.take(sight.incarnation == incarnation ? sight.turn : 0))
        sight = {incarnation, time, budget.frame(), revision, camera, head, cast()};
    return sight.incarnation == incarnation && sight.visible;
}

} // namespace hailstone::app
