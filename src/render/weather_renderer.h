#pragma once

// How the weather (game/weather.h) looks: the precipitation manager's drops, flakes and splashes
// (game/precipitation.h) as the original's CRender draws them (0x1007fd10: its definitions' textures, sizes,
// animation frames and orientations, the sky's colours; shaders/precipitation.vert), and for the modern lighting
// the world's response, WeatherLook: wet ground that dries afterwards, puddles in its low spots ringed by the drops,
// snow lying on the level surfaces of the ground and what stands on it, the characters' wet sheen, the storm's
// darker light and the lightning's flash. WeatherLook is not the original's look; docs/graphics.md, "Weather".

#include <array>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "game/precipitation.h"
#include "render/gpu.h"
#include "render/precipitation_style.h"
#include "render/rain_bodies.h"
#include "render/vk_context.h"
#include "render/weather_look.h"

namespace hailstone { class GameDir; }

namespace hailstone::render {

class WeatherRenderer {
public:
    static constexpr std::uint32_t kMaxDrops = game::PrecipitationField::kParticles;
    static constexpr std::uint32_t kMaxTextures = 16;
    // The original draws a particle only beyond 2.5 units in front of the camera (0x1007fd10).
    static constexpr float kNearest = 2.5f;

    WeatherRenderer(VkContext& vk, const std::filesystem::path& shader_dir);
    virtual ~WeatherRenderer();
    WeatherRenderer(const WeatherRenderer&) = delete;
    WeatherRenderer& operator=(const WeatherRenderer&) = delete;

    // The definitions' textures (Resources/Precipitation/<File>.dds); call outside a frame.
    virtual void load_textures(const GameDir& game, const game::PrecipitationDefinitions& defs);

    // The field's falling and splashing particles, depth tested against the scene with no depth write. `forward`
    // is the camera's direction, `pixel` the world size of a pixel one unit in front of it (the drops are at least
    // a pixel wide, as the original's), `light` scales the sky's colours (1: as they are), `style` the streaks'
    // length and width, `bodies` the characters the falling drops end at (null: none).
    virtual void draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera,
                      const glm::vec3& forward, float pixel, const game::PrecipitationField& field, float light = 1.0f,
                      const PrecipitationStyle& style = kClassicPrecipitation, const RainBodies* bodies = nullptr);

private:
    std::uint32_t texture_slot(const std::string& file) const;

    // Delegate before allocating, so a failed build runs the renderer's normal cleanup.
    explicit WeatherRenderer(VkContext& vk);
    VkContext& vk_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    std::vector<Texture> textures_; // slot 0: white
    std::unordered_map<std::string, std::uint32_t> slots_; // lower-case file -> slot
    // One particle, per instance.
    struct GpuDrop {
        glm::vec4 position; // xyz, w: the orientation (0 facing the camera, 1 upright, 2 flat)
        glm::vec4 size;     // x width, y height
        glm::vec4 uv;       // the animation frame's u0, v0, u1, v1
        glm::vec4 color;    // linear rgb, a
    };
    // draw's: the drops by texture, kept from frame to frame (their room reused, not allocated each frame).
    std::array<std::vector<GpuDrop>, kMaxTextures> groups_;
    std::array<Buffer, VkContext::kFramesInFlight> instances_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
};

} // namespace hailstone::render
