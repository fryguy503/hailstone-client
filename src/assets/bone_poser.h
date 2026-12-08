#pragma once

// Bones posed on a clock of their own, not the character's skeleton: a held item's M2 whose parts move (its spinning
// rings, its bobbing gems), posed with the character so it is lit and shadowed as the character is
// (CharacterMesh::PosedBones, docs/m2-models.md "Item models").

#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::assets {

class BonePoser {
public:
    virtual ~BonePoser() = default;
    virtual std::size_t bone_count() const = 0;
    // Each bone's matrix, its model's space to its model's space, at `time_ms` on the scene clock, into `out` (made
    // bone_count() long). `camera_view` (the world to the eye) with `placed` (the model's space to the world): bones
    // that face the camera are turned to it; null: they are not turned.
    virtual void pose(std::uint64_t time_ms, const glm::mat4* camera_view, const glm::mat4& placed,
                      std::vector<glm::mat4>& out) const = 0;
};

} // namespace hailstone::assets
