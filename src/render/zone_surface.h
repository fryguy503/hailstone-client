#pragma once

// The EQG surface bits of a zone draw's flags (zone.frag's push constant tex2.z), and how a material's effect class
// sets them (render/zone_renderer.cpp prepare, bind). Kept apart so the rules can be tested without a GPU.

#include <cstdint>

#include "assets/model.h"
#include "core/ascii_case.h"

namespace hailstone::render::zone_surface {

inline constexpr std::uint32_t kNormalMap = 64;          // modern: slot 1 is a tangent-space normal map
inline constexpr std::uint32_t kSpecular = 128;          // modern: a sun highlight (extra.x shininess, extra.y gloss)
inline constexpr std::uint32_t kReflective = 256;        // modern: the sky reflected (extra.z strength)
inline constexpr std::uint32_t kPackedNormal = 131072;   // CBGG1/CBSG1: RG normal, B glow, A gloss
inline constexpr std::uint32_t kGlow = 262144;           // slot 1's blue channel is self-illumination
inline constexpr std::uint32_t kAdditiveGlow = 524288;   // AddAlpha surfaces, HDR in modern lighting
inline constexpr std::uint32_t kTimberUV = 1u << 30; // modern: repaired rail coordinates in uv2
inline constexpr std::uint32_t kClassicGround = 1u << 28;
inline constexpr std::uint32_t kPaintedPath = 1u << 29;
inline std::uint32_t ground_flags(std::string_view name) {
    if (iglob("*floor*", name) || iglob("*wall*", name)) return 0;
    if (iglob("*path*", name) || iglob("*grassdirt*", name) || iglob("*grassmud*", name))
        return kClassicGround | kPaintedPath;
    if (iglob("*grass*", name) || iglob("*dirt*", name) || iglob("*mud*", name) || iglob("*soil*", name))
        return kClassicGround;
    return 0;
}
inline constexpr std::uint32_t kNaturalGround = 8388608;
inline bool natural_ground(std::string_view name) {
    for (const auto pattern : {"*gras*", "*dirt*", "*sand*", "*gravel*", "*rock*", "*soil*", "*path*", "*mud*"})
        if (iglob(pattern, name)) return true;
    return false;
}

// Bits 13 and 14 of tex2.z select the grain in zone.frag. Mixed walls can have both plaster
// and painted timbers. Use a fine, isotropic finish there instead of running wood grain across both.
inline constexpr std::uint32_t kTimber = 1u << 13;
inline constexpr std::uint32_t kStone = 2u << 13;
inline constexpr std::uint32_t kFine = 3u << 13;
inline std::uint32_t classic_grain(std::string_view name) {
    for (const auto pattern : {"*sign*", "*glass*", "*window*", "*banner*", "*door*", "*light*"})
        if (iglob(pattern, name)) return 0;
    for (const auto pattern : {"*wood*", "*plank*", "*deck*", "*wdfloor*", "*bark*", "*timber*"})
        if (iglob(pattern, name)) return kTimber;
    if (iglob("*gras*", name)) return kFine;
    for (const auto pattern : {"*stone*", "*coble*", "*cobble*", "*rock*", "*brick*", "*gravel*"})
        if (iglob(pattern, name)) return kStone;
    if (iglob("*wall*", name) || natural_ground(name)) return kFine;
    return 0;
}

inline constexpr std::uint32_t kClassicRelief = 1u << 26;
inline constexpr std::uint32_t kPaleMortar = 1u << 27;
inline std::uint32_t classic_surface_flags(std::string_view name, bool detail, bool relief) {
    const auto grain = classic_grain(name);
    if (!relief || (grain != kStone && grain != kTimber)) return detail ? grain : 0u;
    // The classic cobble tiles in North Qeynos paint the joints lighter than the stones.
    const bool pale = grain == kStone && (iglob("*coble*", name) || iglob("*cobble*", name));
    return grain | kClassicRelief | (pale ? kPaleMortar : 0u);
}

inline constexpr std::uint32_t kMplCoverage = 4194304; // slot 4, separate from the native normal map

// The surface bits of an opaque, Alpha or Chroma EQG material in the classic effect mode. `normal_map_loaded`: its
// normal map got a texture slot. A packed CBGG1/CBSG1 map gives the normal, the glow and the highlight's gloss, so a
// packed material whose map did not load is drawn as a plain one: no highlight from the packing (it keeps the one
// its name asks for), and a texture pack's maps may still apply.
inline std::uint32_t eqg_surface_flags(const assets::EffectParams& e, bool normal_map_loaded) {
    std::uint32_t flags = 0;
    if (normal_map_loaded) {
        flags |= kNormalMap;
        if (e.packed_normal) flags |= kPackedNormal | kSpecular;
        if (e.glow) flags |= kGlow;
    }
    if (e.specular) flags |= kSpecular;
    if (e.reflective && e.env_strength > 0.0f) flags |= kReflective;
    return flags;
}

// A draw's surface bits as the view draws them: the full-bright view (VertexLighting::None) shows textures as they
// are, so AddAlpha surfaces get no HDR gain there. The shader cannot tell it apart, since every surface is unlit in
// that view and AddAlpha surfaces always are.
constexpr std::uint32_t view_surface_flags(std::uint32_t surface, bool full_bright) {
    return full_bright ? surface & ~(kAdditiveGlow | kMplCoverage) : surface;
}

} // namespace hailstone::render::zone_surface
