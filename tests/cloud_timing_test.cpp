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
#include "assets/zone.h"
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
#include "render/zone_renderer.h"
#include "game/view_distance.h"
#include <array>
#include <span>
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
    const bool large = std::getenv("CLOUD_5K") != nullptr; // the tester's screen
    desc.width = large ? 5120 : 3840;
    desc.height = large ? 2764 : 2160;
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

    assets::Zone zone;
    auto& wall_mesh = zone.objects["wall"];
    wall_mesh.vertices = {{{-1.0f, -1.0f, 0}}, {{0.0f, -1.0f, 0}}, {{0.0f, 1.0f, 0}}, {{-1.0f, 1.0f, 0}}};
    wall_mesh.indices = {0, 1, 2, 0, 2, 3};
    wall_mesh.parts.push_back({0, 6, 0});
    auto& material = wall_mesh.materials.emplace_back();
    material.frames = {"grey.png"};
    material.two_sided = true;
    const std::array grey{std::byte{90}, std::byte{90}, std::byte{90}, std::byte{255}};
    const auto grey_png = encode_png_rgba(grey, 1, 1);
    const auto grey_bytes = std::as_bytes(std::span(grey_png));
    zone.generated_files["grey.png"].assign(grey_bytes.begin(), grey_bytes.end());
    auto& placed = zone.placements.emplace_back();
    placed.actor = "wall";
    placed.transform[3].z = 0.75f;

    const auto run = [&](const std::string& label, int index, float storm, float hour, float pitch, bool clouds,
                         std::uint32_t parts_off = 0, bool walled = false) {
        settings.tile_parts_off = parts_off;
        display.set_scene_options(settings, shaders);
        auto walls = display.make_resource<ZoneRenderer>(zone, shaders);
        walls->set_lighting(classic_full_bright());
        assets::Sky sky;
        sky.index = index;
        auto& mesh = sky.dome.emplace().mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back();
        auto renderer = display.make_resource<SkyRenderer>(sky, shaders);
        const auto day = render::daylight(hour, true);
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
                game::ViewDistance far;
                far.fog_start = 500.0f;
                far.fog_end = 900.0f;
                if (walled) walls->draw(frame, glm::mat4(1.0f), {0, 0, 2}, far, 0, ZonePhase::Opaque);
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
        if (large) {
            run("5K none", 1, 0.0f, 12.0f, 0.5f, false);
            run("5K open, old way", 1, 0.0f, 12.0f, 0.5f, true, tile_part::kClouds);
            run("5K open", 1, 0.0f, 12.0f, 0.5f, true);
            run("5K half hidden, old way", 1, 0.0f, 12.0f, 0.5f, true, tile_part::kClouds, true);
            run("5K half hidden", 1, 0.0f, 12.0f, 0.5f, true, 0, true);
            continue;
        }
        run("none", 1, 0.0f, 12.0f, 0.15f, false);
        run("fair, level", 1, 0.0f, 12.0f, 0.0f, true);
        run("fair, up", 1, 0.0f, 12.0f, 0.5f, true);
        run("storm", 1, 1.0f, 12.0f, 0.15f, true);
    }
    CHECK_FALSE(display.device_lost());
}
