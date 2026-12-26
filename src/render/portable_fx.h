#pragma once

#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/rhi.h"

namespace hailstone::render {

struct FireSource;
struct SpellFxPiece;
class Renderer;

// The two procedural additive passes of the HDR scene. Each builds one batch and
// retains its own vertex buffer until the next frame. Simulation stays with the caller.
class PortableFx {
public:
    explicit PortableFx(Renderer& renderer);
    ~PortableFx();
    PortableFx(const PortableFx&) = delete;
    PortableFx& operator=(const PortableFx&) = delete;

    // The water's reflection this frame, where the module draws it: its view (the scene's times water_reflection) and
    // the water's height. PortableEffects::compose copies the fires' draw into it.
    struct Mirror {
        glm::mat4 view_proj{1.0f};
        float height = 0.0f;
    };
    // The fires in view within `range`; with `mirror`, also those its reflection takes (Vulkan's
    // FireRenderer::draw_reflection's choice: fire_reflected and fire_in_view from the mirrored view), so a torch over
    // the water stays in its reflection while the camera looks down at it. The GPU clips each copy's extras.
    void append_fires(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& camera,
                      std::span<const FireSource> fires, float range = 1500.0f, const Mirror* mirror = nullptr);
    void append_spells(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& camera,
                       std::span<const SpellFxPiece> pieces);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
