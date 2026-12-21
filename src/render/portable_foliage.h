#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"
#include "render/rhi.h"

namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

class Renderer;

// The zone's radial flora and Hailstone's lawn, expanded into static meshes on the
// growth thread. Both the renderer and the zone must outlive this object.
class PortableFoliage {
public:
    PortableFoliage(Renderer& renderer, const assets::Zone& zone);
    ~PortableFoliage();
    PortableFoliage(const PortableFoliage&) = delete;
    PortableFoliage& operator=(const PortableFoliage&) = delete;

    void set_reach(float units);
    void set_density(float share);
    void set_meadow(bool enabled);
    void set_distant(bool show);
    using CoverTest = std::function<bool(const glm::vec3&)>;
    using CoverSource = std::function<CoverTest(glm::vec2, glm::vec2)>;
    void set_cover(CoverSource source);
    void regrow(glm::vec2 lo, glm::vec2 hi);

    // For offline still captures only. Waits for the camera's tiles and uploads
    // the visible meshes before the first frame, independent of frame timing.
    void prewarm(const glm::mat4& view_projection, const glm::vec3& camera);

    // Once per frame. Returns the number of plants and lawn patches in visible tiles.
    std::uint32_t append(std::vector<rhi::Draw>& draws, const glm::mat4& view_projection, const glm::vec3& camera);
    // One world-space box per draw emitted by the last append, valid until the next append.
    std::span<const Box> draw_bounds() const;
    void wait_idle(); // Tests only. The next append takes the completed jobs.

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

} // namespace hailstone::render
