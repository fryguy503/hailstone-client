#pragma once

// Test-only TSNC v2 subset. No game or texture pack lookup passes files here.
#include <array>
#include <optional>
#include <span>

#include "assets/texture.h"

namespace hailstone::assets {

struct TsncProbe {
    // Each layer stores one column per input followed by its output biases.
    std::array<float, (12 + 1) * 16 + (16 + 1) * 16 + (16 + 1) * 9> model{};
    std::array<Image, 4> latents;
};

std::optional<TsncProbe> read_tsnc_probe(std::span<const std::byte> bytes);

} // namespace hailstone::assets
