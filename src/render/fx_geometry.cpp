#include "render/fx_geometry.h"

#include <cmath>

#include "assets/zone_fires.h"

namespace hailstone::render {

void add_fire_sources(const assets::ZoneFire& fire, std::vector<FireSource>& out) {
    FireSource s;
    s.base = fire.base;
    s.width = fire.width;
    s.height = fire.height;
    s.seed = std::fmod(std::abs(fire.base.x * 0.137f + fire.base.y * 0.311f + fire.base.z * 0.071f), 97.0f);
    switch (fire.hue) {
    case assets::FlameHue::Blue: s.tint = {0.12f, 0.4f, 1.8f}; s.recolor = 1.0f; break;
    case assets::FlameHue::Green: s.tint = {0.45f, 1.5f, 0.35f}; s.recolor = 1.0f; break;
    case assets::FlameHue::Violet: s.tint = {1.1f, 0.35f, 1.5f}; s.recolor = 1.0f; break;
    case assets::FlameHue::Red: s.tint = {1.6f, 0.25f, 0.12f}; s.recolor = 0.6f; break;
    default: break;
    }
    if (!(fire.width >= 2.0f && fire.width > fire.height * 0.5f)) {
        out.push_back(s);
        return;
    }
    // Three tongues round the middle one, turned by the seed, each its own turbulence.
    FireSource middle = s;
    middle.width = fire.width * 0.6f;
    out.push_back(middle);
    for (int i = 0; i < 3; ++i) {
        float a = s.seed * 2.4f + static_cast<float>(i) * 2.0944f;
        FireSource t = s;
        t.base += glm::vec3(std::cos(a), std::sin(a), 0.0f) * (fire.width * 0.22f);
        t.width = fire.width * 0.38f;
        t.height = fire.height * (0.55f + 0.1f * static_cast<float>(i));
        t.seed = s.seed + 11.3f * static_cast<float>(i + 1);
        t.intensity = 0.8f;
        out.push_back(t);
    }
}

} // namespace hailstone::render
