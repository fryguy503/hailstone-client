#pragma once

// The modern lighting's fire (docs/graphics.md, "Fire"): every flame the zone burns (torches, sconces, lanterns,
// braziers, campfires, candles) drawn as a procedural flame in place of the original's animated texture or particle
// cloud. Not the original's look: the flame is noise rising through a teardrop, hot white-yellow at its core and deep
// red at its edges, bright enough to bloom, with embers drifting up from it. Each flame stands on a quad that turns
// about the vertical to face the camera; it fades where it meets the scene (VkContext::begin_translucent's depth copy,
// so it is drawn after that) and with the haze.

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "assets/zone_fires.h"
#include "render/fx_geometry.h"
#include "render/gpu.h"
#include "render/vk_context.h"

namespace hailstone::render {

struct SceneLighting;

class FireRenderer {
public:
    static constexpr std::uint32_t kMaxFires = kMaxFireSources;

    FireRenderer(VkContext& vk, const std::filesystem::path& shader_dir);
    virtual ~FireRenderer();
    FireRenderer(const FireRenderer&) = delete;
    FireRenderer& operator=(const FireRenderer&) = delete;

    // The flames within `range` of `camera`, after VkContext::begin_translucent. `lighting` gives the haze and the
    // depth copy's terms (set_haze, set_screen); `glow` scales the light (kParticleGlow's role).
    virtual void draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
                      std::span<const FireSource> fires, const SceneLighting& lighting, float range = 1500.0f,
                      float glow = 1.0f);
    // The same flames in the water's reflection at `height`, inside ZoneRenderer::prepare_reflection's pass (its
    // MirrorDraw): `view_proj` the mirrored view, `camera` the eye (mirrored here). Those wholly under the water are
    // left out and fire.frag cuts the rest at its surface; nothing fades them against the scene (the reflection has no
    // depth copy). Hailstone's: the original's water reflects nothing.
    virtual void draw_reflection(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera,
                                 double seconds, std::span<const FireSource> fires, const SceneLighting& lighting,
                                 float height, float range = 1500.0f, float glow = 1.0f);

private:
    void create_pipeline(const std::filesystem::path& shader_dir);
    // The flames `fires` that draw() (or with `mirror`, draw_reflection) shows, written at the frame's part of the
    // instance buffer; returns how many.
    std::uint32_t write_instances(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera,
                                  std::span<const FireSource> fires, float range, const float* mirror);

    VkContext& vk_;
    // Each frame's instances: draw()'s first, draw_reflection()'s after kMaxFires.
    std::array<Buffer, VkContext::kFramesInFlight> instances_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline mirror_pipeline_ = VK_NULL_HANDLE; // with SceneOptions' reflections: the water mirror's target
};

} // namespace hailstone::render
