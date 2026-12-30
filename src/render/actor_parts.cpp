#include "render/actor_parts.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

#include "assets/mesh_tangents.h"
#include "assets/texture.h"
#include "render/material_state.h"

namespace hailstone::render {

std::vector<std::byte> actor_vertex_bytes(const assets::CharacterMesh& mesh) {
    std::vector<ActorVertex> vertices;
    vertices.reserve(mesh.vertices.size());
    for (const auto& v : mesh.vertices)
        vertices.push_back({v.position, v.normal, v.uv, v.bones, v.weights, v.uv2, assets::pack_tangent(v.tangent)});
    const auto bytes = std::as_bytes(std::span(vertices));
    return {bytes.begin(), bytes.end()};
}

std::string ActorTextureRef::key() const {
    auto id = assets::texture_identity(name, item_archive);
    if (map) id += *map == assets::TextureMap::Normal ? "#n" : "#r";
    else if (environment) id += "#env";
    else if (use == TextureUse::Data) id += "#data";
    else {
        if (masked) id += "#m";
        if (use == TextureUse::OpaqueColor) id += "#o";
    }
    return id;
}

std::vector<ActorPartPlan> plan_actor_parts(const assets::CharacterMesh& model) {
    std::vector<ActorPartPlan> parts;
    for (const auto& p : model.parts) {
        const auto& m = model.materials[p.material];
        if (m.blend == assets::BlendMode::Invisible || m.frames.empty()) continue;
        ActorPartPlan pp;
        ActorPart& part = pp.part;
        part.first_index = p.first_index;
        part.index_count = p.index_count;
        part.slot = model.attachment_slot(p.first_index);
        part.tint = p.material < model.tints.size() ? model.tints[p.material] : 0;
        part.armor = m.armor;
        part.two_sided = m.two_sided;
        MaterialState st = material_state(m);
        for (const auto& frame : m.frames)
            pp.frames.push_back({frame, st.masked_texture,
                                 st.alpha_unused() ? TextureUse::OpaqueColor : TextureUse::Color, std::nullopt});
        part.frame_delay_ms = m.frame_delay_ms;
        if (!m.tint_layer.empty()) pp.texture2 = ActorTextureRef{m.tint_layer, false, TextureUse::Color, std::nullopt};
        pp.normal = {m.frames.front(), false, TextureUse::Data, assets::TextureMap::Normal};
        pp.rough = {m.frames.front(), false, TextureUse::Data, assets::TextureMap::Roughness};
        const bool lava = actor_lava_surface(m.eqg_shader);
        const bool lava2 = m.eqg_shader == assets::EqgShader::Lava2;
        const bool banner = m.banner_base_tint != 0;
        auto kind = ActorMaterial::Plain;
        if (st.lit && m.blend == assets::BlendMode::Opaque && !banner && !lava &&
            m.eqg_shader != assets::EqgShader::WaterFall) {
            kind = actor_material(m.frames.front());
            if (kind == ActorMaterial::Plain) kind = actor_material(m.name);
        }
        part.native_surface = has_actor_surface(m.effect) || m.eqg_shader == assets::EqgShader::WaterFall || lava ||
                              banner || m.animation || m.additive_by_alpha;
        if (part.native_surface || kind != ActorMaterial::Plain) {
            part.surface = actor_surface(m.effect, 0, 0);
            part.surface.slots.z |= static_cast<unsigned>(kind) << 11;
            if (m.animation) {
                part.surface.slots.z |= kActorSurfaceAnimated;
                part.animation = m.animation;
            }
            if (m.additive_by_alpha) part.surface.slots.z |= kActorSurfaceAlphaAdd;
            pp.packed_normal = m.effect.packed_normal || lava2;
            pp.glow = m.effect.glow || lava2;
            if (!m.effect.normal_map.empty())
                pp.native_normal = ActorTextureRef{m.effect.normal_map, false, TextureUse::Data, std::nullopt};
            if (!lava2 && m.effect.reflective && !m.effect.textures.empty() && !m.effect.textures[0].empty())
                pp.auxiliary_surface =
                    ActorTextureRef{m.effect.textures[0], false, TextureUse::Color, std::nullopt, true};
            if (banner) {
                part.surface.slots.z |= kActorSurfaceBanner;
                part.surface.slots.w = m.banner_base_tint;
            } else if (actor_takes_coverage(m)) {
                pp.coverage = ActorTextureRef{m.effect.coverage_map, false, TextureUse::OpaqueColor, std::nullopt};
            }
            if (m.eqg_shader == assets::EqgShader::WaterFall) part.surface.slots.z |= kActorSurfaceWaterFall;
            if (lava) {
                part.surface.slots.z |= lava2 ? kActorSurfaceLava2 : kActorSurfaceLava;
                if (!m.effect.textures.empty() && !m.effect.textures[0].empty())
                    pp.secondary = ActorTextureRef{m.effect.textures[0], false, TextureUse::OpaqueColor, std::nullopt};
                if (m.effect.textures.size() > 1 && !m.effect.textures[1].empty())
                    pp.native_normal = ActorTextureRef{m.effect.textures[1], false, TextureUse::Data, std::nullopt};
                if (lava2 && m.effect.textures.size() > 2 && !m.effect.textures[2].empty())
                    pp.auxiliary_surface = ActorTextureRef{m.effect.textures[2], false, TextureUse::Data, std::nullopt};
            }
        }
        if (m.item_archive) {
            for (auto& frame : pp.frames) frame.item_archive = m.item_archive;
            pp.normal.item_archive = pp.rough.item_archive = m.item_archive;
            for (auto* ref : {&pp.texture2, &pp.native_normal, &pp.auxiliary_surface, &pp.coverage, &pp.secondary})
                if (*ref) (*ref)->item_archive = m.item_archive;
        }
        part.pass = static_cast<ActorPass>(st.pass);
        part.alpha_ref = st.alpha_ref;
        part.opacity = st.opacity;
        part.fog = st.fog;
        part.lit = st.lit;
        parts.push_back(std::move(pp));
    }
    return parts;
}

float actor_rest_radius(const assets::CharacterModel& model) {
    return std::max(model.bounding_radius,
                    glm::length(glm::max(glm::abs(model.bounds_min), glm::abs(model.bounds_max))));
}

bool actor_needs_pose(const Frustum* view, const glm::vec3& center, float radius, bool sun,
                      const glm::vec3& shadow_from, float shadow_reach, const PointShadowReach& points,
                      bool* visible) {
    const bool seen = !view || box_in_frustum(*view, sphere_box(center, radius));
    if (visible) *visible = seen;
    return seen || ((sun || points.reaches(center, radius)) &&
                    (shadow_reach <= 0.0f || glm::length(center - shadow_from) - radius <= shadow_reach));
}

void actor_opaque_order(std::span<const glm::vec3> centers, std::span<const std::uint32_t> ids,
                        const glm::vec3& camera, std::vector<std::size_t>& order) {
    order.resize(centers.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    const bool by_id = ids.size() == centers.size();
    // A NaN would break the sort's ordering: such a centre counts as infinitely far.
    const auto distance2 = [&](std::size_t i) {
        const glm::vec3 d = centers[i] - camera;
        const float d2 = glm::dot(d, d);
        return std::isfinite(d2) ? d2 : std::numeric_limits<float>::infinity();
    };
    // A total order (distance, id, index), so std::sort needs no stable buffer and gives one answer.
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const float da = distance2(a), db = distance2(b);
        if (da != db) return da < db;
        if (by_id && ids[a] != ids[b]) return ids[a] < ids[b];
        return a < b;
    });
}

std::vector<ActorShadowDraw> actor_shadow_draws(std::span<const ActorShadowPart> parts) {
    std::vector<ActorShadowDraw> out;
    bool joinable = false; // the last draw is untextured and may take the next part
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const ActorShadowPart& part = parts[i];
        if (!part.opaque) {
            joinable = false;
            continue;
        }
        // The shaders' own test (pc.material.x > 0.0): a negative or NaN alpha_ref reads no texture either.
        const bool textured = part.alpha_ref > 0.0f;
        if (joinable && !textured && out.back().first_index + out.back().index_count == part.first_index) {
            out.back().index_count += part.index_count;
            continue;
        }
        out.push_back({part.first_index, part.index_count, static_cast<std::uint32_t>(i)});
        joinable = !textured;
    }
    return out;
}

std::vector<ActorShadowDraw> actor_shadow_draws(std::span<const ActorPart> parts) {
    std::vector<ActorShadowPart> shadow_parts;
    shadow_parts.reserve(parts.size());
    for (const ActorPart& part : parts)
        shadow_parts.push_back({part.first_index, part.index_count, part.pass == ActorPass::Opaque, part.alpha_ref});
    return actor_shadow_draws(shadow_parts);
}

ActorPush actor_part_push(const ActorPart& part, std::uint32_t bone_offset, std::uint32_t surface, float alpha,
                          std::uint64_t time_ms, int dye_boost, float camera_opacity) {
    ActorPush pc{};
    pc.texture = animated_texture_slot(part.frames, part.texture, time_ms, part.frame_delay_ms) | part.rough_map << 16;
    pc.tint = part.armor ? boosted_dye(part.tint, dye_boost) : part.tint;
    pc.texture2 = (part.texture2 == 0xffffffffu ? 0xffffu : part.texture2) | part.normal_map << 16;
    pc.bone_offset = bone_offset;
    pc.material = glm::vec4(part.alpha_ref, part.opacity * alpha * camera_opacity, actor_surface_token(surface, part.lit, part.fog),
                            actor_part_flags(part.fog, part.armor));
    // Plain additive layers add RGB regardless of material or owner alpha. Pass their camera fade
    // separately in bits 2..9 above the fog and armour flags. An unfaded draw keeps its old flags.
    if (part.pass == ActorPass::Additive && camera_opacity < 1.0f)
        pc.material.w += static_cast<float>(static_cast<unsigned>((1.0f - camera_opacity) * 255.0f + 0.5f) << 2);
    return pc;
}

ActorPush actor_shadow_push(const ActorPart& part, std::uint32_t bone_offset, std::uint32_t surface,
                            std::uint64_t time_ms) {
    ActorPush pc{};
    pc.texture = animated_texture_slot(part.frames, part.texture, time_ms, part.frame_delay_ms);
    pc.bone_offset = bone_offset;
    pc.material = glm::vec4(part.alpha_ref, 1.0f, static_cast<float>(surface), 0.0f);
    return pc;
}

} // namespace hailstone::render
