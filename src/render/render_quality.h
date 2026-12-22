#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

#include "core/env.h"

namespace hailstone::render {

enum class CullMode { Cpu, Adaptive, Gpu };
struct RenderQuality {
    CullMode culling = CullMode::Cpu;
    bool streaming = false, animation_lod = false;
    bool horizons = false, indirect = false, reflections = false, atmosphere = false, materials = false;
    bool world_light = false, world_fx = false;
    bool operator==(const RenderQuality&) const = default;
};

inline constexpr std::array<std::string_view, 11> quality_keys{
    "render_preset", "gpu_culling", "actor_stream", "animation_lod", "horizon_ao", "indirect_light",
    "planar_water", "light_shafts", "surface_detail", "world_light", "world_fx"};

inline int quality_limit(std::string_view key) {
    if (key == quality_keys[0] || key == quality_keys[1]) return 3;
    return std::find(quality_keys.begin(), quality_keys.end(), key) != quality_keys.end() ? 2 : -1;
}

// The choice as the Options show it: GPU culling has no preset entry, so a stored 0 is Adaptive's 2.
inline int shown_quality_choice(std::string_view key, int stored) {
    return key == quality_keys[1] && stored == 0 ? 2 : stored;
}

// Presets: original, economy, balanced, cinematic. Individual choices override the preset, all but GPU culling,
// which no preset sets: unset, it is Adaptive.
inline RenderQuality render_quality(std::array<int, quality_keys.size()> choices) {
    const int preset = choices[0];
    const bool economy = preset == 1, balanced = preset == 2, cinematic = preset == 3;
    auto on = [&](unsigned i, bool fallback) {
        return choices[i] == 0 ? fallback : choices[i] == 2;
    };
    const auto mode = choices[1] == 0 ? CullMode::Adaptive : static_cast<CullMode>(std::clamp(choices[1] - 1, 0, 2));
    return {mode, on(2, preset != 0), on(3, economy || balanced), on(4, balanced || cinematic),
            on(5, cinematic), on(6, cinematic), on(7, cinematic), on(8, balanced || cinematic),
            on(9, cinematic), on(10, cinematic)};
}

inline RenderQuality quality_from_environment(RenderQuality q = {}) {
    if (const char* value = core::env("GPU_CULL")) {
        std::string_view mode(value);
        q.culling = mode == "auto" ? CullMode::Adaptive : mode == "1" ? CullMode::Gpu : CullMode::Cpu;
    }
    if (const char* value = core::env("ACTOR_STREAM")) q.streaming = std::string_view(value) == "1";
    if (const char* value = core::env("ANIMATION_LOD")) q.animation_lod = std::string_view(value) == "1";
    if (const char* value = core::env("LIGHTING_PLUS"))
        q.horizons = q.indirect = q.reflections = q.atmosphere = q.materials = std::string_view(value) == "1";
    if (const char* value = core::env("WORLD_LIGHT")) q.world_light = std::string_view(value) == "1";
    if (const char* value = core::env("WORLD_FX")) q.world_fx = std::string_view(value) == "1";
    return q;
}

// The standalone viewer's choices: it takes none from the configuration, so what the game does unconfigured (GPU
// culling Adaptive, the rest off), then the environment's.
inline RenderQuality viewer_quality() { return quality_from_environment(render_quality({})); }

} // namespace hailstone::render
