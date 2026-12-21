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

    void append_fires(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& camera,
                      std::span<const FireSource> fires, float range = 1500.0f);
    void append_spells(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& camera,
                       std::span<const SpellFxPiece> pieces);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
