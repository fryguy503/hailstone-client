#pragma once

// The character shaders' constants (shaders/actor_view.glsl), split by how often they change: what changes from draw
// to draw is pushed (ActorPush, 32 bytes, which AMD's GPUs keep in registers), and what a whole view's draws share
// (its view-projection, fog and camera) is one record of a per-frame table (ActorView), bound once per view at its
// record's offset (render::ActorRenderer::bind_view).

#include <cstddef>
#include <cstdint>

#include <glm/glm.hpp>

namespace hailstone::render {

// The push block. In the point shadows `tint` carries the cube face.
struct ActorPush {
    // The colour texture's slot; in the colour pass the high 16 bits carry a texture pack's roughness map slot.
    std::uint32_t texture = 0;
    std::uint32_t bone_offset = 0; // the instance's first bone in the frame's bone buffer
    std::uint32_t tint = 0;        // 0xAARRGGBB; high byte 0 = none
    // SkinMeshLuclin's second texture, 0xffffffff = none. In the colour pass the high 16 bits carry a texture pack's
    // normal map slot (0 = none; 0xffff in the low bits = no second texture).
    std::uint32_t texture2 = 0;
    // x: alpha_ref; y: opacity; z: actor_surface_token (surface index and material flags); w: actor_part_flags, bit 0
    // the part takes the view's fog range (ActorView::fog.xy, else fog.zw), bit 1 an armour piece.
    glm::vec4 material{0.0f};
};
static_assert(sizeof(ActorPush) == 32);
static_assert(offsetof(ActorPush, bone_offset) == 4);
static_assert(offsetof(ActorPush, tint) == 8);
static_assert(offsetof(ActorPush, texture2) == 12);
static_assert(offsetof(ActorPush, material) == 16);

// One view's record (std140). What each pass puts in it is what it pushed before: the scene the fog colour (a: the
// exp2 fog's density) and the camera; the mirror its daylight and height in fog_color; the point shadows the light and
// its radius in fog_color, kPointShadowFaceScale and kPointShadowNear in camera_pos.xy; the silhouette its colour.
struct ActorView {
    glm::mat4 view_proj{1.0f};
    glm::vec4 fog_color{0.0f};
    glm::vec4 fog{0.0f}; // the view's fog start and end, then kNoFogStart and kNoFogEnd (the parts drawn without fog)
    glm::vec4 camera_pos{0.0f};
};
static_assert(sizeof(ActorView) == 112);
static_assert(offsetof(ActorView, fog_color) == 64);
static_assert(offsetof(ActorView, fog) == 80);
static_assert(offsetof(ActorView, camera_pos) == 96);

// A record's place in the table: the largest minUniformBufferOffsetAlignment Vulkan allows, so a dynamic offset of any
// multiple is valid on every device.
inline constexpr std::uint32_t kActorViewStride = 256;
static_assert(sizeof(ActorView) <= kActorViewStride);
// Records a frame: the scene's views (opaque, translucent, the silhouette, the model viewer's), 4 sun cascades, a view
// per light shadow (its six faces share it, render::kMaxPointShadows of them) and the reflection, with room to spare.
inline constexpr std::uint32_t kMaxActorViews = 128;

} // namespace hailstone::render
