#include "render/zone_plain_build.h"

#include "render/zone_draw_plan.h"

namespace hailstone::render::zone_plain {

namespace {

bool light_kind(Kind kind) {
    return kind == Kind::Solid || kind == Kind::SolidEqual || kind == Kind::LightOnly;
}

} // namespace

std::string module_name(Kind kind, bool steady) {
    if (kind == Kind::ClassicOpaque) return "classic_zone.frag.spv";
    if (light_kind(kind)) return "plain_zone_light.frag.spv";
    return steady ? "steady_plain_zone.frag.spv" : "plain_zone.frag.spv";
}

bool zone_plain_wanted(bool motion, bool tile_memory, const glm::vec4& weather, const ZonePush& pc) {
    return !motion && !tile_memory && !(weather.x > 0.0f || weather.y > 0.0f || weather.w > 0.0f) &&
           zone_plain_surface(pc);
}

bool zone_classic_wanted(bool motion, bool tile_memory, const ZonePush& pc) {
    return !motion && !tile_memory && zone_plain_surface(pc);
}

VkPipeline Table::pick(Kind kind, bool plain, VkPipeline base) const {
    if (!plain) return base;
    const VkPipeline pipeline = at[static_cast<unsigned>(kind)];
    return pipeline ? pipeline : base;
}

void Table::take(std::vector<VkPipeline>& into) {
    for (VkPipeline& pipeline : at) {
        if (pipeline) into.push_back(pipeline);
        pipeline = VK_NULL_HANDLE;
    }
}

} // namespace hailstone::render::zone_plain
