#include "assets/tsnc_probe.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

#include <glm/gtc/packing.hpp>

#include "core/byte_io.h"

namespace hailstone::assets {

// Intel TSNC programming guide, file_format.md sections 4 and 7. Accept only the
// tightly packed 12 -> 16 -> 16 -> 9 FP16/ReLU network used by the first test bundle.
std::optional<TsncProbe> read_tsnc_probe(std::span<const std::byte> bytes) {
    try {
        ByteReader r(bytes);
        auto u32 = [&] { return r.le<std::uint32_t>(); };
        if (u32() != 0x434e5354 || r.le<std::uint8_t>() != 2) return {};
        r.skip(8); // identity hash, not a length or an authenticity check
        const auto network = r.le<std::uint64_t>();
        if (u32() != 4) return {};
        std::array<std::uint64_t, 4> offsets{};
        for (auto& offset : offsets) offset = r.le<std::uint64_t>();
        if (network != r.position() || u32() != 3 || r.le<std::uint8_t>() != 1 || r.le<std::uint8_t>() != 0) return {};

        TsncProbe result;
        auto value = result.model.begin();
        unsigned inputs = 12;
        for (unsigned outputs : {16u, 16u, 9u}) {
            if (u32() != outputs || u32() != inputs || u32() != inputs * outputs || u32() != outputs) return {};
            for (unsigned i = 0; i < (inputs + 1) * outputs; ++i) {
                const float f = glm::unpackHalf1x16(r.le<std::uint16_t>());
                if (!std::isfinite(f)) return {};
                *value++ = f;
            }
            inputs = outputs;
        }
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            if (offsets[i] != r.position()) return {};
            auto& image = result.latents[i];
            image.width = u32();
            image.height = u32();
            const auto levels = u32();
            if (!image.width || !image.height || image.width > 4096 || image.height > 4096 ||
                !levels || levels > static_cast<unsigned>(std::bit_width(std::max(image.width, image.height)))) return {};
            r.skip(8); // Intel's point-sampled base-level decoder does not use the two shifts.
            if (r.le<std::uint8_t>() != 0 || r.le<std::uint8_t>() != 0) return {}; // BC1, reserved sampler
            image.format = PixelFormat::BC1;
            for (unsigned m = 0; m < levels; ++m) {
                const unsigned w = std::max(1u, image.width >> m), h = std::max(1u, image.height >> m);
                const auto data = r.bytes(((w + 3) / 4) * ((h + 3) / 4) * 8);
                image.mips.emplace_back(data.begin(), data.end());
            }
        }
        if (!r.empty()) return {};
        return result;
    } catch (const std::out_of_range&) {
        return {};
    }
}

} // namespace hailstone::assets
