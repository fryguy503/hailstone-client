#pragma once

// The login screen's camera reach: the smallest and largest world x/y of a dressed character in its standing poses,
// sampled over the standing clips the drawing plays (P01 and O01 with the spawn's holding state and animation pack, or
// the rest pose when the model has neither). The T-pose bounds are too wide and shift the character off its place.

#include <optional>

#include <glm/glm.hpp>

namespace hailstone {
namespace assets {
struct CharacterMesh;
} // namespace assets
namespace render {
struct ActorDraw;
} // namespace render
} // namespace hailstone

namespace hailstone::app {

struct LoginSceneReach {
    glm::vec2 lo, hi; // world x and y
};

// The mesh's vertices, weapons and shield included, posed at 8 equal moments of each standing clip `model` has for
// `actor`'s holding state and animation pack (as render::actor_standing names them: clip("P01", holding, pack),
// clip("O01", holding, pack), or the rest clip when the model has neither), in `actor`'s placement, turn and scale.
// Nullopt without a model, a standing clip or vertices.
std::optional<LoginSceneReach> login_scene_reach(const render::ActorDraw& actor, const assets::CharacterMesh& dressed);

} // namespace hailstone::app
