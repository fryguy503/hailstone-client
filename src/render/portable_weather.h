#pragma once

#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "game/precipitation.h"
#include "render/precipitation_style.h"
#include "render/rain_bodies.h"
#include "render/rhi.h"

namespace hailstone::render {

class Renderer;

// The game's precipitation field expanded into textured, depth-tested quads for the renderer modules.
class PortableWeather {
public:
    explicit PortableWeather(Renderer& renderer);
    ~PortableWeather();
    PortableWeather(const PortableWeather&) = delete;
    PortableWeather& operator=(const PortableWeather&) = delete;

    // Called at load time. append reads no files, and retires the previous frame's vertex buffer.
    void load_textures(const GameDir& game, const game::PrecipitationDefinitions& defs);
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj,
                const glm::vec3& camera, const glm::vec3& forward, float pixel,
                const game::PrecipitationField& field, float light = 1.0f,
                const PrecipitationStyle& style = kClassicPrecipitation,
                const RainBodies* bodies = nullptr);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
