#pragma once

#include <cstdint>
#include <string_view>

namespace hailstone::render {

// The tone curve (shaders/post.frag). Soft keeps display values to 0.8 as they are and rolls the rest off towards
// white (shaders/classic_light.glsl soft_highlights): the smooth classic lighting's (LightingMode::SmoothClassic).
enum class Tonemap : std::uint8_t { None, AgX, Aces, Soft };

// Parses display.tonemap's values (none, agx, aces, soft); unknown names give None.
Tonemap parse_tonemap(std::string_view name);

// The light multiplier for an outdoor zone at a sky hour: the sky light level
// (assets::sky_light_level, 0 night .. 1 day) lifted to a floor of 0.3, because
// zones are drawn full-bright here rather than lit (docs/unknowns.md).
float outdoor_brightness(float hour);

} // namespace hailstone::render
