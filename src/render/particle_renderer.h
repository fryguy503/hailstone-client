#pragma once

// Draws game::ParticleSystem's particles as quads (particle_corners). Textures
// come from the game directory's SpellEffects\, EnvEmitterEffects\ and
// ActorEffects\ (searched in that order). EDD +0x68 picks DESTBLEND ONE
// (additive) over INVSRCALPHA; no particle writes depth (the DLL's render state).
//
// The modern lighting (docs/graphics.md, Particles) draws them its own way: one stream sorted back to front, no depth
// writes, soft where they meet the scene (VkContext::begin_translucent's depth copy, so drawn after it), in the haze,
// and the alpha-blended ones (smoke, dust) lit by the scene's sky, sun or moon and point lights.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "render/gpu.h"
#include "render/particle_build.h"
#include "render/particle_geometry.h"
#include "render/particle_textures.h"
#include "render/vk_context.h"

namespace hailstone { class GameDir; }
namespace hailstone::game { class ParticleSystem; }

namespace hailstone::render {

// The alpha an additive particle that adds light leaves in the modern stream with the calm distance beside SMAA on
// (shaders/particle.frag): the scene behind loses this share, a third of a percent, and the scene's alpha falls off the
// steps of a mark (shaders/far_steady.glsl), so the history does not average the particle into a trail. Not 1/256: in
// the scene's half floats four of those on top of each other bring a full share back onto a step.
inline constexpr float kParticleMarkCover = 1.0f / 300.0f;

class ParticleRenderer {
public:
    static constexpr std::uint32_t kMaxTextures = kMaxParticleTextures; // fewer where the device allows fewer
    static constexpr std::uint32_t kMaxVertices = ParticleStreamBuilder::kMaxVertices;

    // scene=false targets a single-colour preview image, without the scene's motion/reactive attachments or depth copy.
    ParticleRenderer(VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir, bool scene = true);
    virtual ~ParticleRenderer();
    ParticleRenderer(const ParticleRenderer&) = delete;
    ParticleRenderer& operator=(const ParticleRenderer&) = delete;

    // A source tried before the game directory's effect folders: the zone's
    // archives for the WLD particle clouds' textures (GENG00.DDS, CSMOKE.DDS
    // live in <zone>_obj.s3d).
    // With `any_thread` (a reader safe on any thread, such as assets::CharacterLibrary::read_file) it runs in the
    // loader job, so a read waiting on its source (the library's lock, held by the background dresser) never holds
    // up a frame. Otherwise it runs when textures are requested, on the calling thread.
    using TextureReader = std::function<std::optional<std::vector<std::byte>>(const std::string&)>;
    virtual void set_texture_reader(TextureReader reader, bool any_thread = false);
    // Asks for the textures the live emitters need, and puts up those the loader thread has finished (a frame or
    // more later: until then their particles are not drawn); call outside a frame.
    virtual void prepare(const game::ParticleSystem& particles);
    // Queue reads, decoding and mip building for the current emitters. This does no Vulkan work.
    virtual void request_textures(const game::ParticleSystem& particles);
    // Put up completed textures. Call outside a frame.
    virtual void upload_textures();
    // `glow` scales the additive particles' light (the modern lighting's HDR: above 1 they bloom). The emitters
    // whose entry in `hidden` (by emitter index, when given) is non-zero are left out. With `modern` (the frame's
    // modern SceneLighting, its haze and screen set) they are drawn the modern way, after begin_translucent.
    virtual void draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
                      const game::ParticleSystem& particles, float glow = 1.0f,
                      std::span<const std::uint8_t> hidden = {},
                      const SceneLighting* modern = nullptr, bool zone_air = false,
                      const SpellFill& spell_fill = {}, std::span<const NightGlow> glows = {});
    // A loaded texture's colour, its brightest channel 1 (what its additive particles add, on average): the hue of
    // the light they give off (game::particle_lights). No colour until the sprite can draw.
    virtual std::optional<glm::vec3> texture_color(const std::string& name) const;

private:
    void create_pipelines(const std::filesystem::path& shader_dir);
    // Room for `vertices` vertices in `slot`'s buffer, grown if needed; null when it cannot be made.
    ParticleVertex* room(std::uint32_t slot, std::uint32_t vertices);

    // Delegate before allocating, so a failed build runs the renderer's normal cleanup.
    ParticleRenderer(VkContext& vk, const GameDir& game);
    VkContext& vk_;
    bool scene_ = true;
    std::uint32_t max_textures_ = 0; // kMaxTextures, within DeviceCaps::max_sampled_images
    std::vector<Texture> textures_; // by ParticleTextures slot; slot 0: white (no particle draws it now)
    std::uint32_t version_ = 1;
    std::array<std::uint32_t, VkContext::kFramesInFlight> set_version_{};
    std::array<Buffer, VkContext::kFramesInFlight> vertices_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
    std::array<std::uint32_t, VkContext::kFramesInFlight> capacity_{}; // vertices
    std::vector<Buffer> outgrown_; // replaced in draw(), given to VkContext::retire by upload_textures
    bool grow_failed_ = false;     // a grown particle buffer could not be made; said once
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> sets_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipelines_[2]{}; // classic: 1 additive
    VkPipeline modern_pipeline_ = VK_NULL_HANDLE; // premultiplied: both kinds in one sorted stream, no depth write

    // draw()'s stream builder and its runs, kept so their memory is reused frame to frame.
    ParticleStreamBuilder builder_;
    std::vector<ParticleBatch> batches_;

    // The textures asked for, their slots and the thread loading them (shared with the modules' PortableParticles).
    // Last, so its loader stops first.
    ParticleTextures names_;
};

} // namespace hailstone::render
