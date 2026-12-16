#pragma once

#include <filesystem>
#include <span>
#include <glm/vec4.hpp>

namespace hailstone::render {
class VkContext;

// Test-only readback from visibility_probe.comp. First two entries sample
// irradiance on either side of the ceiling. Later ones test meshlet bounds.
struct VisibilitySample {
    glm::vec4 sphere{}, irradiance{}, moments{}, pq{}, scrgb{};
};
static_assert(sizeof(VisibilitySample) == 80);

void probe_visibility(VkContext& vk, const std::filesystem::path& shaders, std::span<VisibilitySample> samples);
} // namespace hailstone::render
