// render/leaf_sheets.h: triangles with no leaf under them go, and no texel that passes the alpha test goes with them.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "assets/zone.h"
#include "core/png_write.h"
#include "render/gpu.h"
#include "render/leaf_sheets.h"
#include "render/zone_renderer.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

constexpr std::uint32_t kSide = 256;
constexpr int kSquares = 128; // a side of the sheet: two triangles each
constexpr float kRef = 0.5f;
constexpr float kLeafRadius = 0.3f; // of the tile

// Opaque in a disc round `middle` (of the tile, which repeats), one level.
assets::Image disc(glm::vec2 middle, float radius = kLeafRadius, std::uint32_t width = kSide,
                   std::uint32_t height = kSide) {
    assets::Image image;
    image.width = width;
    image.height = height;
    image.mips.emplace_back(std::size_t{width} * height * 4, std::byte{0});
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            glm::vec2 off = glm::abs((glm::vec2(x, y) + 0.5f) / glm::vec2(width, height) - middle);
            off = glm::min(off, 1.0f - off);
            if (glm::length(off) < radius) image.mips[0][(std::size_t{y} * width + x) * 4 + 3] = std::byte{255};
        }
    return image;
}

struct Sheet {
    std::vector<ZoneGpuVertex> vertices;
    std::vector<std::uint32_t> list;
};

// The tile as squares of two triangles, its texture coordinates from `corner`.
Sheet sheet(glm::vec2 corner = {0.0f, 0.0f}, int squares = kSquares) {
    Sheet s;
    for (int y = 0; y <= squares; ++y)
        for (int x = 0; x <= squares; ++x) {
            ZoneGpuVertex v{};
            v.uv = corner + glm::vec2(x, y) / static_cast<float>(squares);
            s.vertices.push_back(v);
        }
    for (int y = 0; y < squares; ++y)
        for (int x = 0; x < squares; ++x) {
            const auto a = static_cast<std::uint32_t>(y * (squares + 1) + x), c = a + squares + 1;
            s.list.insert(s.list.end(), {a, a + 1, c + 1, a, c + 1, c});
        }
    return s;
}

float cross2(glm::vec2 a, glm::vec2 b) { return a.x * b.y - a.y * b.x; }

// The largest filtered alpha (0..1) of the levels that count, over points all over a triangle.
float most_alpha(const assets::Image& rgba, glm::vec2 a, glm::vec2 b, glm::vec2 c) {
    constexpr int kSteps = 6;
    constexpr std::size_t kLevels = 7;
    const auto share = [](int step) { return static_cast<float>(step) / static_cast<float>(kSteps); };
    float most = 0.0f;
    for (std::size_t level = 0; level < std::min(kLevels, rgba.mips.size()); ++level) {
        const int w = static_cast<int>(std::max(1u, rgba.width >> level));
        const int h = static_cast<int>(std::max(1u, rgba.height >> level));
        const auto texel = [&](int x, int y) {
            const auto i = static_cast<std::size_t>((y % h + h) % h) * w + (x % w + w) % w;
            return static_cast<float>(std::to_integer<int>(rgba.mips[level][i * 4 + 3])) / 255.0f;
        };
        for (int i = 0; i <= kSteps; ++i)
            for (int k = 0; k + i <= kSteps; ++k) {
                const glm::vec2 uv = a + (b - a) * share(i) + (c - a) * share(k);
                const glm::vec2 p = uv * glm::vec2(w, h) - 0.5f, f = p - glm::floor(p);
                const int x = static_cast<int>(std::floor(p.x)), y = static_cast<int>(std::floor(p.y));
                most = std::max(most, glm::mix(glm::mix(texel(x, y), texel(x + 1, y), f.x),
                                               glm::mix(texel(x, y + 1), texel(x + 1, y + 1), f.x), f.y));
            }
    }
    return most;
}

} // namespace

TEST_CASE("leaf sheets: empty triangles go, and none a leaf's pixel can come from") {
    // The leaf in the middle, over the tile's corner, a repeat away, a small one that only the filter spreads, and
    // textures finer than the grid on one side or both.
    struct Case {
        glm::vec2 middle, corner;
        float radius;
        std::uint32_t width = kSide, height = kSide;
    };
    for (const Case& c :
         {Case{{0.5f, 0.5f}, {0.0f, 0.0f}, kLeafRadius}, Case{{0.0f, 0.0f}, {0.0f, 0.0f}, kLeafRadius},
          Case{{0.5f, 0.5f}, {-3.3f, 7.7f}, kLeafRadius}, Case{{0.37f, 0.61f}, {0.0f, 0.0f}, 0.05f},
          Case{{0.37f, 0.61f}, {0.0f, 0.0f}, 0.2f, 2048, 64}, Case{{0.37f, 0.61f}, {0.0f, 0.0f}, 0.2f, 64, 1024},
          Case{{0.37f, 0.61f}, {0.0f, 0.0f}, 0.2f, 1024, 1024}}) {
        CAPTURE(c.middle.x);
        CAPTURE(c.corner.x);
        CAPTURE(c.radius);
        CAPTURE(c.width);
        const auto image = disc(c.middle, c.radius, c.width, c.height);
        const auto levels = prepare_texture_image(image, TextureUse::Color, false);
        REQUIRE(levels);
        Sheet s = sheet(c.corner);
        const auto before = s.list;
        const std::size_t went = drop_empty_leaf_triangles(s.vertices, s.list, image, kRef);
        CHECK(went > before.size() / 3 / 4);
        CHECK(s.list.size() + went * 3 == before.size());
        // The rest in their order; of those that went, none reaches the reference.
        std::size_t kept = 0, wrong = 0;
        for (std::size_t i = 0; i < before.size(); i += 3) {
            if (kept < s.list.size() && std::equal(&before[i], &before[i] + 3, &s.list[kept])) {
                kept += 3;
                continue;
            }
            wrong += most_alpha(*levels, s.vertices[before[i]].uv, s.vertices[before[i + 1]].uv,
                                s.vertices[before[i + 2]].uv) >= kRef;
        }
        CHECK(kept == s.list.size());
        CHECK(wrong == 0);
    }
}

TEST_CASE("leaf sheets: thin triangles across the tile keep the leaf they cross") {
    // Slivers from the left side to the right one, a few cells high at one end and a point at the other. The leaf is
    // small enough to leave the outer rows clear on the smallest level that counts (4 x 4), where cut-outs keep their
    // coverage.
    constexpr int kSlivers = 20000;
    constexpr float kHeight = 2.0f / kSide, kRadius = 0.2f;
    std::vector<ZoneGpuVertex> vertices;
    std::vector<std::uint32_t> list;
    for (int i = 0; i < kSlivers; ++i) {
        const float y = static_cast<float>(i) / kSlivers;
        for (const glm::vec2 uv : {glm::vec2(0.0f, y), glm::vec2(1.0f, y), glm::vec2(0.0f, y + kHeight)}) {
            ZoneGpuVertex v{};
            v.uv = uv;
            list.push_back(static_cast<std::uint32_t>(vertices.size()));
            vertices.push_back(v);
        }
    }
    CHECK(drop_empty_leaf_triangles(vertices, list, disc({0.5f, 0.5f}, kRadius), kRef) > 0);
    std::size_t through = 0, middle = 0;
    const glm::vec2 centre(0.5f, 0.5f);
    for (std::size_t i = 0; i < list.size(); i += 3) {
        const glm::vec2 a = vertices[list[i]].uv, b = vertices[list[i + 1]].uv, c = vertices[list[i + 2]].uv;
        middle += cross2(b - a, centre - a) >= 0.0f && cross2(c - b, centre - b) >= 0.0f &&
                  cross2(a - c, centre - c) >= 0.0f;
        through += std::abs(a.y - centre.y) < kRadius - kHeight;
    }
    CHECK(middle > 0);
    CHECK(through >= static_cast<std::size_t>(kSlivers * 2 * (kRadius - kHeight)) - 2);
}

TEST_CASE("leaf sheets: a list stays as it is when it is short, full of leaf, or cannot be judged") {
    const auto unchanged = [](Sheet s, const assets::Image& image) {
        const auto before = s.list;
        return drop_empty_leaf_triangles(s.vertices, s.list, image, kRef) == 0 && s.list == before;
    };
    const auto leaf = disc({0.5f, 0.5f});
    CHECK_FALSE(unchanged(sheet(), leaf));
    CHECK(unchanged(sheet({0.0f, 0.0f}, 64), leaf)); // under kLeafListMin
    CHECK(unchanged(sheet(), disc({0.5f, 0.5f}, 1.0f)));  // leaf everywhere
    CHECK(unchanged(sheet(), disc({0.5f, 0.5f}, 0.0f)));  // none at all: no empty draw
    CHECK(unchanged(sheet(), disc({0.5f, 0.5f}, kLeafRadius, 200, 200))); // sides no power of two
    CHECK(unchanged(sheet(), assets::Image{}));
    auto cut_short = leaf;
    cut_short.mips[0].resize(cut_short.mips[0].size() / 2);
    CHECK(unchanged(sheet(), cut_short));

    // A compressed texture (BC3, 16 bytes a block of 4 x 4) whose second level is cut short.
    constexpr std::size_t kBlock = 16, kBlocks = kSide / 4;
    assets::Image blocks;
    blocks.width = blocks.height = kSide;
    blocks.format = assets::PixelFormat::BC3;
    blocks.mips.emplace_back(kBlocks * kBlocks * kBlock, std::byte{0});
    for (std::size_t i = 0; i < kBlocks * kBlocks / 2; ++i) // the upper half: alpha 255, the rest 0
        blocks.mips[0][i * kBlock] = blocks.mips[0][i * kBlock + 1] = std::byte{255};
    CHECK_FALSE(unchanged(sheet(), blocks));
    blocks.mips.emplace_back(kBlock, std::byte{0});
    CHECK(unchanged(sheet(), blocks));

    // A triangle larger than the tile, or with no number for a coordinate, stays among those that go.
    Sheet s = sheet();
    const std::size_t before = s.list.size();
    const auto add = [&](std::array<glm::vec2, 3> corners) {
        for (const glm::vec2 uv : corners) {
            ZoneGpuVertex v{};
            v.uv = uv;
            s.list.push_back(static_cast<std::uint32_t>(s.vertices.size()));
            s.vertices.push_back(v);
        }
    };
    const std::array<glm::vec2, 3> clear{glm::vec2(0.0f), glm::vec2(0.01f, 0.0f), glm::vec2(0.0f, 0.01f)};
    add({clear[0], glm::vec2(1.5f, 0.0f), clear[2]});
    for (std::size_t corner = 0; corner < clear.size(); ++corner)
        for (int axis = 0; axis < 2; ++axis) {
            auto broken = clear;
            broken[corner][axis] = std::numeric_limits<float>::quiet_NaN();
            add(broken);
        }
    const std::vector<std::uint32_t> added(s.list.begin() + static_cast<std::ptrdiff_t>(before), s.list.end());
    CHECK(drop_empty_leaf_triangles(s.vertices, s.list, leaf, kRef) > 0);
    REQUIRE(s.list.size() > added.size());
    CHECK(std::equal(added.begin(), added.end(), s.list.end() - static_cast<std::ptrdiff_t>(added.size())));
}

TEST_CASE("leaf sheets: a zone's masked draw loses its empty triangles only when asked, for one sample a pixel") {
    const Sheet s = sheet();
    const auto png = encode_png_rgba(disc({0.5f, 0.5f}).mips[0], kSide, kSide);
    assets::Zone zone;
    zone.name = "test";
    auto& bytes = zone.generated_files["leaf.png"];
    for (const unsigned char c : png) bytes.push_back(static_cast<std::byte>(c));
    auto& mesh = zone.terrain.emplace_back();
    for (const ZoneGpuVertex& from : s.vertices) {
        assets::Vertex v;
        v.position = {from.uv.x, from.uv.y, 0.0f};
        v.normal = {0.0f, 0.0f, 1.0f};
        v.uv = from.uv;
        mesh.vertices.push_back(v);
    }
    mesh.indices = s.list;
    auto& material = mesh.materials.emplace_back();
    material.name = "LEAF_MDF";
    material.frames = {"leaf.png"};
    material.blend = assets::BlendMode::Masked;
    mesh.parts.push_back({0, static_cast<std::uint32_t>(s.list.size()), 0, true});
    const auto triangles = [&](bool drop_empty_leaves) {
        const auto p = ZoneRenderer::prepare(zone, {}, 8, {}, true, drop_empty_leaves);
        REQUIRE(p);
        return ZoneRenderer::prepared_counts(*p).triangles;
    };
    const std::size_t all = s.list.size() / 3;
    CHECK(triangles(false) == all);
    CHECK(triangles(true) < all * 3 / 4);
}
