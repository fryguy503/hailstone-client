#pragma once

#include <memory>
#include <optional>
#include <vector>

#include <glm/glm.hpp>

#include "render/rhi.h"

namespace hailstone::game { struct SceneLight; }
namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

class Renderer;
enum class ScenePass { Classic, Lit, Shadow, Reflection };
struct FlyCamera;

// Convert the client's reverse depth projection to the RHI clip volume.
glm::mat4 scene_projection(const FlyCamera& camera, int width, int height, float far_plane);

// Immutable zone geometry, grouped into material batches and culled on the host.
// All module backends receive the same vertices, textures and draw order.
class PortableZone {
public:
    PortableZone(Renderer& renderer, const assets::Zone& zone);
    ~PortableZone();
    PortableZone(const PortableZone&) = delete;
    PortableZone& operator=(const PortableZone&) = delete;
    void set_scene_light(const game::SceneLight& light);
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& view_projection, const glm::vec3& eye,
                std::uint64_t time_ms, ScenePass pass = ScenePass::Classic);
    std::optional<float> water_height(const glm::mat4& view_projection, const glm::vec3& eye) const;

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

} // namespace hailstone::render
