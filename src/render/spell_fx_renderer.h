#pragma once

// The modern lighting's spell bolts and comets (game/spell_projectiles.h, docs/graphics.md "Spell bolts and
// comets"), drawn as procedural light: orbs, trails, sparks, bursts, shockwaves and lightning, each shaded by its
// element (shaders/spell_fx.frag). Added to the scene past 1 so it blooms; it fades where it meets the scene
// (VkContext::begin_translucent's depth copy, so it is drawn after that) and with the haze, as the fire does.

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>

#include <glm/glm.hpp>

#include "render/fx_geometry.h"
#include "render/gpu.h"
#include "render/vk_context.h"

namespace hailstone::render {

struct SceneLighting;

class SpellFxRenderer {
public:
    static constexpr std::uint32_t kMaxPieces = kMaxSpellFxPieces;

    SpellFxRenderer(VkContext& vk, const std::filesystem::path& shader_dir);
    virtual ~SpellFxRenderer();
    SpellFxRenderer(const SpellFxRenderer&) = delete;
    SpellFxRenderer& operator=(const SpellFxRenderer&) = delete;

    // After VkContext::begin_translucent; `lighting` gives the haze and the depth copy's terms, `glow` scales the
    // light (kParticleGlow's role).
    virtual void draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
                      std::span<const SpellFxPiece> pieces, const SceneLighting& lighting, float glow = 1.0f);

private:
    void create_pipeline(const std::filesystem::path& shader_dir);

    VkContext& vk_;
    std::array<Buffer, VkContext::kFramesInFlight> instances_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace hailstone::render
