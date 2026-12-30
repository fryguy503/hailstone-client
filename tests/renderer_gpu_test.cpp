// Opt in with HAILSTONE_TEST_RENDERER=dx12 or opengl (a portable renderer, render/rhi.h). No player assets.
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include "core/file_writer.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/actor_constants.h"
#include "render/actor_parts.h"
#include "render/flora_selection.h"
#include "render/fx_geometry.h"
#include "render/object_plan.h"
#include "render/particle_build.h"
#include "render/portable_fx.h"
#include "render/renderer.h"
#include "render/renderer_choice.h"
#include "render/scene_lighting.h"
#include "render/target_ring.h"
#include "render/zone_build.h"
#include "render/zone_draw_plan.h"
#include "scratch_dir.h"
#include "ui/imgui_layer.h"

using namespace hailstone;

namespace {
using namespace render::rhi;

struct Capture {
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> pixels;

    void present(platform::Window& window, render::Renderer& renderer, std::span<const Draw> draws,
                 const Effects* effects = nullptr, const Rings* rings = nullptr, const Flora* flora = nullptr,
                 const Zone* zone = nullptr, const Objects* objects = nullptr, const Particles* particles = nullptr,
                 const Actors* actors = nullptr, const Hud& hud = {}) {
        constexpr float clear[]{0, 0, 0, 1};
        // A swapchain awaiting recreation can skip a frame after changing the window size.
        for (int attempt = 0; attempt < 8; ++attempt) {
            REQUIRE(window.poll_events());
            window.framebuffer_size(w, h);
            REQUIRE(w >= 32);
            REQUIRE(h >= 32);
            pixels.assign(std::size_t{w} * h * 4, 0);
            if (renderer.present(w, h, draws, clear, pixels, effects, rings, flora, actors, zone, objects, particles,
                                 hud))
                return;
        }
        FAIL("No frame presented");
    }

    // Colour alone within a tolerance, for what goes through a shader's colour conversions.
    void near(std::uint32_t x, std::uint32_t y, std::array<int, 3> expected, int tolerance = 12) const {
        CAPTURE(x);
        CAPTURE(y);
        const auto first = (std::size_t{y} * w + x) * 4;
        REQUIRE(first + 3 < pixels.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            CAPTURE(i);
            CHECK(std::abs(static_cast<int>(pixels[first + i]) - expected[i]) <= tolerance);
        }
    }

    void check(std::uint32_t x, std::uint32_t y, std::array<int, 4> expected) const {
        CAPTURE(x);
        CAPTURE(y);
        const auto first = (std::size_t{y} * w + x) * 4;
        REQUIRE(first + 3 < pixels.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            CAPTURE(i);
            CHECK(std::abs(static_cast<int>(pixels[first + i]) - expected[i]) <= 1);
        }
    }
};

// A quad's corners go counter-clockwise as seen on screen (y up) with the first six indices, clockwise with the rest.
constexpr std::array<std::uint32_t, 12> quad_indices{0, 1, 2, 0, 2, 3, 0, 2, 1, 0, 3, 2};
constexpr std::uint32_t kCounterClockwise = 0, kClockwise = 6;
constexpr std::array<std::array<float, 2>, 4> corners{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
} // namespace

TEST_CASE("Portable renderer GPU: depth, clips, blending, lighting, ImGui, resize and restart"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_RENDERER"))) {
    using namespace render::rhi;
    const auto* selected = std::getenv("HAILSTONE_TEST_RENDERER");
    if (!selected) return;
    const std::string_view name = selected;
    CAPTURE(name);
    test::ScratchDir profile("renderer_gpu");
    struct RestorePaths {
        ~RestorePaths() {
            core::file_writer().flush();
            platform::set_data_dir_for_tests({});
        }
    } restore;
    platform::set_data_dir_for_tests(profile.path());
    render::RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.portable());
    REQUIRE(choice.name() == name); // not the fallback
    platform::WindowDesc desc;
    desc.width = 320;
    desc.height = 240;
    desc.hidden = true;
    platform::Window window(choice.window(desc));
    auto device = choice.start(window, false, std::getenv("HAILSTONE_TEST_RENDERER_VALIDATE") != nullptr);
    REQUIRE(device->name() == name);

    // One oversized triangle. The dummy vertex and first three indices make
    // ignoring either byte offset or base vertex fail the colour checks.
    constexpr std::array<Vertex, 4> vertices{{
        {},
        {-1, -1, 0, 0, 0, 255, 255, 255, 255},
        { 3, -1, 0, 1, 0, 255, 255, 255, 255},
        {-1,  3, 0, 0, 1, 255, 255, 255, 255},
    }};
    constexpr std::array<std::uint32_t, 6> indices{0, 0, 0, 0, 1, 2};
    const auto vb = device->vertices(vertices);
    const auto ib = device->indices(indices);
    const auto solid = [&](std::array<std::uint8_t, 4> pixel) {
        return device->texture(1, 1, std::as_bytes(std::span(pixel)));
    };
    const auto blue = solid({0, 0, 255, 255});
    const auto red = solid({255, 0, 0, 255});
    const auto half_red = solid({255, 0, 0, 128});
    const auto half_green = solid({0, 255, 0, 128});
    const auto hole = solid({0, 255, 0, 127});
    std::vector<Draw> draws;
    const auto add = [&](Texture texture, Blend blend, float z, std::uint32_t x = 0, std::uint32_t y = 0,
                         std::uint32_t w = 0, std::uint32_t h = 0) {
        auto& d = draws.emplace_back();
        d.vertices = vb;
        d.indices = ib;
        d.texture = texture;
        d.vertex_offset = 1;
        d.first_index = 3;
        d.index_count = 3;
        d.blend = blend;
        d.x = x;
        d.y = y;
        d.width = w;
        d.height = h;
        d.transform[0] = d.transform[5] = d.transform[10] = d.transform[15] = 1;
        d.transform[14] = z;
    };
    Capture capture;
    const auto scene = [&] {
        REQUIRE(window.poll_events());
        std::uint32_t w = 0, h = 0;
        window.framebuffer_size(w, h);
        draws.clear();
        add(blue, Blend::Opaque, 0.5f);
        add(red, Blend::Opaque, 0.75f);
        add(hole, Blend::Cutout, 0.125f);
        add(half_red, Blend::Alpha, 0.25f, 0, 0, w / 2, h / 2);
        // Alpha must leave depth alone. This green fragment is farther away than red.
        add(half_green, Blend::Additive, 0.375f, 0, 0, w / 4, h / 2);
        add(half_green, Blend::Cutout, 0.25f, 0, h / 2, w / 2, h);
        add(red, Blend::Opaque, 0.375f, 0, h / 2, w / 2, h);
        add(half_red, Blend::Overlay, 0.875f, w / 2, h / 2, w, h);
        capture.present(window, *device, draws);
        REQUIRE(capture.w == w);
        REQUIRE(capture.h == h);
        capture.check(w / 8, h / 4, {128, 128, 127, 255});
        capture.check(3 * w / 8, h / 4, {128, 0, 127, 255});
        capture.check(3 * w / 4, h / 4, {0, 0, 255, 255});
        capture.check(w / 4, 3 * h / 4, {0, 255, 0, 128});
        capture.check(3 * w / 4, 3 * h / 4, {128, 0, 127, 255});
    };
    scene();
    {
        // Wrap to (0.5, 0.25), halfway between white and magenta on the top row.
        // The sample halves the green channel after the vertex lighting.
        constexpr std::array<std::uint8_t, 16> pixels{
            255, 255, 255, 255, 255, 0, 255, 255,
            0, 255, 0, 255, 0, 0, 0, 255,
        };
        const auto atlas = device->texture(2, 2, std::as_bytes(std::span(pixels)));
        auto lit = vertices;
        for (auto& v : lit) {
            v.u = 1.5f;
            v.v = -0.75f;
            v.r = 16;
            v.g = 32;
            v.b = 48;
            v.a = 191;
            v.nx = 1.0f / 3;
            v.ny = v.nz = 2.0f / 3;
            v.sky = 0.5f;
        }
        const auto mesh = device->vertices(lit);
        const auto w = capture.w, h = capture.h;
        draws.clear();
        for (std::uint32_t i = 0; i < 4; ++i) {
            add(atlas, Blend::Opaque, 0.5f, i % 2 * (w / 2), i / 2 * (h / 2), (w + 1) / 2, (h + 1) / 2);
            auto& draw = draws.back();
            draw.vertices = mesh;
            auto& light = draw.light;
            light[0] = 64.0f / 255; // ambient
            light[4] = 4.0f / 255;
            light[5] = 8.0f / 255;
            light[6] = 12.0f / 255;
            light[9] = 128.0f / 255; // bounce
            light[14] = 256.0f / 255; // directional
            if (i < 2) {
                const float sign = i ? -1.0f : 1.0f;
                light[3] = sign * lit[0].nx;
                light[7] = sign * lit[0].ny;
                light[11] = sign * lit[0].nz;
            } else if (i == 2) {
                light[7] = 0.70710678f;
                light[11] = -light[7];
            } else {
                light[4] = 2.0f;
                light[5] = -1.0f;
                light[6] = 1.0f;
            }
        }
        capture.present(window, *device, draws);
        capture.check(w / 4, h / 4, {52, 52, 60, 191});
        capture.check(3 * w / 4, h / 4, {52, 20, 188, 191});
        capture.check(w / 4, 3 * h / 4, {52, 20, 60, 191});
        capture.check(3 * w / 4, 3 * h / 4, {255, 0, 255, 191});
        device->release(mesh);
        device->release(atlas);
    }
    {
        // A rectangular checker tests the last level after one axis has reached 1.
        // At one repeat per pixel, level zero alone would sample black texel
        // centres. The linear-light average in the generated chain is sRGB 188.
        std::array<std::uint8_t, 8 * 4 * 4> pixels{};
        for (std::size_t i = 0; i < 8 * 4; ++i) {
            const auto value = static_cast<std::uint8_t>(((i + i / 8) & 1u) * 255u);
            pixels[4 * i] = pixels[4 * i + 1] = pixels[4 * i + 2] = value;
            pixels[4 * i + 3] = 255;
        }
        const auto checker = device->material_texture(8, 4, std::as_bytes(std::span(pixels)));
        const auto w = capture.w, h = capture.h;
        auto repeated = vertices;
        for (auto& v : repeated) {
            v.u = v.u * 2.0f * static_cast<float>(w) + 0.0625f;
            v.v = v.v * 2.0f * static_cast<float>(h) + 0.125f;
        }
        const auto mesh = device->vertices(repeated);
        draws.clear();
        add(checker, Blend::Opaque, 0.5f);
        draws.back().vertices = mesh;
        capture.present(window, *device, draws);
        capture.check(w / 4, h / 4, {188, 188, 188, 255});
        capture.check(3 * w / 4, 3 * h / 4, {188, 188, 188, 255});
        device->release(mesh);
        device->release(checker);
    }
    {
        // Eight texels along V and one along U per pixel. The mipped material
        // should retain the vertical red band and filter the horizontal green
        // band. The same pixels as a one-level UI atlas must remain unblurred.
        std::array<std::uint8_t, 8 * 8 * 4> bands{};
        for (std::size_t i = 0; i < 64; ++i) {
            bands[i * 4] = i % 8 < 4 ? 255 : 0;
            bands[i * 4 + 1] = i / 8 < 4 ? 255 : 0;
            bands[i * 4 + 3] = 255;
        }
        const auto material = device->material_texture(8, 8, std::as_bytes(std::span(bands)));
        const auto image = device->texture(8, 8, std::as_bytes(std::span(bands)));
        auto repeated = vertices;
        for (auto& v : repeated) {
            v.u = v.u * static_cast<float>(capture.w) * 0.25f + 0.1875f;
            v.v = v.v * static_cast<float>(capture.h) * 2.0f - 0.25f;
        }
        const auto mesh = device->vertices(repeated);
        draws.clear();
        add(material, Blend::Opaque, 0.5f);
        add(image, Blend::Overlay, 0.5f, 16, 0, 16, capture.h);
        for (auto& draw : draws) draw.vertices = mesh;
        capture.present(window, *device, draws);
        const auto first = (std::size_t{8} * capture.w + 8) * 4;
        CHECK(capture.pixels[first] > 220);
        CHECK(capture.pixels[first + 1] < 210);
        capture.check(24, 8, {255, 255, 0, 255});
        device->release(material);
        device->release(image);
        device->release(mesh);
    }
    {
        // The target ring, seen from ten units above it. The ground is drawn, then an actor over the right half five
        // units up: the ring lies on the ground and the actor hides it.
        const auto w = capture.w, h = capture.h;
        render::TargetRingView view;
        view.camera = {0, 0, 10};
        view.forward = {0, 0, -1};
        view.near_plane = 1.0f;
        view.far_plane = 100.0f;
        view.view_proj = glm::perspectiveRH_ZO(glm::radians(90.0f), static_cast<float>(w) / static_cast<float>(h),
                                               view.near_plane, view.far_plane) *
                         glm::lookAtRH(view.camera, glm::vec3(0), glm::vec3(0, 1, 0));
        render::TargetRing ring;
        ring.feet = glm::vec3(0);
        ring.radius = 5.0f;
        ring.width = 0.5f;
        ring.color = {1, 0, 0, 1};
        ring.flash = ring.pulse = ring.xray = ring.glow = 0.0f;
        const auto shown = [&](float xray, const Effects* fx) {
            ring.xray = xray;
            render::TargetRingBatch batch;
            batch.add(ring);
            Rings rings;
            render::fill_rings(view, batch, 1, 2, rings);
            draws.clear();
            const float a = 100.0f / 99.0f; // the depth at a distance d: a - a / d
            add(blue, Blend::Opaque, a - a / 10.0f);
            add(blue, Blend::Opaque, a - a / 5.0f, w / 2, 0, w, h);
            if (fx) for (auto& draw : draws) draw.light[15] = 6.0f;
            capture.present(window, *device, draws, fx, &rings);
            CAPTURE(xray);
            CAPTURE(fx != nullptr);
            // The band's middle, straight left and right of the feet.
            const auto reach = h / 4;
            const auto red_at = [&](std::uint32_t x) {
                return static_cast<int>(capture.pixels[(std::size_t{h / 2} * w + x) * 4]);
            };
            if (ring.pattern == 7) {
                // Deadly has a gap opposite the chevron and a bright point a sixteenth of a turn away.
                CHECK(red_at(w / 2 - reach) < 60);
                const auto y = h / 2 + reach * 2 / 5;
                CHECK(capture.pixels[(std::size_t{y} * w + w / 2 - reach) * 4] > 200);
            } else {
                CHECK(red_at(w / 2 - reach) > 200);
            }
            CHECK(red_at(w / 2 - reach / 2) < 60); // inside it
            if (xray > 0.0f) CHECK(red_at(w / 2 + reach) > 40);
            else CHECK(red_at(w / 2 + reach) < 4);
        };
        shown(0.0f, nullptr);
        shown(0.5f, nullptr);
        Effects fx{};
        fx.data[0][2] = 100.0f;
        fx.data[1][2] = fx.data[7][2] = fx.data[8][1] = fx.data[8][2] = 1.0f;
        fx.data[7][0] = 1.0f / static_cast<float>(w);
        fx.data[7][1] = 1.0f / static_cast<float>(h);
        for (auto& channel : fx.data[20]) channel = 1.0f;
        shown(0.0f, &fx);
        ring.pattern = 7;
        shown(0.0f, nullptr);
    }
    {
        // Three plants side by side, their pictures out of order and the draw starting past a plant that is not its
        // own. Each picture has a clear top half, which must show the ground behind.
        const auto w = capture.w, h = capture.h;
        const auto cut = [&](std::array<std::uint8_t, 4> pixel) {
            std::array<std::uint8_t, 2 * 2 * 4> pixels{};
            for (std::size_t i = 8; i < pixels.size(); ++i) pixels[i] = pixel[i % 4];
            return device->texture(2, 2, std::as_bytes(std::span(pixels)));
        };
        std::array pictures{cut({255, 0, 0, 255}), cut({0, 255, 0, 255})};
        std::array<render::FloraPlant, 4> plants{};
        for (std::size_t i = 0; i < plants.size(); ++i) {
            auto& p = plants[i];
            p.position_turn = glm::vec4(3.0f * (static_cast<float>(i) - 2.0f), 0, -2, 0);
            p.size = glm::vec4(2, 4, 0, 0);
            p.color = 0x80808080u;
            p.flags = (i == 2 ? 0u : 1u) | (4u << 8); // green, red, green: the whole picture, one quad
        }
        const render::SceneLighting lighting{};
        render::FloraFrame light{};
        light.classic = glm::vec4(1, 1, 1, 0);
        render::FloraPush push{};
        push.view_proj = glm::orthoRH_ZO(-6.0f, 6.0f, -4.0f, 4.0f, 1.0f, 100.0f) *
                         glm::lookAtRH(glm::vec3(0, -10, 0), glm::vec3(0), glm::vec3(0, 0, 1));
        Flora flora;
        static_assert(sizeof(push) == sizeof(flora.push));
        std::memcpy(flora.push, &push, sizeof(push));
        flora.lighting = &lighting;
        flora.lighting_bytes = sizeof(lighting);
        flora.frame = &light;
        flora.frame_bytes = sizeof(light);
        flora.plants = plants.data();
        flora.plant_count = static_cast<std::uint32_t>(plants.size());
        flora.texture_count = 2;
        std::copy(pictures.begin(), pictures.end(), flora.textures);
        flora.draws[0] = {0, 12, 1, 3, {}};
        flora.draw_count = 1;
        flora.draw_at = 1;
        draws.clear();
        add(blue, Blend::Opaque, 0.9f);
        capture.present(window, *device, draws, nullptr, nullptr, &flora);
        const std::array<std::array<int, 4>, 3> expected{{{0, 255, 0, 255}, {255, 0, 0, 255}, {0, 255, 0, 255}}};
        for (std::uint32_t i = 0; i < 3; ++i) {
            const auto x = (1 + i) * w / 4;
            capture.check(x, 11 * h / 16, expected[i]);
            capture.check(x, 5 * h / 16, {0, 0, 255, 255});
        }
        capture.check(1, 11 * h / 16, {0, 0, 255, 255}); // the plant before the draw's first is not drawn
        for (const auto picture : pictures) device->release(picture);
    }
    const auto modern = [&] {
        REQUIRE(window.poll_events());
        std::uint32_t w = 0, h = 0;
        window.framebuffer_size(w, h);
        Effects fx{};
        auto& env = fx.data;
        env[0][2] = 100.0f; // Eye above the XY plane.
        env[1][2] = 1.0f;
        env[7][0] = 1.0f / static_cast<float>(w);
        env[7][1] = 1.0f / static_cast<float>(h);
        env[8][1] = env[8][2] = 1.0f;
        for (auto& channel : env[20]) channel = 1.0f;
        const auto surface = [&](Texture texture, Blend blend, float z, float kind) -> Draw& {
            add(texture, blend, z);
            draws.back().light[15] = kind;
            return draws.back();
        };
        const auto top_half = [](Draw& draw) {
            draw.transform[5] = 0.5f;
            draw.transform[13] = 0.5f;
        };

        // Keep 2.5 in the HDR target through the depth test, then expose to 0.5
        // linear (188 sRGB). The overlay blends in display space after the post.
        draws.clear();
        env[7][2] = 0.2f;
        surface(blue, Blend::Opaque, 0.25f, 6.0f);
        surface(red, Blend::Opaque, 0.75f, 1.0f);
        add(half_red, Blend::Overlay, 0.875f, w / 2, 0, w, h);
        constexpr float clear[]{0, 0, 0, 1};
        CHECK_FALSE(device->present(0, h, draws, clear, {}, &fx));
        capture.present(window, *device, draws, &fx);
        REQUIRE(capture.w == w);
        REQUIRE(capture.h == h);
        capture.check(w / 4, h / 2, {0, 0, 188, 255});
        capture.check(3 * w / 4, h / 2, {128, 0, 94, 255});

        // At the bottom of a distant ridge the sky has faded into the
        // haze completely. Even in a storm the seam keeps that colour.
        draws.clear();
        env[49][2] = 1.0f;
        env[49][3] = 1.0f;
        env[5][1] = 1.0f;
        env[7][2] = 1.0f;
        surface(blue, Blend::Opaque, 0.25f, 13.0f);
        capture.present(window, *device, draws, &fx);
        capture.check(w / 2, h / 2, {0, 255, 0, 255});
        env[49][2] = env[49][3] = env[5][1] = 0.0f;

        // Two cutouts straddle the alpha threshold. Between them are adjacent
        // opaque ranges with different textures. Only the second range has a
        // real triangle, and its texture must not affect either cutout.
        draws.clear();
        fx.shadow_count = 4;
        fx.shadow_size = 64;
        env[1][3] = 1.0f / 64.0f;
        env[2][0] = env[2][1] = env[2][2] = 1.0f;
        env[7][2] = 1.0f;
        env[12][0] = 1.0f;
        for (int c = 0; c < 4; ++c) {
            env[10][c] = static_cast<float>(c + 1);
            env[52 + 3 * c][0] = env[53 + 3 * c][1] = 1.0f;
            env[54 + 3 * c][3] = 0.625f;
        }
        add(half_red, Blend::Cutout, 0.25f, 16, 0, 16, 16);
        add(blue, Blend::Opaque, 0.25f, 0, 0, 16, 16);
        draws.back().first_index = 0;
        add(hole, Blend::Opaque, 0.25f, 0, 0, 16, 16);
        add(hole, Blend::Cutout, 0.125f, 0, 0, 32, 32);
        surface(blue, Blend::Opaque, 0.625f, 5.0f);
        capture.present(window, *device, draws, &fx);
        capture.check(w / 4, h / 4, {0, 0, 0, 255}); // Negative view depth still selects tile zero.
        capture.check(w / 2, h / 4, {0, 0, 0, 255});
        capture.check(w - 1, h / 4, {0, 0, 0, 255}); // Shadow filter taps must stop before the empty right tile.
        capture.check(w / 2, 3 * h / 4, {0, 0, 255, 255});

        // View depth is now world.x + 1. Each tile casts into a different
        // horizontal band, with its own X projection centred on the test ray.
        // The last ray is beyond all splits but still projects into tile 3.
        draws.clear();
        fx.shadow_count = 4;
        env[0][0] = -1.0f;
        for (std::uint32_t c = 0; c < 4; ++c) {
            env[10][c] = c == 3 ? 1.75f : 0.4f * static_cast<float>(c + 1);
            auto& row = env[52 + 3 * c];
            row[0] = c == 3 ? 0.5f : 2.0f;
            row[3] = row[0] * (0.8f - 0.4f * static_cast<float>(c));
            add(red, Blend::Opaque, 0.25f, 32 * (c % 2) + 8, 32 * (c / 2) + 8 * c, 16, 8);
        }
        surface(blue, Blend::Opaque, 0.625f, 5.0f);
        capture.present(window, *device, draws, &fx);
        for (std::uint32_t x = 0; x < 5; ++x)
            for (std::uint32_t y = 0; y < 4; ++y)
                capture.check((2 * x + 1) * w / 10, (2 * y + 1) * h / 8, {0, 0, x == y ? 0 : 255, 255});
        env[0][0] = 0.0f;

        // Look straight down on unlit water. Reflection contributes 2% of
        // linear blue above the centre and red below (39 sRGB). The mirror
        // uses its own depth buffer, with the blue draw closer than red.
        draws.clear();
        fx.shadow_count = 0;
        fx.reflection_count = 2;
        env[1][3] = 0.0f;
        env[2][0] = env[2][1] = env[2][2] = 0.0f;
        env[6][1] = 1.0f;
        env[14][0] = env[15][1] = env[17][3] = 1.0f;
        top_half(surface(blue, Blend::Opaque, 0.25f, 17.0f));
        surface(red, Blend::Opaque, 0.75f, 17.0f);
        surface(blue, Blend::Opaque, 0.5f, 3.0f);
        capture.present(window, *device, draws, &fx);
        capture.check(w / 2, h / 4, {0, 0, 39, 255});
        capture.check(w / 2, 3 * h / 4, {39, 0, 0, 255});

        // A pass can disappear on the next frame without reusing stale pixels.
        fx.reflection_count = 0;
        env[6][1] = 0.0f;
        capture.present(window, *device, std::span(draws).last(1), &fx);
        capture.check(w / 2, h / 4, {0, 0, 0, 255});

        // From below, overhead sky reaches the eye through Snell's window.
        // At a grazing angle there is total internal reflection instead.
        env[0][2] = -100.0f;
        env[3][2] = 0.25f;
        capture.present(window, *device, std::span(draws).last(1), &fx);
        capture.check(w / 2, h / 2, {0, 0, 188, 255});
        env[0][0] = 1000.0f;
        capture.present(window, *device, std::span(draws).last(1), &fx);
        capture.check(w / 2, h / 2, {0, 0, 0, 255});
        env[0][0] = env[3][2] = 0.0f;
        env[0][2] = 100.0f;

        // Sample the black quadrant of a checker. The water retains 70% of
        // the final mip (188 sRGB) before lighting and a 2% Fresnel loss.
        constexpr std::array<std::uint8_t, 16> checks{
            0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0, 0, 0, 255,
        };
        auto fixed = vertices;
        for (auto& v : fixed) v.u = v.v = 0.25f;
        const auto panel = device->vertices(fixed);
        const auto liquid = device->material_texture(2, 2, std::as_bytes(std::span(checks)));
        draws.clear();
        surface(liquid, Blend::Opaque, 0.5f, 3.0f).vertices = panel;
        env[2][3] = 1.0f;
        capture.present(window, *device, draws, &fx);
        capture.check(w / 2, h / 2, {94, 94, 94, 255});
        env[2][3] = 0.0f;
        device->release(panel);
        device->release(liquid);

        // Three additive draws must change shaders even though blending never
        // changes. Look along +Y at an upright green flame and a bright orb.
        render::PortableFx procedural(*device);
        glm::mat4 vp(0.0f);
        vp[0][0] = vp[2][1] = vp[3][3] = 1.0f;
        vp[3][2] = 0.5f;
        const glm::vec3 eye(0, -10, 0);
        render::FireSource flame;
        flame.base = {-0.5f, 0, -0.18f};
        flame.width = 0.5f;
        flame.height = 1.0f;
        flame.tint = {0, 1.5f, 0};
        flame.recolor = 1;
        render::SpellFxPiece orb;
        orb.element = 2; // Magic.
        orb.radius_a = 0.25f;
        draws.clear();
        procedural.append_fires(draws, vp, eye, std::span(&flame, 1));
        procedural.append_spells(draws, vp, eye, std::span(&orb, 1));
        add(red, Blend::Additive, 0.5f, 3 * w / 4, 0, w, h);
        draws.back().light[15] = 6.0f;
        REQUIRE(draws.size() == 3);
        capture.present(window, *device, draws, &fx);
        const auto fire = (std::size_t{h / 2} * w + w / 4) * 4;
        // Turbulence varies across drivers, so check for a bright green centre.
        CHECK(capture.pixels[fire + 1] > 160);
        CHECK(capture.pixels[fire + 1] > capture.pixels[fire]);
        capture.check(w / 2, h / 2, {255, 255, 255, 255});
        capture.check(7 * w / 8, h / 2, {255, 0, 0, 255});
    };
    modern();
    if (name == "dx12" || name == "opengl") {
        const auto w = capture.w, h = capture.h;
        Effects fx{};
        auto& env = fx.data;
        env[7][0] = 1.0f / static_cast<float>(w);
        env[7][1] = 1.0f / static_cast<float>(h);
        env[7][2] = env[8][1] = env[8][2] = 1.0f;
        for (auto& channel : env[20]) channel = 1.0f;
        for (int j = 0; j < 16; j += 5) fx.reprojection[j] = 1;
        // Two unclipped colour fields plus an overlay with a one-pixel
        // scissor. Scaling and AA must leave the UI in display space.
        draws.clear();
        add(blue, Blend::Opaque, 0.75f);
        add(red, Blend::Opaque, 0.5f, 0, 0, w / 2, h);
        add(half_green, Blend::Overlay, 1.0f, w - 2, 2, 1, 1);
        device->set_msaa(1);
        const auto check_fields = [&] {
            capture.present(window, *device, draws, &fx);
            capture.check(w / 4, h / 2, {255, 0, 0, 255});
            capture.check(3 * w / 4, h / 2, {0, 0, 255, 255});
            capture.check(w - 2, 2, {0, 128, 127, 255});
            capture.check(w - 3, 2, {0, 0, 255, 255});
        };
        for (auto scale : {1.0f, 0.67f}) {
            fx.render_scale = scale;
            for (std::uint32_t preset = 0; preset <= 4; ++preset) {
                fx.smaa = preset;
                check_fields();
            }
        }
        fx.smaa = 0;

        // A slanted edge is mixed only where the scene has several samples, and a flat colour survives a render scale.
        {
            const auto fields = draws;
            draws.clear();
            add(red, Blend::Opaque, 0.5f);
            draws.back().transform[0] = draws.back().transform[5] = 0.5f;
            const auto mixed = [&] {
                capture.present(window, *device, draws, &fx);
                std::uint32_t count = 0;
                for (std::size_t i = 0; i < capture.pixels.size(); i += 4)
                    if (capture.pixels[i] > 30 && capture.pixels[i] < 225) ++count;
                return count;
            };
            fx.render_scale = 1.0f;
            CHECK(mixed() == 0);
            device->set_msaa(4);
            CHECK(mixed() > h / 4);
            device->set_msaa(1);
            fx.render_scale = 0.5f;
            CHECK(mixed() > 0); // the upscale's edge
            capture.check(w / 2, h / 2, {255, 0, 0, 255});
            fx.render_scale = 1.0f;
            draws = fields;
        }
        fx.sharpness = 0.5f;
        fx.temporal = 1;
        fx.jitter[0] = 0.25f;
        check_fields();
        fx.jitter[0] = -0.25f;
        check_fields();
        fx.reset_history = 1;
        std::swap(draws[0].texture, draws[1].texture);
        capture.present(window, *device, draws, &fx);
        capture.check(w / 4, h / 2, {0, 0, 255, 255});
        capture.check(3 * w / 4, h / 2, {255, 0, 0, 255});

        // Full bloom spreads some red beyond the four-tap filter's reach.
        // OpenGL has it only with the native post pass, below.
        fx.temporal = 0;
        fx.render_scale = 1.0f;
        env[7][3] = 1.0f;
        device->set_msaa(4);
        capture.present(window, *device, draws, &fx);
        const auto i = (std::size_t{h / 2} * w + w / 2 - 10) * 4;
        if (name == "dx12") CHECK(capture.pixels[i] > 4);
        CHECK(capture.pixels[i + 2] > 235);
        device->set_msaa(1);

        // Native post works on reversed depth. The red/blue discontinuity
        // exercises both depth directions and must not leak across the UI.
        fx.sharpness = 0;
        env[7][3] = 0;
        std::swap(draws[0].texture, draws[1].texture);
        auto& pp = fx.post;
        pp.depth[0] = 0.01f;
        pp.depth[1] = 1.01f;
        pp.depth[2] = 1;
        pp.depth[3] = 101;
        pp.grade[1] = pp.grade[2] = pp.exposure = 1;
        for (auto& value : pp.mood) value = 1;
        pp.ao[0] = pp.ao[1] = pp.ao[3] = 1;
        pp.ao[2] = 4;
        for (auto count : {1u, 4u}) {
            device->set_msaa(count);
            for (auto flags : {2u, 10u, 74u}) {
                pp.flags = flags;
                check_fields();
            }
        }
        device->set_msaa(1);
        pp.flags = 2;
        pp.grade[3] = 1;
        capture.present(window, *device, draws, &fx);
        // The fields are the other way round by now: blue spreads into the red. The shares add up to one.
        const auto linear = [&](std::size_t channel) {
            return std::pow((static_cast<float>(capture.pixels[i + channel]) / 255.0f + 0.055f) / 1.055f, 2.4f);
        };
        CHECK(linear(2) > 0.05f);
        CHECK(linear(0) > 0.5f);
        CHECK(linear(0) + linear(2) == doctest::Approx(1.0f).epsilon(0.02));
        pp.grade[3] = 0;
        pp.flags = 138; // AO term only. Unoccluded surfaces are white.
        capture.present(window, *device, draws, &fx);
        capture.check(w / 4, h / 2, {255, 255, 255, 255});
        capture.check(3 * w / 4, h / 2, {255, 255, 255, 255});
        pp.flags = 74;
        pp.horizons = 1;
        fx.temporal = 1;
        fx.render_scale = 0.67f;
        check_fields();
        fx.temporal = 0;
        fx.render_scale = 1;
        pp = {};

        // Look up through an overcast sky. Validate the compute output,
        // toggling, a history reset and the clear atmosphere independently.
        env[7][3] = 0;
        fx.sharpness = 0;
        auto& sky = fx.clouds;
        sky.inverse_view_proj[0] = sky.inverse_view_proj[5] = sky.inverse_view_proj[15] = 1;
        sky.inverse_view_proj[10] = -1;
        sky.inverse_view_proj[14] = 1;
        sky.inverse_view_proj[11] = 1;
        sky.to_light[2] = 1;
        sky.atmosphere[0][0] = sky.atmosphere[0][2] = sky.atmosphere[0][3] = 1;
        sky.atmosphere[3][2] = -1;
        sky.params[0] = sky.params[1] = sky.ambient[3] = 1;
        for (int j = 0; j < 3; ++j) sky.ambient[j] = sky.light[j] = 0.3f;
        capture.present(window, *device, {}, &fx);
        const auto clear_sky = capture.pixels;
        const auto centre = (std::size_t{h / 2} * w + w / 2) * 4;
        CHECK(clear_sky[centre + 2] > 10);
        sky.extent[0] = 73;
        sky.extent[1] = 51;
        sky.extent[2] = 128;
        capture.present(window, *device, {}, &fx);
        const auto cloudy = capture.pixels;
        CHECK(cloudy != clear_sky);
        fx.reset_history = 0;
        sky.last_view_proj[0] = sky.last_view_proj[5] = sky.last_view_proj[11] = 1;
        capture.present(window, *device, {}, &fx);
        sky.ambient[3] = 0;
        fx.reset_history = 1;
        capture.present(window, *device, {}, &fx);
        CHECK(capture.pixels == clear_sky);
        sky.extent[0] = 0;
        capture.present(window, *device, {}, &fx);
        CHECK(capture.pixels == clear_sky);
    }
    if (name == "dx12" || name == "opengl") {
        const auto w = capture.w, h = capture.h, x = (w / 2) & ~1u, y = h / 2;
        Effects fx{};
        auto& env = fx.data;
        env[0][2] = 100000.0f;
        env[7][0] = 1.0f / static_cast<float>(w);
        env[7][1] = 1.0f / static_cast<float>(h);
        env[7][2] = env[8][1] = env[8][2] = 1.0f;
        for (auto& channel : env[20]) channel = 1.0f;
        env[48][0] = -1.0f;
        env[48][1] = -0.5f; // View depth = 0.5 / (1 - depth).
        auto wide = vertices;
        for (auto& v : wide) {
            v.x *= 1024;
            v.y *= 1024;
        }
        const auto plane = device->vertices(wide);
        const auto water = [&] {
            // The footprint is larger than every ripple, so the water is level.
            add(blue, Blend::Opaque, 0.5f);
            auto& d = draws.back();
            d.vertices = plane;
            d.transform[0] = d.transform[5] = 1.0f / 1024.0f;
            d.light[15] = 3.0f;
        };
        // Classic lakes such as Oasis have two coincident sheets. Their
        // draw order must not put dark rectangles into the lit surface.
        auto sheet = [&](float normal) {
            auto mesh = wide;
            for (auto& v : mesh) {
                v.nz = normal;
                v.sky = 1.0f;
            }
            return device->vertices(mesh);
        };
        const auto up = sheet(1.0f), down = sheet(-1.0f);
        env[3][2] = 1.0f;
        draws.clear();
        water();
        draws.back().vertices = up;
        water();
        draws.back().vertices = down;
        draws.back().width = x;
        draws.back().height = h;
        capture.present(window, *device, draws, &fx);
        capture.check(w / 4, y, {0, 0, 185, 255});
        capture.check(3 * w / 4, y, {0, 0, 185, 255});
        env[3][2] = 0.0f;
        device->release(up);
        device->release(down);
        for (const auto samples : {1u, 4u}) {
            CAPTURE(samples);
            device->set_msaa(samples);
            // The water arrives first. Both opaque panels must be visible
            // through 31 units of water, with red absorbed faster than blue.
            draws.clear();
            water();
            add(red, Blend::Opaque, 0.984375f, 0, 0, x, h);
            add(blue, Blend::Opaque, 0.984375f, x, 0, w, h);
            add(red, Blend::Opaque, 0.25f, 0, 0, w, y);
            add(half_green, Blend::Additive, 0.125f, x, 0, w, y);
            capture.present(window, *device, draws, &fx);
            capture.check(w / 4, 3 * h / 4, {57, 0, 0, 255});
            capture.check(3 * w / 4, 3 * h / 4, {0, 0, 214, 255});
            capture.check(w / 4, h / 4, {255, 0, 0, 255});
            capture.check(3 * w / 4, h / 4, {255, 188, 0, 255});
        }
        // Keep the touching shore clear. Only the rising bank in the next
        // pixel receives foam, not the flat shallow floor farther right.
        draws.clear();
        env[2][3] = 1.0f;
        add(red, Blend::Opaque, 0.5f, 0, 0, x + 1, h);
        add(red, Blend::Opaque, 0.75f, x + 1, 0, w, h);
        water();
        const auto green = (std::size_t{y} * w + x + 1) * 4 + 1;
        // Distant water suppresses foam beyond 3000 world units.
        capture.present(window, *device, draws, &fx);
        CHECK(capture.pixels[green] == 0);
        env[0][2] = 1000.0f;
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {255, 0, 0, 255});
        CHECK(capture.pixels[green] > 40);
        CHECK(capture.pixels[green + 16] == 0);
        env[0][2] = 100000.0f;
        env[2][3] = 0.0f;

        // Open air in the mirror leaves the water's sky reflection in
        // place. A reflected direction on screen sees the real sky instead.
        draws.clear();
        fx.reflection_count = 1;
        env[6][1] = env[17][3] = 1.0f;
        env[14][0] = env[15][1] = 1.0f / 1024.0f;
        env[5][0] = 1.0f;
        add(blue, Blend::Opaque, 0.75f);
        draws.back().light[15] = 23.0f;
        water();
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {39, 0, 0, 255});
        // The black clear colour at sky depth is still a valid reflection
        // even though the material's fallback remains red.
        draws.back().transform[11] = 1.0f;
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {0, 0, 0, 255});
        env[5][0] = 0.0f;

        // The red planar mirror is the fallback. Project the reflected ray
        // away from the scene, then into a blue surface two units deep.
        draws.clear();
        add(red, Blend::Opaque, 0.25f);
        add(blue, Blend::Opaque, 0.75f);
        water();
        draws.back().transform[11] = -1.0f;
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {39, 0, 251, 255});
        draws.back().transform[11] = 1.0f;
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {0, 0, 254, 255});
        device->release(plane);

        // A near surface refracts a stationary striped floor over time.
        fx.reflection_count = 0;
        env[6][1] = 0.0f;
        env[0][2] = 10.0f;
        constexpr std::array<std::uint8_t, 8> stripes{255, 0, 0, 255, 0, 255, 0, 255};
        const auto pattern = device->texture(2, 1, std::as_bytes(std::span(stripes)));
        auto repeated = vertices;
        for (auto& v : repeated) v.u *= static_cast<float>(w);
        const auto floor = device->vertices(repeated);
        draws.clear();
        add(pattern, Blend::Opaque, 0.984375f);
        draws.back().vertices = floor;
        add(blue, Blend::Alpha, 0.5f);
        draws.back().light[15] = 3.0f;
        capture.present(window, *device, draws, &fx);
        const auto still = capture.pixels;
        env[0][3] = 1.0f;
        capture.present(window, *device, draws, &fx);
        std::size_t shifted = 0;
        for (std::size_t i = 0; i < still.size(); i += 4)
            if (std::abs(int(still[i]) - int(capture.pixels[i])) > 5) ++shifted;
        CHECK(shifted > std::size_t{w} * h / 20);
        device->release(floor);
        device->release(pattern);
    }
    if (name == "dx12") {
        const auto w = capture.w, h = capture.h, x = w / 2, y = h / 2;
        Effects fx{};
        auto& env = fx.data;
        env[7][0] = 1.0f / static_cast<float>(w);
        env[7][1] = 1.0f / static_cast<float>(h);
        env[7][2] = env[8][1] = env[8][2] = 1.0f;
        for (auto& channel : env[20]) channel = 1.0f;
        // The near red edge covers the right half of a pixel. The farther
        // blue draw must still pass depth on exactly the uncovered samples.
        draws.clear();
        add(red, Blend::Opaque, 0.25f);
        draws.back().transform[12] = (2.0f * static_cast<float>(x) + 0.9f) / static_cast<float>(w);
        add(blue, Blend::Opaque, 0.5f);
        for (auto& draw : draws) draw.light[15] = 1.0f;
        for (const auto samples : {2u, 1u, 4u}) {
            CAPTURE(samples);
            device->set_msaa(samples);
            capture.present(window, *device, draws);
            if (samples == 1) capture.check(x, y, {255, 0, 0, 255});
            else capture.check(x, y, {128, 0, 128, 255});
            capture.present(window, *device, draws, &fx);
            // HDR resolves in linear space before encoding, not after.
            if (samples == 1) capture.check(x, y, {255, 0, 0, 255});
            else capture.check(x, y, {188, 0, 188, 255});
        }
        // A second edge between the first and second 4x sample locations.
        draws.front().transform[12] = (2.0f * static_cast<float>(x) + 0.4f) / static_cast<float>(w);
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {225, 0, 137, 255});

        // A filtered cutout edge through the pixel centre has the same
        // half coverage, including the depth that occludes the blue draw.
        auto ramp = vertices;
        ramp[1].a = ramp[3].a = 0;
        const auto mesh = device->vertices(ramp);
        auto& front = draws.front();
        front.blend = Blend::Cutout;
        front.vertices = mesh;
        front.transform[0] = 0.5f;
        front.transform[12] = (2.0f * static_cast<float>(x) + 1.0f) / static_cast<float>(w) - 1.5f;
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {188, 0, 188, 255});
        device->release(mesh);

        // A depth step crosses three of the four contact-occlusion taps.
        // The near and far view distances are 2/3 and 1 respectively.
        draws.clear();
        add(red, Blend::Opaque, 0.5f);
        add(blue, Blend::Opaque, 0.25f, x + 3, 0, w, h);
        for (auto& draw : draws) draw.light[15] = 1.0f;
        env[48][0] = -1.0f;
        env[48][1] = -0.5f;
        env[48][2] = 1.0f;
        capture.present(window, *device, draws, &fx);
        capture.check(x, y, {212, 0, 0, 255});
        capture.check(x - 15, y, {255, 0, 0, 255});
        // Keep 4x active through resize, reflection, ImGui and device recreation.
    }
    const auto before = capture.w;
    window.set_mode(platform::WindowMode::Windowed, {415, 275});
    modern();
    CHECK(capture.w != before);
    scene();
    {
        ui::ImGuiLayer layer(window, *device);
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) {
                device->restart(false);
                layer.set_min_text_size(20.0f);
                modern();
                scene();
            }
            draws.clear();
            add(blue, Blend::Opaque, 0.25f);
            layer.new_frame();
            const ImVec2 size = ImGui::GetIO().DisplaySize;
            auto* list = ImGui::GetForegroundDrawList();
            list->PushClipRect({0, 0}, {size.x / 2, size.y / 2});
            list->AddRectFilled({0, 0}, size, IM_COL32(0, 255, 0, 255));
            list->PopClipRect();
            list->AddImage(ImTextureRef(red.id), {size.x / 2, size.y / 2}, size);
            list->AddText({4, size.y / 2}, IM_COL32_WHITE, "Renderer");
            layer.render(draws);
            REQUIRE(draws.size() >= 3);
            capture.present(window, *device, draws);
            capture.check(capture.w / 4, capture.h / 4, {0, 255, 0, 255});
            capture.check(3 * capture.w / 4, capture.h / 4, {0, 0, 255, 255});
            capture.check(3 * capture.w / 4, 3 * capture.h / 4, {255, 0, 0, 255});
        }
    }
    device->release(vb);
    device->release(ib);
    for (auto texture : {blue, red, half_red, half_green, hole}) device->release(texture);
    capture.present(window, *device, {});
    capture.check(capture.w / 2, capture.h / 2, {0, 0, 0, 255});
}

TEST_CASE("Portable renderer GPU: the module's own zone, object and particle passes"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_RENDERER"))) {
    using namespace render::rhi;
    const auto* selected = std::getenv("HAILSTONE_TEST_RENDERER");
    if (!selected) return;
    const std::string_view name = selected;
    CAPTURE(name);
    test::ScratchDir profile("renderer_gpu_passes");
    struct RestorePaths {
        ~RestorePaths() {
            core::file_writer().flush();
            platform::set_data_dir_for_tests({});
        }
    } restore;
    platform::set_data_dir_for_tests(profile.path());
    render::RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.portable());
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.width = 320;
    desc.height = 240;
    desc.hidden = true;
    platform::Window window(choice.window(desc));
    auto device = choice.start(window, false, std::getenv("HAILSTONE_TEST_RENDERER_VALIDATE") != nullptr);
    // OpenGL has all three: a lost feature bit must fail here, not skip the checks.
    if (name == "opengl") {
        REQUIRE(device->draws_zone());
        REQUIRE(device->draws_objects());
        REQUIRE(device->draws_particles());
    }

    const auto solid = [&](std::array<std::uint8_t, 4> pixel) {
        return device->texture(1, 1, std::as_bytes(std::span(pixel)));
    };
    const auto white = solid({255, 255, 255, 255});
    const auto red = solid({255, 0, 0, 255});

    // The first frame's size, for the effects' inverse screen size.
    Capture capture;
    capture.present(window, *device, {});
    const auto w = capture.w, h = capture.h;
    Effects fx{};
    auto& env = fx.data;
    env[0][2] = 100.0f;
    env[1][2] = 1.0f;
    env[7][0] = 1.0f / static_cast<float>(w);
    env[7][1] = 1.0f / static_cast<float>(h);
    env[7][2] = env[8][1] = env[8][2] = 1.0f;
    for (auto& channel : env[20]) channel = 1.0f;

    if (device->draws_zone()) {
        std::array<render::ZoneGpuVertex, 4> vertices{};
        for (std::size_t i = 0; i < 4; ++i) {
            auto& v = vertices[i];
            v.position = {corners[i][0], corners[i][1], 0.5f};
            v.set_normal({0, 0, 1});
            v.color = v.color2 = 0xffffffffu;
        }
        const render::ZoneGpuInstance identity{};
        const std::array<Texture, 2> pictures{white, red};
        Zone zone{};
        zone.vertices = device->raw(std::as_bytes(std::span(vertices)));
        zone.instances = device->raw(std::as_bytes(std::span(&identity, 1)));
        zone.indices = device->indices(quad_indices);
        zone.textures = pictures.data();
        zone.texture_count = static_cast<std::uint32_t>(pictures.size());
        struct Scene {
            glm::mat4 view_proj{1.0f};
            glm::vec4 fog_color{0.0f}, fog{0.0f, 1.0f, 0.0f, 0.0f}, camera_pos{0.0f, 0.0f, 10.0f, 1.0f};
            render::SceneLighting lighting{};
        } scene;
        zone.scene = &scene;
        zone.scene_bytes = sizeof(scene);
        ZoneRun run{};
        run.index_count = 6;
        render::ZonePush push{};
        push.tex.x = 1;
        push.tex2.z = 3; // zone.frag kUnlit | kNoFog: the texture's own colour
        push.params = {0.0f, 1.0f, 0.0f, 0.0f};
        std::memcpy(run.push, &push, sizeof(push));
        zone.runs = &run;
        zone.run_count = 1;
        zone.opaque = {0, 1};
        for (const bool modern : {true, false}) {
            CAPTURE(modern);
            scene.lighting.params.x = modern ? 1.0f : 0.0f;
            // Each winding rule against each winding: only a front face shows.
            for (const std::uint32_t front_ccw : {0u, 1u}) {
                for (const std::uint32_t first : {kCounterClockwise, kClockwise}) {
                    CAPTURE(front_ccw);
                    CAPTURE(first);
                    run.front_ccw = front_ccw;
                    run.first_index = first;
                    capture.present(window, *device, {}, modern ? &fx : nullptr, nullptr, nullptr, &zone);
                    const bool front = (first == kCounterClockwise) == (front_ccw != 0);
                    capture.near(w / 2, h / 2, {front ? 255 : 0, 0, 0});
                }
            }
        }

        // The planar reflection, seen in level water drawn over the whole screen. The mirror's matrix turns the
        // picture over, and so the winding with it: a wall's front in the world must still be what it shows.
        Effects mirrored = fx;
        auto& m = mirrored.data;
        m[6][1] = 1.0f;
        m[14][0] = m[15][1] = m[17][3] = 1.0f;
        const std::array<Vertex, 4> surface{{
            {-1, -1, 0, 0, 0, 255, 255, 255, 255},
            { 1, -1, 0, 1, 0, 255, 255, 255, 255},
            { 1,  1, 0, 1, 1, 255, 255, 255, 255},
            {-1,  1, 0, 0, 1, 255, 255, 255, 255},
        }};
        const auto surface_vertices = device->vertices(surface);
        const auto blue = solid({0, 0, 255, 255});
        Draw water{};
        water.vertices = surface_vertices;
        water.indices = zone.indices;
        water.texture = blue;
        water.index_count = 6;
        water.transform[0] = water.transform[5] = water.transform[10] = water.transform[15] = 1;
        water.transform[14] = 0.5f;
        water.light[15] = 3.0f;
        struct MirrorPush {
            glm::mat4 view_proj{1.0f};
            glm::vec4 plane_slot{0.0f, 1.0f, 0.0f, 0.0f}; // the water's height, the texture's slot
            glm::vec4 daylight{4.0f, 4.0f, 4.0f, 0.0f};
        } mirror_push;
        mirror_push.view_proj[1][1] = -1.0f;
        std::memcpy(run.push, &mirror_push, sizeof(mirror_push));
        zone.opaque = {};
        zone.mirror = {0, 1};
        scene.lighting.params.x = 1.0f;
        run.front_ccw = 1;
        for (const std::uint32_t first : {kCounterClockwise, kClockwise}) {
            CAPTURE(first);
            run.first_index = first;
            capture.present(window, *device, std::span(&water, 1), &mirrored, nullptr, nullptr, &zone);
            // zone_mirror.frag lights the red to 0.76 (daylight 4, a white vertex colour), and water looked straight
            // down on reflects 2% of it: 33 in sRGB.
            capture.near(w / 2, h / 2, {first == kCounterClockwise ? 33 : 0, 0, 0}, 4);
        }
        device->release(surface_vertices);
        device->release(blue);
        for (const auto buffer : {zone.vertices, zone.instances, zone.indices}) device->release(buffer);
    }

    if (device->draws_objects()) {
        struct ModelVertex {
            float position[3], normal[3], uv[2];
            std::uint32_t tangent;
        };
        static_assert(sizeof(ModelVertex) == Objects::kVertexBytes);
        std::array<ModelVertex, 4> vertices{};
        for (std::size_t i = 0; i < 4; ++i)
            vertices[i] = {{corners[i][0], corners[i][1], 0.0f}, {0, 0, 1}, {0.5f, 0.5f}, 0};
        const auto vb = device->raw(std::as_bytes(std::span(vertices)));
        const auto ib = device->indices(quad_indices);
        // Three placements: left, middle, right, each a fifth of the screen's height and width across.
        std::array<glm::mat4, 3> matrices{};
        for (std::size_t i = 0; i < 3; ++i)
            matrices[i] = glm::scale(glm::translate(glm::mat4(1.0f), {0.6f * (static_cast<float>(i) - 1.0f), 0, 0.5f}),
                                     {0.2f, 0.2f, 1.0f});
        const std::array<Texture, 2> pictures{white, red};
        std::array<render::rhi::ObjectPart, 3> parts{};
        for (std::uint32_t i = 0; i < 3; ++i) {
            auto& part = parts[i];
            part.vertices = vb;
            part.indices = ib;
            part.index_count = 6;
            part.front_ccw = 1;
            render::ObjectPush push{};
            push.view_proj = glm::mat4(1.0f);
            push.fog = {0.0f, 1.0f, 0.0f, 1.0f};
            push.texture = 1;
            push.instance = i;
            push.flags = 3; // object.frag: unlit, no fog
            static_assert(sizeof(push) == sizeof(part.push));
            std::memcpy(part.push, &push, sizeof(push));
        }
        // The left one faces the camera, the other two away; the right one is drawn from both sides.
        parts[1].first_index = parts[2].first_index = kClockwise;
        parts[2].two_sided = 1;
        render::SceneLighting lighting{};
        Objects objects{};
        objects.matrices = matrices.data();
        objects.matrix_bytes = sizeof(matrices);
        objects.lighting = &lighting;
        objects.lighting_bytes = sizeof(lighting);
        objects.textures = pictures.data();
        objects.texture_count = static_cast<std::uint32_t>(pictures.size());
        objects.parts = parts.data();
        objects.part_count = static_cast<std::uint32_t>(parts.size());
        objects.opaque = {0, objects.part_count};
        for (const bool modern : {true, false}) {
            CAPTURE(modern);
            lighting.params.x = modern ? 1.0f : 0.0f;
            capture.present(window, *device, {}, modern ? &fx : nullptr, nullptr, nullptr, nullptr, &objects);
            capture.near(w / 5, h / 2, {255, 0, 0});
            capture.near(w / 2, h / 2, {0, 0, 0});
            capture.near(4 * w / 5, h / 2, {255, 0, 0});
            // Each sits where its matrix put it, not over the whole screen.
            capture.near(w / 5, h / 8, {0, 0, 0});
            capture.near(7 * w / 20, h / 2, {0, 0, 0});
        }
        device->release(vb);
        device->release(ib);
    }

    if (device->draws_particles()) {
        // Ten textures in one stream, two more than a batch of the module's holds.
        constexpr std::array<std::array<std::uint8_t, 4>, 10> colors{{
            {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}, {255, 0, 255, 255},
            {0, 255, 255, 255}, {255, 255, 255, 255}, {255, 128, 0, 255}, {128, 0, 255, 255}, {0, 255, 128, 255},
        }};
        std::array<Texture, 11> pictures{};
        pictures[0] = white;
        for (std::size_t i = 0; i < colors.size(); ++i) pictures[i + 1] = solid(colors[i]);
        std::vector<render::ParticleVertex> vertices;
        const auto quad = [&](float x, float y, float half, std::uint32_t slot) {
            for (const auto i : {0, 1, 2, 0, 2, 3}) {
                const auto& c = corners[static_cast<std::size_t>(i)];
                auto& v = vertices.emplace_back();
                v.position = {x + c[0] * half, y + c[1] * half, 0.5f};
                v.uv = {0.5f, 0.5f};
                v.color = glm::vec4(1.0f);
                v.texture = slot;
                v.shade = glm::vec4(1.0f);
                v.haze = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            }
        };
        // Columns of five: slots 1..5 across the top, 6..10 across the bottom. Then, in the second batch, the last
        // texture over the first quad (drawn later, so in front) and the second texture again in a place of its own.
        const auto column = [](std::uint32_t i) { return -0.8f + 0.4f * static_cast<float>(i % 5); };
        for (std::uint32_t i = 0; i < 10; ++i) quad(column(i), i < 5 ? 0.5f : -0.5f, 0.15f, i + 1);
        quad(column(0), 0.5f, 0.07f, 10);
        quad(0.0f, 0.0f, 0.1f, 2);
        ParticleRun run{0, static_cast<std::uint32_t>(vertices.size()), 0};
        Particles particles{};
        particles.vertices = vertices.data();
        particles.vertex_count = run.count;
        particles.runs = &run;
        particles.run_count = 1;
        particles.textures = pictures.data();
        particles.texture_count = static_cast<std::uint32_t>(pictures.size());
        particles.stream_count = 1;
        particles.streams[0].run_count = 1;
        render::ParticlePush push{};
        const auto column_x = [&](std::uint32_t i) { return (2 * (i % 5) + 1) * w / 10; };
        for (const bool modern : {true, false}) {
            CAPTURE(modern);
            // The depth terms put the quads far from the eye and the empty scene behind them: no soft fade.
            push.screen = {0.0f, 50.0f, 1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h)};
            push.params.x = modern ? 1.0f : 0.0f;
            static_assert(sizeof(push) == sizeof(particles.streams[0].push));
            std::memcpy(particles.streams[0].push, &push, sizeof(push));
            run.pass = modern ? 0 : 1;
            capture.present(window, *device, {}, modern ? &fx : nullptr, nullptr, nullptr, nullptr, nullptr,
                            &particles);
            const auto rgb = [&](std::size_t i) {
                return std::array<int, 3>{colors[i][0], colors[i][1], colors[i][2]};
            };
            for (std::uint32_t i = 0; i < 10; ++i) {
                CAPTURE(i);
                // The first quad's centre is under the overlay: look at its rim.
                const auto x = column_x(i) - (i == 0 ? w / 18 : 0);
                capture.near(x, i < 5 ? h / 4 : 3 * h / 4, rgb(i));
            }
            capture.near(column_x(0), h / 4, rgb(9));
            capture.near(w / 2, h / 2, rgb(1));
        }
        for (std::size_t i = 1; i < pictures.size(); ++i) device->release(pictures[i]);
    }
    device->release(white);
    device->release(red);
}

TEST_CASE("Portable renderer GPU: the module's own characters, lamp shadows, kept HUD and kept cascades"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_RENDERER"))) {
    using namespace render::rhi;
    const auto* selected = std::getenv("HAILSTONE_TEST_RENDERER");
    if (!selected) return;
    const std::string_view name = selected;
    CAPTURE(name);
    test::ScratchDir profile("renderer_gpu_module");
    struct RestorePaths {
        ~RestorePaths() {
            core::file_writer().flush();
            platform::set_data_dir_for_tests({});
        }
    } restore;
    platform::set_data_dir_for_tests(profile.path());
    render::RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.portable());
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.width = 320;
    desc.height = 240;
    desc.hidden = true;
    platform::Window window(choice.window(desc));
    auto device = choice.start(window, false, std::getenv("HAILSTONE_TEST_RENDERER_VALIDATE") != nullptr);
    // A lost feature bit must fail for OpenGL, not skip the checks.
    if (name == "opengl") {
        REQUIRE(device->draws_actors());
        REQUIRE(device->draws_lamp_shadows());
        REQUIRE(device->caches_hud());
        REQUIRE(device->keeps_shadows());
    }

    const auto solid = [&](std::array<std::uint8_t, 4> pixel) {
        return device->texture(1, 1, std::as_bytes(std::span(pixel)));
    };
    const auto white = solid({255, 255, 255, 255});
    const auto red = solid({255, 0, 0, 255});
    const auto green = solid({0, 255, 0, 255});
    const auto blue = solid({0, 0, 255, 255});
    const auto half_red = solid({255, 0, 0, 128});
    const auto half_green = solid({0, 255, 0, 128});

    const std::array<Vertex, 4> sheet{{
        {-1, -1, 0, 0, 0, 255, 255, 255, 255},
        { 1, -1, 0, 1, 0, 255, 255, 255, 255},
        { 1,  1, 0, 1, 1, 255, 255, 255, 255},
        {-1,  1, 0, 0, 1, 255, 255, 255, 255},
    }};
    const auto sheet_vertices = device->vertices(sheet);
    const auto indices = device->indices(quad_indices);
    // A host draw: a square `half` of the clip space each way round (x, y).
    const auto rect = [&](Texture texture, Blend blend, float x, float y, float half, float z) {
        Draw d{};
        d.vertices = sheet_vertices;
        d.indices = indices;
        d.texture = texture;
        d.index_count = 6;
        d.blend = blend;
        d.transform[0] = d.transform[5] = half;
        d.transform[10] = d.transform[15] = 1;
        d.transform[12] = x;
        d.transform[13] = y;
        d.transform[14] = z;
        return d;
    };

    Capture capture;
    capture.present(window, *device, {});
    auto w = capture.w, h = capture.h;
    // The pixel at a clip space place.
    const auto px = [&](float x) { return static_cast<std::uint32_t>((x + 1.0f) * 0.5f * static_cast<float>(w)); };
    const auto py = [&](float y) { return static_cast<std::uint32_t>((1.0f - y) * 0.5f * static_cast<float>(h)); };
    // The environment of the existing case's shadowed surfaces (light[15] == 5): the sun white, one texel of a
    // 64 atlas, every cascade's matrix the identity in x and y, the receiver at depth 0.625.
    const auto effects = [&] {
        Effects fx{};
        auto& env = fx.data;
        env[0][2] = 100.0f;
        env[1][2] = 1.0f;
        env[7][0] = 1.0f / static_cast<float>(w);
        env[7][1] = 1.0f / static_cast<float>(h);
        env[7][2] = env[8][1] = env[8][2] = 1.0f;
        for (auto& channel : env[20]) channel = 1.0f;
        return fx;
    };
    const auto sunlit = [&] {
        Effects fx = effects();
        auto& env = fx.data;
        fx.shadow_size = 64;
        env[1][3] = 1.0f / 64.0f;
        env[2][0] = env[2][1] = env[2][2] = 1.0f;
        env[12][0] = 1.0f;
        for (int c = 0; c < 4; ++c) {
            env[10][c] = 10.0f;
            env[52 + 3 * c][0] = env[53 + 3 * c][1] = 1.0f;
            env[54 + 3 * c][3] = 0.625f;
        }
        return fx;
    };
    auto receiver = rect(blue, Blend::Opaque, 0, 0, 1.0f, 0.625f);
    receiver.light[15] = 5.0f;
    // World to the atlas's top left quarter, cascade 0.
    glm::mat4 to_tile(1.0f);
    to_tile[0][0] = to_tile[1][1] = 0.5f;
    to_tile[3][0] = -0.5f;
    to_tile[3][1] = 0.5f;

    if (!device->draws_actors()) {
        MESSAGE("No module characters: character and lamp shadow checks skipped");
    } else {
        using render::ActorPush;
        using render::ActorVertex;
        using render::ActorView;
        static_assert(sizeof(ActorVertex) == Actors::kVertexBytes && sizeof(ActorView) == Actors::kViewBytes);
        constexpr std::uint32_t kUnlitNoFog = 4096 + 8192; // actor.frag's material flags
        // A square of `half` round the origin at height z, its u from 0 to 1, following bone `bone`.
        const auto mesh = [&](float half, float z, std::uint16_t bone) {
            std::array<ActorVertex, 4> v{};
            for (std::size_t i = 0; i < 4; ++i) {
                v[i].position = {corners[i][0] * half, corners[i][1] * half, z};
                v[i].normal = {0, 0, 1};
                v[i].uv = {corners[i][0] * 0.5f + 0.5f, 0.5f};
                v[i].bones = {bone, 0, 0, 0};
                v[i].weights = {1, 0, 0, 0};
            }
            return device->raw(std::as_bytes(std::span(v)));
        };
        const auto small = mesh(0.2f, 0.5f, 0);
        const auto wild = mesh(0.2f, 0.5f, 500);
        // Neither bone leaves the mesh in its bind pose at the middle.
        const std::array<glm::mat4, 2> bones{glm::translate(glm::mat4(1.0f), {-0.5f, 0.4f, 0.0f}),
                                             glm::translate(glm::mat4(1.0f), {0.5f, 0.4f, 0.0f})};
        const std::array<Texture, 3> pictures{
            white, red,
            [&] {
                constexpr std::array<std::uint8_t, 8> cut{255, 0, 0, 0, 0, 255, 0, 255};
                return device->texture(2, 1, std::as_bytes(std::span(cut)));
            }()};
        const auto part = [&](Buffer vertices, std::uint32_t texture, std::uint32_t bone_offset) {
            ActorPart p{};
            p.vertices = vertices;
            p.indices = indices;
            p.index_count = 6;
            p.two_sided = 1;
            ActorPush push{};
            push.texture = texture;
            push.bone_offset = bone_offset;
            push.texture2 = 0xffffu; // no second texture, no normal map
            push.material = {0.0f, 1.0f, static_cast<float>(kUnlitNoFog), 0.0f};
            std::memcpy(p.push, &push, sizeof(push));
            return p;
        };
        const auto set_push = [](ActorPart& p, auto change) {
            ActorPush push{};
            std::memcpy(&push, p.push, sizeof(push));
            change(push);
            std::memcpy(p.push, &push, sizeof(push));
        };
        render::SceneLighting lighting{};
        std::array<ActorView, 1> views{};
        const auto actors_of = [&](std::span<const ActorPart> parts) {
            Actors a{};
            a.bones = bones.data();
            a.bone_bytes = sizeof(bones);
            a.lighting = &lighting;
            a.lighting_bytes = sizeof(lighting);
            a.views = views.data();
            a.view_count = static_cast<std::uint32_t>(views.size());
            a.textures = pictures.data();
            a.texture_count = static_cast<std::uint32_t>(pictures.size());
            a.parts = parts.data();
            a.part_count = static_cast<std::uint32_t>(parts.size());
            a.opaque = {0, a.part_count};
            return a;
        };
        const auto draw = [&](const Actors& a, std::span<const Draw> draws = {}, const Effects* fx = nullptr) {
            capture.present(window, *device, draws, fx, nullptr, nullptr, nullptr, nullptr, nullptr, &a);
        };

        // Each part goes where its bone takes it: left and right of the top, nothing where the bind pose is.
        std::array<ActorPart, 2> pair{part(small, 1, 0), part(small, 0, 1)};
        const auto check_pair = [&] {
            capture.near(px(-0.5f), py(0.4f), {255, 0, 0});
            capture.near(px(0.5f), py(0.4f), {255, 255, 255});
            capture.near(px(0.0f), py(0.0f), {0, 0, 0});
            capture.near(px(0.0f), py(0.4f), {0, 0, 0});
        };
        const Effects plain = effects();
        for (const bool modern : {false, true}) {
            CAPTURE(modern);
            lighting.params.x = modern ? 1.0f : 0.0f;
            draw(actors_of(pair), {}, modern ? &plain : nullptr);
            check_pair();
        }
        lighting.params.x = 0.0f;

        // A bone past the palette is held to its last one.
        const std::array<ActorPart, 1> past{part(wild, 1, 0)};
        draw(actors_of(past));
        capture.near(px(0.5f), py(0.4f), {255, 0, 0});
        capture.near(px(-0.5f), py(0.4f), {0, 0, 0});

        // The clear left half of the picture is cut out, over a background that must show.
        const auto ground = rect(blue, Blend::Opaque, 0, 0, 1.0f, 0.9f);
        std::array<ActorPart, 1> one{part(small, 2, 0)};
        set_push(one[0], [](ActorPush& push) { push.material.x = 0.5f; });
        auto a = actors_of(one);
        a.opaque_at = a.translucent_at = 1;
        draw(a, std::span(&ground, 1));
        capture.near(px(-0.6f), py(0.4f), {0, 0, 255});
        capture.near(px(-0.4f), py(0.4f), {0, 255, 0});

        // Blended and additive parts mix with what is behind them.
        for (const std::uint32_t pass : {1u, 2u}) {
            CAPTURE(pass);
            one[0] = part(small, 1, 0);
            one[0].pass = pass;
            set_push(one[0], [&](ActorPush& push) { push.material.y = pass == 1 ? 0.5f : 1.0f; });
            a = actors_of(one);
            a.opaque = {};
            a.translucent = {0, 1};
            a.translucent_at = 1;
            draw(a, std::span(&ground, 1));
            if (pass == 1) capture.near(px(-0.5f), py(0.4f), {128, 0, 127}, 3);
            else capture.near(px(-0.5f), py(0.4f), {255, 0, 255}, 3);
        }

        // Switch blend functions in one range, then switch back. Each half starts over blue.
        std::array<ActorPart, 3> mixed{part(small, 1, 0), part(small, 1, 1), part(small, 1, 0)};
        for (auto& piece : mixed) {
            piece.pass = 1;
            set_push(piece, [](ActorPush& push) { push.material.y = 0.5f; });
        }
        mixed[1].pass = 2;
        set_push(mixed[1], [](ActorPush& push) { push.material.y = 1.0f; });
        a = actors_of(mixed);
        a.opaque = {};
        a.translucent = {0, 3};
        a.translucent_at = 1;
        draw(a, std::span(&ground, 1));
        capture.near(px(-0.5f), py(0.4f), {192, 0, 63}, 3);
        capture.near(px(0.5f), py(0.4f), {255, 0, 255}, 3);

        // Each winding rule against each winding, from one side and from both.
        for (const std::uint32_t two_sided : {0u, 1u}) {
            for (const std::uint32_t front_ccw : {0u, 1u}) {
                for (const std::uint32_t first : {kCounterClockwise, kClockwise}) {
                    CAPTURE(two_sided);
                    CAPTURE(front_ccw);
                    CAPTURE(first);
                    one[0] = part(small, 1, 0);
                    one[0].two_sided = two_sided;
                    one[0].front_ccw = front_ccw;
                    one[0].first_index = first;
                    draw(actors_of(one));
                    const bool shown = two_sided || (first == kCounterClockwise) == (front_ccw != 0);
                    capture.near(px(-0.5f), py(0.4f), {shown ? 255 : 0, 0, 0});
                }
            }
        }

        // Refused input, then a good frame again.
        const auto refused = [&](const Actors& bad, const Effects* fx = nullptr) {
            constexpr float clear[]{0, 0, 0, 1};
            CHECK_THROWS_AS(device->present(w, h, {}, clear, {}, fx, nullptr, nullptr, &bad), std::invalid_argument);
            draw(actors_of(pair));
            check_pair();
        };
        auto bad = actors_of(pair);
        bad.opaque = {1, 2};
        refused(bad);
        bad = actors_of(pair);
        bad.view_count = 0;
        refused(bad);
        auto misviewed = pair;
        misviewed[1].view = 1;
        refused(actors_of(misviewed));

        // The sun: a character casts where its bone puts it, and nowhere without it.
        {
            lighting.params.x = 1.0f;
            const std::array<glm::mat4, 1> moved{glm::translate(glm::mat4(1.0f), {0.4f, 0.0f, 0.0f})};
            const auto tall = mesh(0.3f, 0.25f, 0);
            const std::array<ActorPart, 1> caster{part(tall, 0, 0)};
            views[0].view_proj = to_tile;
            const Effects fx = sunlit();
            a = actors_of(caster);
            a.bones = moved.data();
            a.bone_bytes = sizeof(moved);
            a.opaque = {};
            a.cascade_count = 1;
            a.cascades[0] = {{0, 1}, 0, 0, 32, 32};
            draw(a, std::span(&receiver, 1), &fx);
            capture.near(px(0.4f), py(0.0f), {0, 0, 0});
            capture.near(px(-0.3f), py(0.0f), {0, 0, 255});
            a.cascades[0].parts = {};
            draw(a, std::span(&receiver, 1), &fx);
            capture.near(px(0.4f), py(0.0f), {0, 0, 255});
            views[0] = {};
            device->release(tall);
        }

        if (!device->draws_lamp_shadows()) {
            MESSAGE("No lamp shadows: lamp shadow checks skipped");
        } else {
            // A lamp ten units over a floor, a character halfway up it. The floor is a character too, lit by the
            // scene's lights with no grid, its shadow read from the lamp map's second cube.
            const auto floor = mesh(10.0f, 0.0f, 0);
            const auto blocker = mesh(2.0f, 5.0f, 0);
            const std::array<glm::mat4, 1> still{glm::mat4(1.0f)};
            const glm::vec3 lamp(0.0f, 0.0f, 10.0f);
            constexpr float radius = 40.0f;
            render::SceneLighting lit{};
            lit.params.x = lit.params.y = 1.0f;
            lit.lights[0].position_radius = glm::vec4(lamp, radius);
            lit.lights[0].color = glm::vec4(1.0f); // w: shadow entry 0
            lit.light_reach[0].x = radius * radius;
            lit.point_shadow_light[0] = glm::vec4(lamp, radius);
            lit.point_shadow_slot[0] = {6.0f, 1.0f, 0.0f, 0.0f}; // cube 1's first layer
            lit.point_shadow_params = {1.0f, 1.0f / 128.0f, render::kPointShadowFaceScale, render::kPointShadowNear};
            std::array<ActorView, 2> both{};
            both[0].view_proj = glm::mat4(0.0f);
            both[0].view_proj[0][0] = both[0].view_proj[1][1] = 0.1f;
            both[0].view_proj[3][2] = 0.5f;
            both[0].view_proj[3][3] = 1.0f;
            both[1].fog_color = glm::vec4(lamp, radius);
            both[1].camera_pos.x = render::kPointShadowFaceScale;
            std::array<ActorPart, 2> parts{part(floor, 0, 0), part(blocker, 0, 0)};
            set_push(parts[0], [](ActorPush& push) { push.material.z = 8192.0f; }); // lit, no fog
            set_push(parts[1], [](ActorPush& push) { push.tint = 5; push.material.y = 0.0f; }); // face -z
            parts[1].view = 1;
            auto scene = actors_of(parts);
            scene.bones = still.data();
            scene.bone_bytes = sizeof(still);
            scene.lighting = &lit;
            scene.lighting_bytes = sizeof(lit);
            scene.views = both.data();
            scene.view_count = 2;
            scene.opaque = {0, 1};
            Effects fx = effects();
            fx.lamp_size = 128;
            fx.lamp_cubes = 2;
            const auto floor_red = [&](float x) {
                return static_cast<int>(capture.pixels[(std::size_t{py(0.0f)} * w + px(x)) * 4]);
            };
            draw(scene, {}, &fx);
            const int open = floor_red(0.0f);
            CHECK(open > 40);
            CHECK(floor_red(0.7f) > 40);
            // Drawn into cube 0, which the floor does not read.
            auto casting = scene;
            casting.lamp_face_count = 1;
            casting.lamp_faces[0] = {{1, 1}, 0, 5};
            draw(casting, {}, &fx);
            CHECK(floor_red(0.0f) == open);
            // Copied over to cube 1: the middle falls into shadow, the floor beyond the shadow stays lit.
            fx.lamp_copy_count = 1;
            fx.lamp_copies[0] = {0, 1};
            draw(scene, {}, &fx);
            CHECK(floor_red(0.0f) < open / 4);
            CHECK(floor_red(0.7f) > 40);
            fx.lamp_copy_count = 0;
            // The map is kept; a face drawn straight into cube 1 of a fresh one casts too.
            draw(scene, {}, &fx);
            CHECK(floor_red(0.0f) < open / 4);
            fx.lamp_size = 256;
            lit.point_shadow_params.y = 1.0f / 256.0f;
            draw(scene, {}, &fx);
            CHECK(floor_red(0.0f) > 40);
            casting.lamp_faces[0].cube = 1;
            draw(casting, {}, &fx);
            CHECK(floor_red(0.0f) < open / 4);
            auto wrong = casting;
            wrong.lamp_faces[0].cube = 2;
            refused(wrong, &fx);
            wrong = casting;
            wrong.lamp_faces[0].face = 6;
            refused(wrong, &fx);
            device->release(floor);
            device->release(blocker);
        }
        lighting.params.x = 0.0f;
        device->release(small);
        device->release(wild);
        device->release(pictures[2]);
    }

    if (!device->keeps_shadows()) {
        MESSAGE("No kept cascades: shadow_keep checks skipped");
    } else {
        // A host draw as the caster, in the middle of cascade 0's quarter of the atlas; `aside` one in cascade 3's.
        const std::array<Draw, 2> cast{rect(white, Blend::Opaque, -0.5f, 0.5f, 0.25f, 0.25f), receiver};
        const std::array<Draw, 2> aside{rect(white, Blend::Opaque, 0.5f, -0.5f, 0.25f, 0.25f), receiver};
        Effects fx = sunlit();
        fx.shadow_count = 1;
        capture.present(window, *device, cast, &fx);
        capture.near(px(0.0f), py(0.0f), {0, 0, 0});
        capture.near(px(0.8f), py(0.0f), {0, 0, 255});
        Effects kept = fx;
        kept.shadow_count = 0;
        kept.shadow_keep = 1;
        capture.present(window, *device, std::span(&receiver, 1), &kept);
        capture.near(px(0.0f), py(0.0f), {0, 0, 0});
        // Another cascade kept: this one is cleared.
        kept.shadow_keep = 2;
        capture.present(window, *device, std::span(&receiver, 1), &kept);
        capture.near(px(0.0f), py(0.0f), {0, 0, 255});
        capture.present(window, *device, cast, &fx);
        capture.near(px(0.0f), py(0.0f), {0, 0, 0});
        // Nothing kept and nothing cast into cascade 0, with the atlas still in use.
        capture.present(window, *device, aside, &fx);
        capture.near(px(0.0f), py(0.0f), {0, 0, 255});
    }

    if (!device->caches_hud()) {
        MESSAGE("No kept HUD: HUD checks skipped");
    } else {
        const Effects plain = effects();
        for (const Effects* fx : {static_cast<const Effects*>(nullptr), &plain}) {
            CAPTURE(fx != nullptr);
            std::vector<Draw> draws;
            const auto show = [&](std::uint32_t mode, std::uint32_t first, std::uint32_t count) {
                capture.present(window, *device, draws, fx, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                Hud{mode, first, count});
            };
            const auto same = [&](const std::vector<std::uint8_t>& expected) {
                REQUIRE(expected.size() == capture.pixels.size());
                std::size_t wrong = 0;
                for (std::size_t i = 0; i < expected.size(); ++i)
                    if (i % 4 != 3 && std::abs(int(expected[i]) - int(capture.pixels[i])) > 2) ++wrong;
                CHECK(wrong == 0);
            };
            // Two translucent HUD squares that overlap, over a scene.
            const auto frame = [&](Texture scene, bool hud) {
                draws = {rect(scene, Blend::Opaque, 0, 0, 1.0f, 0.5f)};
                if (hud) {
                    draws.push_back(rect(half_red, Blend::Overlay, -0.1f, 0, 0.3f, 0.5f));
                    draws.push_back(rect(half_green, Blend::Overlay, 0.2f, 0, 0.3f, 0.5f));
                }
            };
            frame(blue, true);
            show(kHudRepaint, 1, 2);
            capture.near(px(-0.3f), py(0.0f), {128, 0, 127}, 3);
            const auto painted = capture.pixels;
            frame(blue, false);
            show(kHudReuse, 1, 0);
            same(painted);
            // Over another scene the kept HUD blends as the same draws would.
            frame(white, true);
            show(kHudDirect, 0, 0);
            const auto direct = capture.pixels;
            CHECK(direct != painted);
            frame(white, false);
            show(kHudReuse, 1, 0);
            same(direct);

            // Under the HUD, the HUD, over it: each overlaps the next.
            const auto under = rect(green, Blend::Overlay, -0.3f, 0, 0.3f, 0.5f);
            const auto kept = rect(red, Blend::Overlay, 0.0f, 0, 0.3f, 0.5f);
            const auto over = rect(white, Blend::Overlay, 0.3f, 0, 0.2f, 0.5f);
            const auto order = [&] {
                capture.near(px(-0.45f), py(0.0f), {0, 255, 0});
                capture.near(px(-0.15f), py(0.0f), {255, 0, 0});
                capture.near(px(0.2f), py(0.0f), {255, 255, 255});
            };
            frame(blue, false);
            draws.insert(draws.end(), {under, kept, over});
            show(kHudRepaint, 2, 1);
            order();
            frame(blue, false);
            draws.insert(draws.end(), {under, over});
            show(kHudReuse, 2, 0);
            order();

            // Refused ranges: past the draws, over a scene draw, and draws to reuse.
            constexpr float clear[]{0, 0, 0, 1};
            for (const Hud bad : {Hud{kHudRepaint, 1, 3}, Hud{kHudRepaint, 4, 0}, Hud{kHudRepaint, 0, 1},
                                  Hud{kHudReuse, 1, 1}, Hud{3, 1, 0}}) {
                CAPTURE(bad.mode);
                CAPTURE(bad.first);
                CHECK_THROWS_AS(device->present(w, h, draws, clear, {}, fx, nullptr, nullptr, nullptr, nullptr,
                                                nullptr, nullptr, bad),
                                std::invalid_argument);
            }

            // A HUD painted at one size is not shown at another. Back at its own size it still is, if no frame at the
            // other size asked for it (Renderer::hud_cache_valid).
            const int width = static_cast<int>(w), height = static_cast<int>(h);
            const auto resize = [&](int to_w, int to_h) {
                window.set_mode(platform::WindowMode::Windowed, {to_w, to_h});
                capture.present(window, *device, {});
                w = capture.w;
                h = capture.h;
            };
            for (const bool back : {false, true}) {
                CAPTURE(back);
                const auto old_w = w;
                frame(blue, true);
                show(kHudRepaint, 1, 2);
                resize(width + 96, height + 32);
                REQUIRE(w != old_w);
                if (back) {
                    resize(width, height);
                    REQUIRE(w == old_w);
                }
                frame(blue, false);
                show(kHudReuse, 1, 0);
                CHECK(device->hud_cache_valid() == back);
                capture.near(px(-0.3f), py(0.0f), {back ? 128 : 0, 0, back ? 127 : 255}, 3);
                capture.near(px(0.3f), py(0.0f), {0, back ? 128 : 0, back ? 127 : 255}, 3);
                if (!back) resize(width, height);
            }
        }
    }

    device->release(sheet_vertices);
    device->release(indices);
    for (const auto texture : {white, red, green, blue, half_red, half_green}) device->release(texture);
}
