#pragma once

#include "core/byte_io.h"

namespace hailstone::test {

// A sparse identity network with a negative hidden bias and positive output bias.
// Four solid BC1 blocks supply red, green, blue and white latent triples.
inline std::vector<std::byte> tsnc_fixture() {
    ByteWriter w;
    w.le<std::uint32_t>(0x434e5354);
    w.le<std::uint8_t>(2);
    w.le<std::uint64_t>(0);
    w.le<std::uint64_t>(57);
    w.le<std::uint32_t>(4);
    for (unsigned i = 0; i < 4; ++i) w.le<std::uint64_t>(1377 + 30 * i);
    w.le<std::uint32_t>(3);
    w.le<std::uint8_t>(1);
    w.le<std::uint8_t>(0);
    unsigned inputs = 12;
    for (unsigned outputs : {16u, 16u, 9u}) {
        w.le(outputs);
        w.le(inputs);
        w.le(inputs * outputs);
        w.le(outputs);
        for (unsigned i = 0; i < inputs; ++i)
            for (unsigned j = 0; j < outputs; ++j) w.le<std::uint16_t>(i == j ? 0x3c00 : 0);
        for (unsigned j = 0; j < outputs; ++j)
            w.le<std::uint16_t>(outputs == 9 ? 0x3400 : inputs == 12 ? 0xb800 : 0);
        inputs = outputs;
    }
    for (unsigned color : {0xf800u, 0x07e0u, 0x001fu, 0xffffu}) {
        for (unsigned n : {4u, 4u, 1u, 0u, 0u}) w.le(n);
        w.le<std::uint16_t>(0);
        w.le<std::uint64_t>(color);
    }
    return w.take();
}

} // namespace hailstone::test
