#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <string>

#include <glm/gtc/packing.hpp>

#include "render/actor_surface.h"

namespace hailstone::render {

// On water, lava and terrain the extra textures have different meanings. Only ordinary EQG
// surfaces share the normal and environment inputs of a held item.
inline bool object_surface_material(const assets::Material& m) {
    using Shader = assets::EqgShader;
    return (m.eqg_shader == Shader::None || m.eqg_shader == Shader::Alpha || m.eqg_shader == Shader::Chroma) &&
           !m.animation && !m.frames.empty() && m.blend != assets::BlendMode::Invisible;
}

inline const std::string& object_normal_name(const assets::Material& m) {
    static const std::string none;
    return object_surface_material(m) ? m.effect.normal_map : none;
}

inline const std::string& object_environment_name(const assets::Material& m) {
    static const std::string none;
    const auto& e = m.effect;
    return object_surface_material(m) && e.reflective && std::isfinite(e.env_strength) && e.env_strength > 0.0f &&
                   !e.textures.empty()
               ? e.textures.front() : none;
}

inline std::string object_surface_key(const assets::Material& m, bool environment) {
    const auto& name = environment ? object_environment_name(m) : object_normal_name(m);
    if (name.empty()) return {};
    return assets::texture_identity(name, m.item_archive) + (environment ? "#env" : "#data");
}

// object.frag: leave the 128-byte push block and shadow slots unchanged. The top half of texture
// holds the native normal. Flags 4..7 are the actor surface bits, 8..15 the reflection weight
// (equipment_shine clamps it to one), 16..31 the environment. Only classic needs brightness.
struct ObjectSurface {
    std::uint32_t normal = 0, flags = 0;
    float shine = 0.0f;
};

inline ObjectSurface object_surface(const assets::Material& m, std::uint32_t normal, std::uint32_t environment) {
    if (!object_surface_material(m)) return {};
    if (object_normal_name(m).empty() || normal > 65535) normal = 0;
    if (object_environment_name(m).empty() || environment > 65535) environment = 0;
    if (!normal && !environment && !m.effect.specular) return {};
    const auto surface = actor_surface(m.effect, normal, environment);
    const auto weight = environment ? static_cast<std::uint32_t>(std::lround(std::min(surface.params.z, 1.0f) * 255.0f)) : 0u;
    const auto shine = glm::packHalf2x16(glm::vec2(surface.params));
    return {normal, (surface.slots.z << 4) | (weight << 8) | (environment << 16), std::bit_cast<float>(shine)};
}

} // namespace hailstone::render
