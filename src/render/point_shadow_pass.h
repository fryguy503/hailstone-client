#pragma once

// The zone lights' shadow cubes in a frame (render/point_shadows.h), for the client and the viewer: plan before the
// renderers take the frame's lighting, draw after the characters are posed and before the scene.

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "render/point_shadows.h"
#include "render/vk_context.h"

namespace hailstone::assets { struct PointLight; }

namespace hailstone::render {

class ActorRenderer;
class ObjectRenderer;
class ZoneRenderer;
struct SceneLighting;

// Matches `shadows` to the point shadow map (its slot count, a new map empty): before PointShadows::set_dynamic,
// whose moving lights a resize would drop. plan_point_shadows does it too.
void sync_point_shadows(PointShadows& shadows, const VkContext& vk);

// After PointShadows::update and posing, mark live those slots with characters or placed objects in reach. With the
// zone's shadow clock (`texture_ms`, ZoneRenderer::shadow_texture_ms) the characters a slot's cache hides from its
// light (PointShadows::occluder) do not count: a slot left with none reads its cache, which is what its live cube
// would hold.
void apply_point_shadows(PointShadows& shadows, const VkContext& vk, std::span<const assets::PointLight> lights,
                         const glm::vec3& camera, const ActorRenderer* actors, SceneLighting& lighting,
                         const ObjectRenderer* objects = nullptr,
                         std::optional<std::uint64_t> texture_ms = std::nullopt);

// Pick slots and apply in one step for the viewer. Returns the slot whose cube is under way, as PointShadows::update
// does for the client; draw_point_shadows draws its faces.
std::vector<std::uint32_t> plan_point_shadows(PointShadows& shadows, const VkContext& vk,
                                              std::span<const assets::PointLight> lights, const glm::vec3& camera,
                                              float dt, const ActorRenderer* actors, SceneLighting& lighting,
                                              const ObjectRenderer* objects = nullptr);

// Draws the cached cubes' faces under way (PointShadows::next_cube_faces: at most a couple a frame, so a new lamp or
// a refreshed one takes three frames), then into each live slot's cube its cache, the characters (`actors` posed this
// frame) and the placed objects (`objects` prepared this frame), and into each moving light's cube
// (PointShadows::set_dynamic, before plan_point_shadows) the zone, the objects and the characters round it.
// Outside `view_proj` (the image's own, point_shadow_in_view), skip moving lights and live overlays: no pixel reads
// them. The zone's caches still build and refresh. Without a view all are drawn. Characters the cache hides from its
// light are left out.
// Each frame one built cache without an occluder is read back (VkContext::read_point_shadow) and the read of an
// earlier frame, once done, becomes its occluder. Outside the scene's rendering.
void draw_point_shadows(VkContext& vk, const FrameInfo& frame, PointShadows& shadows,
                        std::span<const assets::PointLight> lights, std::span<const std::uint32_t> builds,
                        ZoneRenderer& zone, ActorRenderer* actors, ObjectRenderer* objects = nullptr,
                        const std::optional<glm::mat4>& view_proj = std::nullopt);

} // namespace hailstone::render
