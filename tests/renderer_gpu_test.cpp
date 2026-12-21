// Opt in with HAILSTONE_TEST_RENDERER=dx12, opengl or rhi_vulkan. No player assets.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "core/file_writer.h"
#include "platform/paths.h"
#include "render/renderer_choice.h"
#include "scratch_dir.h"
#include "ui/imgui_layer.h"

using namespace hailstone;

namespace {
using namespace render::rhi;

struct Capture {
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> pixels;

    void present(platform::Window& window, render::Renderer& renderer, std::span<const Draw> draws) {
        constexpr float clear[]{0, 0, 0, 1};
        // A swapchain awaiting recreation can skip a frame after changing the window size.
        for (int attempt = 0; attempt < 8; ++attempt) {
            REQUIRE(window.poll_events());
            window.framebuffer_size(w, h);
            REQUIRE(w >= 32);
            REQUIRE(h >= 32);
            pixels.assign(std::size_t{w} * h * 4, 0);
            if (renderer.present(w, h, draws, clear, pixels)) return;
        }
        FAIL("No frame presented");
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
} // namespace

TEST_CASE("Portable renderer GPU: depth, clips, blending, lighting, ImGui, resize and restart"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_RENDERER"))) {
    using namespace render::rhi;
    const auto* selected = std::getenv("HAILSTONE_TEST_RENDERER");
    if (!selected) return;
    const std::string_view name = selected;
    CAPTURE(name);
    REQUIRE((name == "dx12" || name == "opengl" || name == "rhi_vulkan"));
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
    platform::WindowDesc desc;
    desc.width = 320;
    desc.height = 240;
    desc.hidden = true;
    platform::Window window(choice.window(desc));
    auto device = choice.start(window, false, false);
    REQUIRE(device->name() == (name == "rhi_vulkan" ? "vulkan" : name));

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
    const auto before = capture.w;
    window.set_mode(platform::WindowMode::Windowed, {415, 275});
    scene();
    CHECK(capture.w != before);
    {
        ui::ImGuiLayer layer(window, *device);
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) {
                device->restart(false);
                layer.set_min_text_size(20.0f);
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
