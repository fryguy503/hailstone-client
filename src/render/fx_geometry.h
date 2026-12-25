#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::assets { struct ZoneFire; }

namespace hailstone::render {

inline constexpr std::uint32_t kMaxFireSources = 4096;
inline constexpr std::uint32_t kMaxSpellFxPieces = 8192;

// One flame: where it stands and how big it is, in world units.
struct FireSource {
    glm::vec3 base{0.0f};   // the middle of its foot
    float height = 4.0f;    // from its foot to the tips of its tongues
    float width = 2.0f;     // across its foot
    float seed = 0.0f;      // its own turbulence (any number; fires near each other differ)
    float intensity = 1.0f; // its brightness, 1 a torch's
    glm::vec3 tint{1.0f};   // a magic flame's hue (blue, green...): its brightness in this colour
    float recolor = 0.0f;   // how far the tint takes it: 0 ordinary fire, 1 wholly the tint
};

// The fire pass's choice (render/fire_renderer.h): a flame within `range` of `eye` and not wholly behind it in
// `view_proj` (its quad reaches at most 1.8 heights and its width out from its foot).
bool fire_in_view(const FireSource& f, const glm::mat4& view_proj, const glm::vec3& eye, float range);
inline bool any_fire_in_view(std::span<const FireSource> fires, const glm::mat4& view_proj, const glm::vec3& eye,
                             float range) {
    return std::ranges::any_of(fires, [&](const FireSource& f) { return fire_in_view(f, view_proj, eye, range); });
}
// The water's reflection at `height` (ZoneRenderer::prepare_reflection) takes a flame whose quad (fire.vert's, up to
// 1.7 heights) reaches above the water; fire.frag cuts what lies under it.
inline bool fire_reflected(const FireSource& f, float height) { return f.base.z + f.height * 1.7f > height; }

// A zone's fire (assets/zone_fires.h) as flames, appended to `out`: its hue's tint, a seed from where it stands. A
// wide fire (a campfire, a brazier) burns as a middle flame with smaller tongues round it rather than one broad one.
void add_fire_sources(const assets::ZoneFire& fire, std::vector<FireSource>& out);

// One piece to draw, in world units.
struct SpellFxPiece {
    enum class Kind : std::uint8_t { Orb, Trail, Spark, Burst, Ring, Beam };
    Kind kind = Kind::Orb;
    std::uint8_t element = 0; // game::SpellElement
    glm::vec3 a{0.0f};        // the point (a segment's head)
    float radius_a = 1.0f;
    glm::vec3 b{0.0f};        // a segment's tail
    float radius_b = 1.0f;
    float age = 0.0f;         // a burst's, ring's or fizzle's progress, 0..1
    float seed = 0.0f;
    float intensity = 1.0f;
    float phase = 0.0f;       // an orb's: 0 flying, 1 waiting at its target, 2 fizzling
};

} // namespace hailstone::render
