#include "render/gpu_timer.h"

namespace hailstone::render {

void gpu_sections(std::span<const char* const> names, std::span<const std::uint64_t> ticks, float period_ns,
                  std::uint32_t valid_bits, std::vector<GpuSection>& out) {
    out.clear();
    if (!(period_ns > 0.0f) || valid_bits == 0 || ticks.size() != names.size() + 1) return;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto delta = gpu_tick_delta(ticks[i], ticks[i + 1], valid_bits);
        const float ms = static_cast<float>(static_cast<double>(delta) * static_cast<double>(period_ns) / 1.0e6);
        bool merged = false;
        for (auto& s : out)
            if (s.name == names[i]) {
                s.ms += ms;
                merged = true;
                break;
            }
        if (!merged) out.push_back({names[i], ms});
    }
}

void gpu_times(std::span<const std::uint64_t> ticks, std::uint64_t now_tick, float period_ns, std::uint32_t valid_bits,
               std::int64_t now_ns, std::span<std::int64_t> out) {
    for (std::size_t i = 0; i < ticks.size() && i < out.size(); ++i) {
        const auto age = gpu_tick_delta(ticks[i], now_tick, valid_bits);
        out[i] = now_ns - static_cast<std::int64_t>(static_cast<double>(age) * static_cast<double>(period_ns));
    }
}

} // namespace hailstone::render
