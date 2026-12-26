#pragma once

// The modern look's rain round the characters (docs/graphics.md, "Weather"; not the original's look). The drops land
// on the zone alone, so they would fall through a character, and a streak drawn across its body shows for a frame or
// two: it reads as a sparkle. A drop ends at the top of the character it meets, one seen in front of a character is faint,
// and one close to the camera, where a streak is a wide bright bar, fades out. Both renderers use these.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::render {

// A character as an upright cylinder.
struct RainBody {
    glm::vec3 foot{0.0f};
    float top = 0.0f; // world z
    float radius = 0.0f;
};

class RainBodies {
public:
    static constexpr std::size_t kMost = 32;  // the nearest ones
    static constexpr float kReach = 80.0f;    // further off a drop over a character is a pixel wide

    // Starts a frame's list; `add` leaves out what is too far, malformed or too much.
    void begin(const glm::vec3& camera) {
        camera_ = camera;
        bodies_.clear();
    }
    void add(const RainBody& body) {
        const glm::vec3 d = body.foot - camera_;
        if (!(body.radius > 0.0f) || !(body.top > body.foot.z) || !(glm::dot(d, d) <= kReach * kReach)) return;
        bodies_.push_back(body);
    }
    void finish() {
        if (bodies_.size() > kMost) {
            const auto distance = [this](const RainBody& b) {
                const glm::vec3 d = b.foot - camera_;
                return glm::dot(d, d);
            };
            std::nth_element(bodies_.begin(), bodies_.begin() + kMost, bodies_.end(),
                             [&](const RainBody& a, const RainBody& b) { return distance(a) < distance(b); });
            bodies_.resize(kMost);
        }
        lo_ = glm::vec2(std::numeric_limits<float>::max());
        hi_ = glm::vec2(std::numeric_limits<float>::lowest());
        far2_ = 0.0f;
        for (const auto& b : bodies_) {
            const glm::vec2 d = glm::vec2(b.foot) - glm::vec2(camera_);
            far2_ = std::max(far2_, glm::dot(d, d));
            lo_ = glm::min(lo_, glm::vec2(b.foot) - b.radius);
            hi_ = glm::max(hi_, glm::vec2(b.foot) + b.radius);
        }
    }
    std::span<const RainBody> bodies() const { return bodies_; }

    // What is left of a drop drawn from `bottom` up `height`: its bottom at the top of the character it has reached.
    // False: none of it.
    bool clip(glm::vec3& bottom, float& height) const {
        if (bottom.x < lo_.x || bottom.y < lo_.y || bottom.x > hi_.x || bottom.y > hi_.y) return true;
        for (const auto& b : bodies_) {
            const glm::vec2 d = glm::vec2(bottom) - glm::vec2(b.foot);
            if (glm::dot(d, d) > b.radius * b.radius || bottom.z >= b.top || bottom.z + height <= b.foot.z) continue;
            const float above = bottom.z + height - b.top;
            if (above <= 0.0f) return false;
            bottom.z = b.top;
            height = above;
        }
        return true;
    }

    // How much of a drop drawn from `bottom` up `height` shows: kInFront of it where the camera sees it before a
    // character, all of it past the character's sides, head and feet.
    static constexpr float kInFront = 0.15f;
    float in_front(const glm::vec3& bottom, float height) const {
        const glm::vec2 d = glm::vec2(bottom) - glm::vec2(camera_);
        const float drop2 = glm::dot(d, d);
        if (bodies_.empty() || !(drop2 > 1e-4f) || drop2 >= far2_) return 1.0f;
        float shown = 1.0f;
        for (const auto& b : bodies_) {
            const glm::vec2 e = glm::vec2(b.foot) - glm::vec2(camera_);
            const float along = glm::dot(e, d); // over drop2: how many times as far off as the drop the character is
            if (along <= drop2) continue;
            const float side = e.x * d.y - e.y * d.x, wide = 1.4f * b.radius; // side: times the drop's distance
            if (side * side >= wide * wide * drop2) continue;
            const float times = along / drop2;
            if (camera_.z + (bottom.z - camera_.z) * times >= b.top ||
                camera_.z + (bottom.z + height - camera_.z) * times <= b.foot.z) continue;
            const float edge = glm::smoothstep(b.radius, wide, std::sqrt(side * side / drop2));
            shown = std::min(shown, glm::mix(kInFront, 1.0f, edge));
        }
        return shown;
    }

private:
    glm::vec3 camera_{0.0f};
    std::vector<RainBody> bodies_;
    glm::vec2 lo_{std::numeric_limits<float>::max()}, hi_{std::numeric_limits<float>::lowest()};
    float far2_ = 0.0f; // the furthest character's distance, squared
};

// How much of a drop shows at `depth` in front of the camera: nothing up to `from`, all of it past `to` (0: always).
inline float near_drop_fade(float depth, float from, float to) {
    return to > from ? glm::smoothstep(from, to, depth) : 1.0f;
}

} // namespace hailstone::render
