#pragma once

#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "render/rhi.h"

namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

class Renderer;
struct HorizonSkyline;

// Distant land, tree cards and skyline, prepared off the render thread.
// The source zone and renderer must outlive this object.
class PortableHorizon {
public:
    PortableHorizon(Renderer& renderer, const assets::Zone& zone, bool trees = true);
    ~PortableHorizon();
    PortableHorizon(const PortableHorizon&) = delete;
    PortableHorizon& operator=(const PortableHorizon&) = delete;

    void append(std::vector<rhi::Draw>& draws, const glm::mat4& view_projection, const glm::vec3& eye,
                float haze_length = 1750.0f, float storm = 0.0f);
    void wait_idle(); // Offline captures and tests only.
    const HorizonSkyline* skyline() const; // Available after append collects the growth job.

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

} // namespace hailstone::render
