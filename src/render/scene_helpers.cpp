#include "render/scene_helpers.h"

#include "assets/sky.h"

namespace hailstone::render {

Tonemap parse_tonemap(std::string_view name) {
    if (name == "agx") return Tonemap::AgX;
    if (name == "aces") return Tonemap::Aces;
    if (name == "soft") return Tonemap::Soft;
    return Tonemap::None;
}

float outdoor_brightness(float hour) {
    return 0.3f + 0.7f * assets::sky_light_level(assets::sky_level(hour));
}

} // namespace hailstone::render
