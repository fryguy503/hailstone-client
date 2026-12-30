#pragma once

// The zone shader's plain-surface builds (render/zone_renderer.cpp): the opaque pipelines' builds of zone.frag with
// the plain surfaces fixed on (HAILSTONE_ZONE_PLAIN), one module per kind. Built beside the base pipelines when there
// is no scene motion or tile memory; a module that was not built leaves its kind on the base.

#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "render/gpu.h"

namespace hailstone::render {

struct ZonePush;

namespace zone_plain {

enum class Kind : unsigned {
    Opaque,
    Equal,
    Solid,
    SolidEqual,
    LightRead,
    LightOnly,
    ClassicOpaque
};

// steady_plain_zone.frag.spv for Opaque, Equal and LightRead with steady; plain_zone_light.frag.spv for Solid,
// SolidEqual and LightOnly, also with steady; classic_zone.frag.spv for ClassicOpaque; plain_zone.frag.spv otherwise.
std::string module_name(Kind kind, bool steady);
// Whether the plain surfaces' build is wanted: no scene motion or tile memory, no weather, and a draw whose push
// constants are zone_plain_surface's.
bool zone_plain_wanted(bool motion, bool tile_memory, const glm::vec4& weather, const ZonePush& pc);
// Whether the Classic plain surfaces' build is wanted: no scene motion or tile memory, and a draw whose push constants
// are zone_plain_surface's. Classic has no weather.
bool zone_classic_wanted(bool motion, bool tile_memory, const ZonePush& pc);

// The pipelines made for the kinds that have a module; null elsewhere. pick: plain and a pipeline there -> that
// pipeline, else base. take: moves the non-null pipelines into the vector and leaves the table empty.
struct Table {
    VkPipeline at[7]{};
    VkPipeline pick(Kind kind, bool plain, VkPipeline base) const;
    void take(std::vector<VkPipeline>& into);
};

} // namespace zone_plain
} // namespace hailstone::render
