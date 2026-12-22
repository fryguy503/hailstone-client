#pragma once

#include <memory>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "render/rhi.h"

namespace hailstone { class GameDir; }
namespace hailstone::assets { struct Sky; }

namespace hailstone::render {
class Renderer;

// Classic sky.s3d layers, with the zone's weather.ini patches when given a game folder.
class PortableSky {
public:
    PortableSky(Renderer& renderer, const assets::Sky& sky, const GameDir* game = nullptr, std::string_view zone = {});
    ~PortableSky();
    PortableSky(const PortableSky&) = delete;
    PortableSky& operator=(const PortableSky&) = delete;

    void set_time_scale(float scale);
    int sky_index() const;

    // Before the scene. The sky stays at the far plane and follows only the view's rotation.
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& projection, const glm::mat4& view,
                float hour, double seconds, float storm = 0.0f, bool modern = false);

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

} // namespace hailstone::render
