#include "assets/item_stand_in.h"

#include <string>
#include <utility>

#include <glm/glm.hpp>

#include "assets/model_points.h"

namespace hailstone::assets {

std::optional<ItemStandIn> item_stand_in(const CharacterLibrary& library, std::uint32_t number) {
    auto held = number ? library.item_mesh(number) : std::nullopt;
    if (!held || (held->mesh.vertices.empty() && held->mesh.emitters.empty() && held->emitters.empty()))
        return std::nullopt;
    auto model = std::make_shared<CharacterModel>();
    model->code = "ITM";
    model->bone_names = {"ITM_DAG"};
    model->parents = {-1};
    model->order = {0};
    model->eqg = held->eqg;
    AnimationClip rest;
    rest.tracks = {{BonePose{}}};
    model->clips[""] = rest;
    auto mesh = std::make_shared<CharacterMesh>(std::move(held->mesh));
    add_character_tangents(*model, *mesh);
    for (const auto& e : held->emitters)
        if (const auto* point = find_point(held->points, e.point))
            mesh->emitters.push_back({0, point_matrix(*point), e, "IT" + std::to_string(number)});
    if (mesh->vertices.empty() && mesh->emitters.empty()) return std::nullopt;
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (auto& v : mesh->vertices) {
        v.bones = {0, 0, 0, 0};
        v.weights = {1.0f, 0.0f, 0.0f, 0.0f};
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    if (mesh->vertices.empty())
        for (const auto& emitter : mesh->emitters) {
            lo = glm::min(lo, glm::vec3(emitter.local[3]));
            hi = glm::max(hi, glm::vec3(emitter.local[3]));
        }
    model->bounds_min = lo;
    model->bounds_max = hi;
    model->bounding_radius = glm::length(hi - lo) * 0.5f;
    if (mesh->tints.size() < mesh->materials.size()) mesh->tints.resize(mesh->materials.size(), 0);
    return ItemStandIn{std::move(model), std::move(mesh)};
}

} // namespace hailstone::assets
