// Not part of the client: the volumetric clouds alone at 4K, timed over an open sky, a desert's and a storm's, the
// camera turning slowly. HAILSTONE_TEST_TIMING names the renderer.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>

#include "assets/sky.h"
#include "core/build_info.h"
#include "core/png_write.h"
#include "game/scene_light.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/renderer_choice.h"
#include "render/scene_bindings.h"
#include "render/scene_lighting.h"
#include "render/sky_renderer.h"
#include "render/vk_context.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::render;

TEST_CASE("Cloud timing" * doctest::skip(!std::getenv("HAILSTONE_TEST_TIMING"))) {
    const std::string name = std::getenv("HAILSTONE_TEST_TIMING");
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("cloud_timing");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice(name.c_str(), HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 3840;
    desc.height = 2160;
    auto window = choice.open(desc);
    Display display(choice, window, true);
    display.set_vsync(Vsync::Off);
    SceneOptions settings;
    settings.modern_lighting = true;
    settings.shadow_size = 0;
    settings.msaa = 1;
    settings.smaa = SmaaPreset::Off;
    settings.dither = false;
    display.set_scene_options(settings, shaders);
    auto& device = SceneBindings::context(display);

    const auto run = [&](const std::string& label, int index, float storm, float hour, float pitch, bool clouds) {
        assets::Sky sky;
        sky.index = index;
        auto& mesh = sky.dome.emplace().mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back();
        auto renderer = display.make_resource<SkyRenderer>(sky, shaders);
        const auto day = daylight(hour, true);
        SkyFrame state;
        state.hour = hour;
        state.atmosphere = true;
        state.volumetric_clouds = clouds;
        state.to_sun = day.to_sun;
        state.to_moon = day.to_moon;
        state.to_light = day.to_light;
        state.light = day.light;
        state.sky_light = day.sky;
        state.cloud_light = glm::vec3(1.0f);
        state.storm = storm;
        state.horizon_haze = glm::vec4(0.05f, 0.07f, 0.1f, 1.0f);
        state.haze_length = 2000.0f;
        const glm::mat4 projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 1000.0f, 0.1f);
        constexpr int kWarm = 40, kTimed = 120;
        std::map<std::string, double> passes;
        std::uint64_t serial = 0;
        int timed = 0;
        auto start = std::chrono::steady_clock::now();
        std::vector<std::byte> rgba;
        for (int i = 0; i < kWarm + kTimed; ++i) {
            if (i == kWarm) start = std::chrono::steady_clock::now();
            REQUIRE(window.poll_events());
            state.real_seconds = 100.0 + i / 60.0;
            const float yaw = 0.002f * static_cast<float>(i);
            const glm::mat4 view = glm::lookAtRH(glm::vec3(0.0f), glm::vec3(std::cos(yaw) * std::cos(pitch), std::sin(yaw) * std::cos(pitch), std::sin(pitch)), glm::vec3(0, 0, 1));
            const auto result = display.frame(true, true, [] {}, [&](FrameTarget& target) {
                auto& frame = *target.recording;
                device.gpu_pass(frame, "clouds");
                renderer->prepare(frame, projection, view, state);
                device.gpu_mark(frame, "clouds");
                device.begin_scene(frame, glm::vec4(0.0f));
                renderer->draw(frame, projection, view, state);
                device.begin_translucent(frame);
            }, [&](FrameTarget& target) {
                device.begin_overlay(*target.recording);
                if (i == kWarm + kTimed - 4)
                    REQUIRE(device.request_frame([&](std::vector<std::byte> pixels, std::uint32_t, std::uint32_t) { rgba = std::move(pixels); }));
            });
            REQUIRE(result);
            if (i > kWarm + 4 && display.gpu_sections_serial() != serial) {
                for (const auto& row : display.gpu_sections()) passes[row.name] += row.ms;
                ++timed;
            }
            serial = display.gpu_sections_serial();
        }
        const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / kTimed;
        std::printf("clouds %-26s wall %6.2f ms", label.c_str(), wall);
        for (const auto& [row, ms] : passes)
            if (ms / std::max(timed, 1) >= 0.01) std::printf("; %s %.3f", row.c_str(), ms / timed);
        std::printf("\n");
        std::fflush(stdout);
        if (const char* out = std::getenv("HAILSTONE_TEST_PICTURES"); out && !rgba.empty()) {
            const char* tag = std::getenv("CLOUD_TAG");
            std::string file_name = "clouds_" + label + "_" + (tag ? tag : "now") + ".png";
            for (char& c : file_name)
                if (c == ' ' || c == ',' || c == ':') c = '_';
            const auto size = display.swapchain_extent();
            const auto png = encode_png_rgba(rgba, size.width, size.height);
            std::ofstream file(std::filesystem::path(out) / file_name, std::ios::binary);
            file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        }
    };
    for (int round = 0; round < 2; ++round) {
        run("none", 1, 0.0f, 12.0f, 0.15f, false);
        run("fair, level", 1, 0.0f, 12.0f, 0.0f, true);
        run("fair, up", 1, 0.0f, 12.0f, 0.5f, true);
        run("fair, night", 1, 0.0f, 23.0f, 0.15f, true);
        run("desert", 2, 0.0f, 12.0f, 0.15f, true);
        run("storm", 1, 1.0f, 12.0f, 0.15f, true);
    }
    CHECK_FALSE(display.device_lost());
}
