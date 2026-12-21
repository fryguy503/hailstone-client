#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <vector>

#include "assets/zone.h"
#include "core/byte_io.h"
#include "render/horizon.h"
#include "render/portable_horizon.h"
#include "render/renderer.h"
#include "render/tree_impostor.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

struct Trace {
    std::uint64_t next = 1;
    int alive = 0;
    bool tree_image = false;
    std::vector<rhi::Vertex> ridges;
    static constexpr auto segments = std::tuple_size_v<decltype(HorizonSkyline::samples)> * 4;
    rhi::Device device{
        this,
        [](void* self, rhi::BufferKind kind, const void* data, std::uint64_t size, rhi::Error&) {
            auto& trace = *static_cast<Trace*>(self);
            if (kind == rhi::BufferKind::Vertex && size == segments * 4 * sizeof(rhi::Vertex)) {
                trace.ridges.resize(segments * 4);
                std::memcpy(trace.ridges.data(), data, static_cast<std::size_t>(size));
            }
            ++trace.alive;
            return rhi::Buffer{trace.next++};
        },
        [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t*, rhi::Error&) {
            auto& trace = *static_cast<Trace*>(self);
            ++trace.alive;
            if (w == 2 * kImpostorSize && h == kImpostorSize) trace.tree_image = true;
            return rhi::Texture{trace.next++};
        },
        [](void* self, rhi::Buffer) { --static_cast<Trace*>(self)->alive; },
        [](void* self, rhi::Texture) { --static_cast<Trace*>(self)->alive; },
        [](void*, const rhi::Frame&, rhi::Error&) { return rhi::Status::Ok; }
    };
};

constexpr rhi::Backend backend{
    rhi::kAbi, sizeof(rhi::Backend), "horizon",
    [](const rhi::DeviceOptions& options, rhi::Error&) { return &static_cast<Trace*>(options.sdl_window)->device; },
    [](rhi::Device*) {}, rhi::Surface::Native
};

assets::Zone plain() {
    assets::Zone zone;
    zone.name = "plain";
    zone.bounds_min = {-1024, -1024, 0};
    zone.bounds_max = {1024, 1024, 0};
    auto& mesh = zone.terrain.emplace_back();
    mesh.vertices.resize(4);
    mesh.vertices[0].position = zone.bounds_min;
    mesh.vertices[1].position = {1024, -1024, 0};
    mesh.vertices[2].position = zone.bounds_max;
    mesh.vertices[3].position = {-1024, 1024, 0};
    for (auto& v : mesh.vertices) v.uv = glm::vec2(v.position) / 64.0f;
    mesh.indices = {0, 1, 2, 2, 3, 0};
    mesh.parts.push_back({0, 6, 0});
    mesh.materials.emplace_back().frames = {"ground.tga"};

    ByteWriter tga;
    tga.zeros(2);
    tga.le<std::uint8_t>(2);
    tga.zeros(9);
    tga.le<std::uint16_t>(1);
    tga.le<std::uint16_t>(1);
    tga.le<std::uint8_t>(32);
    tga.le<std::uint8_t>(8);
    tga.le<std::uint32_t>(0xff406030);
    zone.generated_files["ground.tga"] = tga.take();
    zone.generated_files["tree.tga"] = zone.generated_files.at("ground.tga");
    zone.objects["pine"] = impostor_cards({-12, -12, 0}, {12, 12, 50}, "tree.tga");
    zone.placements.emplace_back().actor = "pine";
    return zone;
}

} // namespace

TEST_CASE("Portable horizon draws the zone's land, distant tree cards and haze-dependent skyline") {
    Trace trace;
    Renderer renderer(RendererModule::builtin(backend, "horizon"), {.sdl_window = &trace});
    const auto zone = plain();
    constexpr float clear[4]{0, 0, 0, 1};
    glm::mat4 vp(1.0f);
    vp[0][0] = vp[1][1] = 1.0f / 20000.0f;
    vp[2][2] = 1.0f / 40000.0f;
    vp[3][2] = 0.5f;
    std::vector<rhi::Draw> draws;
    {
        PortableHorizon land(renderer, zone);
        land.wait_idle();
        land.append(draws, vp, {});
        REQUIRE(draws.size() >= 2);
        CHECK(draws[0].light[15] == 13.0f);
        CHECK(draws[1].light[15] == 13.0f);
        CHECK(draws[0].transform[14] < 1.0f);
        CHECK(draws[1].transform[14] < draws[0].transform[14]);
        CHECK(draws[1].transform[14] > 0.9999f);
        CHECK(draws[1].first_index == draws[0].index_count);
        CHECK(draws[0].index_count == Trace::segments * 6);
        CHECK(draws[1].index_count == Trace::segments * 6);
        REQUIRE(trace.ridges.size() == Trace::segments * 4);
        const auto& far_top = trace.ridges[1];
        const auto& near_top = trace.ridges[Trace::segments * 2 + 1];
        CHECK(far_top.r == 255);
        CHECK(near_top.r == 0);
        CHECK(far_top.nx == doctest::Approx(near_top.nx * 2.0f));
        CHECK(far_top.nx > 0);
        CHECK(far_top.nz > 0);
        CHECK(far_top.z == doctest::Approx(far_top.nz * far_top.nx));
        CHECK(trace.ridges.back().ny < 0);
        CHECK(trace.ridges[3].ny > 0);
        // Extra vertices add outcrops between the original skyline samples.
        bool detailed = false;
        for (std::size_t i = 1; i + 8 < 2 * Trace::segments; i += 8) {
            const float middle = (trace.ridges[i].nz + trace.ridges[i + 8].nz) * 0.5f;
            if (std::abs(trace.ridges[i + 4].nz - middle) > 0.0005f) detailed = true;
        }
        CHECK(detailed);
        CHECK(trace.tree_image);
        CHECK(std::any_of(draws.begin(), draws.end(), [](const auto& draw) {
            return draw.light[15] == 2.0f && draw.blend == rhi::Blend::Opaque && draw.index_count > 6;
        }));
        CHECK(std::any_of(draws.begin(), draws.end(), [](const auto& draw) {
            return draw.light[15] == 5.0f && draw.blend == rhi::Blend::Cutout && draw.index_count > 0;
        }));
        rhi::Effects fx;
        CHECK(renderer.present(64, 64, draws, clear, {}, &fx));
        const auto next = trace.next;
        const auto ring = draws.front().vertices.id;
        draws.clear();
        land.append(draws, vp, {}, 1100.0f, 0.45f);
        REQUIRE(draws.size() >= 2);
        CHECK(draws.front().light[15] == 13.0f);
        CHECK(draws.front().vertices.id == ring);
        CHECK(trace.next == next);
        draws.clear();
        land.append(draws, vp, {}, 2000.0f, 1.0f);
        CHECK_FALSE(draws.empty());
        CHECK(std::none_of(draws.begin(), draws.end(), [](const auto& draw) { return draw.light[15] == 13.0f; }));
        CHECK(trace.next == next);
        draws.clear();
        vp[3][0] = 10;
        land.append(draws, vp, {}, 200.0f, 0.0f);
        CHECK(draws.empty());
    }
    CHECK(trace.alive == 0);
    trace.tree_image = false;
    {
        PortableHorizon terrain(renderer, zone, false);
        terrain.wait_idle();
        vp[3][0] = 0;
        draws.clear();
        terrain.append(draws, vp, {});
        CHECK_FALSE(trace.tree_image);
        CHECK(std::any_of(draws.begin(), draws.end(), [](const auto& draw) { return draw.light[15] == 2.0f; }));
        CHECK(std::none_of(draws.begin(), draws.end(), [](const auto& draw) { return draw.light[15] == 5.0f; }));
    }
    CHECK(trace.alive == 0);
}

TEST_CASE("Portable horizon leaves open sky under a floating zone") {
    Trace trace;
    Renderer renderer(RendererModule::builtin(backend, "horizon"), {.sdl_window = &trace});
    auto zone = plain();
    zone.name = "poair";
    PortableHorizon land(renderer, zone);
    land.wait_idle();
    std::vector<rhi::Draw> draws;
    land.append(draws, glm::mat4(1.0f), {});
    CHECK(draws.empty());
    CHECK(trace.next == 1);
}
