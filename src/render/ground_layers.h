#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

// The classic regions' detail layers (assets/wld_detail.h) read in the ground's own pixel (shaders/zone.frag
// ground_layers), so the ground under a layer is lit once. Each batch of a layer has an entry in a table; a ground
// triangle's corners name its batches in uv2 and hold their weights in color2.
namespace hailstone::render {

// One batch, as zone.frag's GroundLayer (std430). `box`: min x, min y, max x, max y (the layer fades by it).
struct GroundLayer {
    glm::vec4 box{0.0f};
    std::uint32_t slot = 0; // its texture
    float uv_scale = 1.0f;  // times the ground's texture coordinates
    std::uint32_t pad[2]{};
};
static_assert(sizeof(GroundLayer) == 32);

// A palette gives each corner one layer, so no triangle has more than three.
inline constexpr std::size_t kLayersPerTriangle = 3;
// A batch's number has 16 bits, and 0 is none.
inline constexpr std::size_t kMaxGroundLayers = 0xffff;

// A triangle's batches in the order they blend, 0 from the first free place on.
using GroundLayerNumbers = std::array<std::uint16_t, kLayersPerTriangle>;

// Adds batch `number` behind the ones a triangle has; false when it is full.
inline bool add_ground_layer(GroundLayerNumbers& numbers, std::uint16_t number) {
    for (auto& n : numbers)
        if (n == 0) {
            n = number;
            return true;
        }
    return false;
}

// The three numbers as two whole numbers below 2^24, which a float holds exactly: the first with the second's low
// byte over it, the third with its high byte. zone.frag ground_layer_numbers takes them apart.
inline glm::vec2 pack_ground_layers(const GroundLayerNumbers& n) {
    const std::uint32_t second = n[1];
    return {static_cast<float>(n[0] | (second & 0xffu) << 16), static_cast<float>(n[2] | (second >> 8) << 16)};
}
inline GroundLayerNumbers unpack_ground_layers(glm::vec2 packed) {
    const auto a = static_cast<std::uint32_t>(packed.x), b = static_cast<std::uint32_t>(packed.y);
    return {static_cast<std::uint16_t>(a & 0xffffu), static_cast<std::uint16_t>((a >> 16) | (b >> 16) << 8),
            static_cast<std::uint16_t>(b & 0xffffu)};
}

// The corners of one mesh's ground under layers: a mesh vertex once for each set of batches its triangles have, as
// all three corners of a triangle carry the same numbers.
class GroundLayerCorners {
public:
    explicit GroundLayerCorners(std::size_t mesh_vertices) : first_(mesh_vertices, kNone) {}
    // The number of `vertex`'s copy with `numbers`; `make()` makes it and returns its number the first time.
    template <class Make>
    std::uint32_t at(std::uint32_t vertex, const GroundLayerNumbers& numbers, Make&& make) {
        for (std::uint32_t i = first_[vertex]; i != kNone; i = copies_[i].next)
            if (copies_[i].numbers == numbers) return copies_[i].index;
        const std::uint32_t index = make();
        copies_.push_back({numbers, index, first_[vertex]});
        first_[vertex] = static_cast<std::uint32_t>(copies_.size() - 1);
        return index;
    }

private:
    static constexpr std::uint32_t kNone = 0xffffffffu;
    struct Copy {
        GroundLayerNumbers numbers;
        std::uint32_t index, next;
    };
    std::vector<std::uint32_t> first_;
    std::vector<Copy> copies_;
};

} // namespace hailstone::render
