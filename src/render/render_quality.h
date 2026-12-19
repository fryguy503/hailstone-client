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

// Presets: original, economy, balanced, cinematic. Individual choices override the preset.
inline RenderQuality render_quality(std::array<int, quality_keys.size()> choices) {
    const int preset = choices[0];
    const bool economy = preset == 1, balanced = preset == 2, cinematic = preset == 3;
    auto on = [&](unsigned i, bool fallback) {
        return choices[i] == 0 ? fallback : choices[i] == 2;
    };
    const auto mode = choices[1] == 0 ? (economy || balanced ? CullMode::Adaptive : CullMode::Cpu)
                                      : static_cast<CullMode>(std::clamp(choices[1] - 1, 0, 2));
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

// Compare alternating CPU/GPU windows, dropping pipeline warmup and frames still in flight.
// A marginal win cannot pay for a split on a different view. Periodically sample again.
class CullTrial {
public:
    bool sample(double ms) {
        if (hold_) { --hold_; return best_; }
        if (frame_ >= 12 && ms > 0 && ms < 100) {
            sums_[phase_ & 1] += ms;
            ++counts_[phase_ & 1];
        }
        if (++frame_ == 60) {
            frame_ = 0;
            if (++phase_ == 4) {
                best_ = counts_[0] >= 80 && counts_[1] >= 80 &&
                        sums_[1] * counts_[0] < 0.97 * sums_[0] * counts_[1];
                sums_ = {};
                counts_ = {};
                phase_ = 0;
                hold_ = 1800;
                return best_;
            }
        }
        return (phase_ & 1) != 0;
    }
    bool decided() const { return hold_ == 1800; }
private:
    unsigned frame_ = 0, phase_ = 0, hold_ = 0;
    bool best_ = false;
    std::array<double, 2> sums_{};
    std::array<unsigned, 2> counts_{};
};

} // namespace hailstone::render
