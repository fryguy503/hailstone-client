// Not part of the client: a crowd of solid and cut-out objects, eight lamps that cast shadows, a grate and glass at 4K,
// timed with each of the parts for tile memory left out in turn. HAILSTONE_TEST_TIMING names the renderer.
#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>

#include "assets/zone.h"
#include "core/build_info.h"
#include "core/png_write.h"
#include "game/scene_light.h"
#include "game/view_distance.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/object_renderer.h"
#include "render/renderer_choice.h"
#include "render/scene_bindings.h"
#include "render/scene_lighting.h"
#include "render/vk_context.h"
#include "render/zone_renderer.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::render;

TEST_CASE("Tile timing" * doctest::skip(!std::getenv("HAILSTONE_TEST_TIMING"))) {
    const std::string name = std::getenv("HAILSTONE_TEST_TIMING");
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("tile_timing");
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
    REQUIRE(display.tile_memory());

    const auto picture = [](glm::u8vec3 tint, bool holes) {
        std::vector<std::byte> pixels(64 * 64 * 4, std::byte{0xff});
        for (std::size_t i = 0; i < 64 * 64; ++i) {
            const std::size_t x = i % 64, y = i / 64;
            const int shade = 60 + static_cast<int>((x / 8 + y / 8) % 2) * 40;
            for (int c = 0; c < 3; ++c) pixels[i * 4 + static_cast<std::size_t>(c)] = static_cast<std::byte>(tint[c] * shade / 100);
            if (holes && x % 16 >= 6 && y % 16 >= 6) pixels[i * 4 + 3] = std::byte{0};
        }
        const auto png = encode_png_rgba(pixels, 64, 64);
        const auto bytes = std::as_bytes(std::span(png));
        return std::vector<std::byte>(bytes.begin(), bytes.end());
    };
    assets::Zone zone;
    zone.generated_files["stone.png"] = picture({200, 190, 170}, false);
    zone.generated_files["iron.png"] = picture({120, 140, 200}, true);
    zone.generated_files["glass.png"] = picture({90, 200, 120}, false);
    int panels = 0;
    const auto panel = [&](const char* file, assets::BlendMode blend, glm::vec3 at, glm::vec3 u, glm::vec3 v) {
        const std::string actor = "panel" + std::to_string(panels++);
        auto& mesh = zone.objects[actor];
        const glm::vec3 normal = glm::normalize(glm::cross(u, v));
        constexpr std::uint32_t n = 24; // squares a side
        for (std::uint32_t y = 0; y <= n; ++y)
            for (std::uint32_t x = 0; x <= n; ++x) {
                auto& vertex = mesh.vertices.emplace_back();
                const glm::vec2 uv(static_cast<float>(x) / n, static_cast<float>(y) / n);
                vertex.position = u * uv.x + v * uv.y;
                vertex.normal = normal;
                vertex.uv = uv * 6.0f;
                vertex.color = 0xff808080u;
            }
        for (std::uint32_t y = 0; y < n; ++y)
            for (std::uint32_t x = 0; x < n; ++x) {
                const std::uint32_t a = y * (n + 1) + x, b = a + 1, c = a + n + 2, d = a + n + 1;
                mesh.indices.insert(mesh.indices.end(), {a, b, c, a, c, d});
            }
        mesh.parts.push_back({0, static_cast<std::uint32_t>(mesh.indices.size()), 0});
        auto& material = mesh.materials.emplace_back();
        material.frames = {file};
        material.blend = blend;
        material.two_sided = true;
        auto& placed = zone.placements.emplace_back();
        placed.actor = actor;
        placed.transform[3] = glm::vec4(at, 1.0f);
    };
    using assets::BlendMode;
    panel("stone.png", BlendMode::Opaque, {-80, -20, 0}, {160, 0, 0}, {0, 160, 0});
    panel("stone.png", BlendMode::Opaque, {-80, 120, 0}, {160, 0, 0}, {0, 0, 60});
    for (int i = 0; i < 12; ++i) // walls one behind another
        panel("stone.png", BlendMode::Opaque, {-60 + (i % 4) * 32, 30 + (i / 4) * 26, 0}, {22, 3, 0}, {0, 0, 24});
    for (int i = 0; i < 8; ++i)
        panel("iron.png", BlendMode::Masked, {-60 + (i % 4) * 30, 18 + (i / 4) * 30, 0}, {24, 2, 0}, {0, 0, 14});
    panel("glass.png", BlendMode::Transparent50, {-6, 4, 1}, {14, 0, 0}, {0, 0.5f, 6});
    for (int i = 0; i < 8; ++i)
        zone.lights.push_back({{-45.0f + static_cast<float>(i % 4) * 30.0f, 14.0f + static_cast<float>(i / 4) * 30.0f, 11.0f},
                               {1.0f, 0.9f, 0.7f}, 45.0f});

    auto objects = display.make_resource<ObjectRenderer>(shaders);
    const auto read = [&](std::string_view file) -> std::optional<std::vector<std::byte>> {
        return picture(file == "holes.png" ? glm::u8vec3{160, 200, 120} : glm::u8vec3{220, 150, 120}, file == "holes.png");
    };
    // A body of 3,456 triangles, one in four of them with a cut-out over it.
    const auto body = [&](bool holes) {
        assets::Mesh mesh;
        constexpr std::uint32_t across = 48, up = 36;
        for (std::uint32_t y = 0; y <= up; ++y)
            for (std::uint32_t x = 0; x <= across; ++x) {
                const float a = 6.2831853f * static_cast<float>(x) / across, b = 3.1415927f * static_cast<float>(y) / up;
                auto& vertex = mesh.vertices.emplace_back();
                vertex.normal = {std::sin(b) * std::cos(a), std::sin(b) * std::sin(a), std::cos(b)};
                vertex.position = vertex.normal * glm::vec3(1.2f, 1.2f, 3.0f) * (holes ? 1.15f : 1.0f) + glm::vec3(0, 0, 3);
                vertex.uv = {static_cast<float>(x) / across * 4.0f, static_cast<float>(y) / up * 4.0f};
            }
        for (std::uint32_t y = 0; y < up; ++y)
            for (std::uint32_t x = 0; x < across; ++x) {
                const std::uint32_t a = y * (across + 1) + x, b = a + 1, c = a + across + 2, d = a + across + 1;
                mesh.indices.insert(mesh.indices.end(), {a, d, c, a, c, b});
            }
        mesh.parts.push_back({0, static_cast<std::uint32_t>(mesh.indices.size()), 0});
        auto& material = mesh.materials.emplace_back();
        material.frames = {holes ? "holes.png" : "skin.png"};
        material.blend = holes ? BlendMode::Masked : BlendMode::Opaque;
        return objects->add_model(std::move(mesh), read);
    };
    const int solid = body(false), holes = body(true);
    std::vector<ObjectRenderer::Instance> crowd;
    for (int i = 0; i < 240; ++i) {
        ObjectRenderer::Instance one{solid};
        one.transform = glm::translate(glm::mat4(1.0f), glm::vec3(-42 + (i % 20) * 4.4f, 2 + (i / 20) * 5.0f, 0));
        crowd.push_back(one);
        if (i % 4 == 0) {
            one.model = holes;
            crowd.push_back(one);
        }
    }

    const glm::vec3 eye{0.0f, -16.0f, 9.0f};
    const auto view_proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 1000.0f, 0.1f) *
                           glm::lookAtRH(eye, glm::vec3(0, 20, 3), glm::vec3(0, 0, 1));
    game::SceneLight scene;
    const auto night = render::daylight(12.0f, true);
    std::vector<game::LightSource> lamps;
    for (const auto& l : zone.lights) lamps.push_back({l.position, l.color, l.radius});

    const auto run = [&](const std::string& label, std::uint32_t samples, std::uint32_t parts_off, bool ring, SmaaPreset smaa, float scale = 1.0f) {
        SceneOptions settings;
        settings.render_scale = scale;
        settings.modern_lighting = true;
        settings.msaa = samples;
        settings.smaa = smaa;
        settings.depth_prepass = true;
        settings.shadow_size = 1024;
        settings.light_shadows = 8;
        settings.tile_parts_off = parts_off;
        display.set_scene_options(settings, shaders);
        auto& device = SceneBindings::context(display);
        const auto& services = choice.scene().services();
        ZoneRenderOptions keyed;
        keyed.light_shadow_keys = true;
        auto renderer = display.make_resource<ZoneRenderer>(zone, shaders, keyed);
        renderer->set_depth_prepass(true);
        PointShadows shadows;
        std::map<std::string, double> passes;
        std::uint64_t serial = 0;
        int timed = 0;
        constexpr int kWarm = 60, kTimed = 120;
        auto start = std::chrono::steady_clock::now();
        std::vector<std::byte> rgba;
        for (int i = 0; i < kWarm + kTimed; ++i) {
            if (i == kWarm) start = std::chrono::steady_clock::now();
            REQUIRE(window.poll_events());
            const auto result = display.frame(true, true, [] {}, [&](FrameTarget& target) {
                REQUIRE(target.recording);
                auto& frame = *target.recording;
                auto lighting = make_scene_lighting(scene, lamps, 0, LightingMode::Modern, night);
                objects->prepare(frame, crowd, &view_proj);
                services.sync_point_shadows(shadows, device);
                const auto builds = services.plan_point_shadows(shadows, device, zone.lights, eye, 0.1f, nullptr, lighting, objects.get());
                renderer->set_lighting(lighting);
                objects->set_lighting(lighting);
                renderer->share_light_grid(frame);
                services.draw_point_shadows(device, frame, shadows, zone.lights, builds, *renderer, nullptr, objects.get(), view_proj);
                device.set_ao_view({});
                device.begin_scene(frame, {0.05f, 0.05f, 0.1f, 1.0f});
                game::ViewDistance view;
                view.fog_start = 500.0f;
                view.fog_end = 900.0f;
                renderer->draw_depth(frame, view_proj, eye, view, 0);
                renderer->draw(frame, view_proj, eye, view, 0, ZonePhase::Opaque);
                if (ring) device.begin_depth_projectors(frame);
                objects->draw_prepared(frame, view_proj, eye, view);
                device.begin_translucent(frame);
                renderer->draw(frame, view_proj, eye, view, 0, ZonePhase::Translucent);
            }, [&](FrameTarget& target) {
                device.begin_overlay(*target.recording);
                if (i == kWarm - 2)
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
        double total = 0.0;
        for (const auto& [row, ms] : passes) total += ms;
        const auto size = display.swapchain_extent();
        std::printf("timing %-34s %ux%u wall %6.2f ms, GPU rows %6.2f ms (%d frames)", label.c_str(), size.width, size.height,
                    wall, timed ? total / timed : 0.0, timed);
        if (passes.size() > 1)
            for (const auto& [row, ms] : passes) std::printf("; %s %.2f", row.c_str(), ms / timed);
        std::printf("\n");
        std::fflush(stdout);
        if (const char* out = std::getenv("HAILSTONE_TEST_PICTURES"); out && !rgba.empty()) {
            std::string file_name = "timing_" + label + ".png";
            for (char& c : file_name)
                if (c == ' ' || c == ',' || c == ':') c = '_';
            const auto png = encode_png_rgba(rgba, size.width, size.height);
            std::ofstream file(std::filesystem::path(out) / file_name, std::ios::binary);
            file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        }
    };
    const auto off = SmaaPreset::Off;
    for (int round = 0; round < 2; ++round) {
        const std::string r = round ? " (2)" : "";
        run("4x, no part" + r, 4, tile_part::kAll, false, off);
        run("4x, every part" + r, 4, 0, false, off);
        run("4x, target ring, no part" + r, 4, tile_part::kAll, true, off);
        run("4x, target ring, every part" + r, 4, 0, true, off);
        run("1x SMAA, no part" + r, 1, tile_part::kAll, false, SmaaPreset::High);
        run("1x SMAA, every part" + r, 1, 0, false, SmaaPreset::High);
        for (const auto& [part, bit] : tile_part::kNames)
            run("1x SMAA, without " + std::string(part) + r, 1, bit, false, SmaaPreset::High);
        run("67 % and FSR 1, every part" + r, 1, 0, false, SmaaPreset::High, 0.67f);
    }
    CHECK_FALSE(display.device_lost());
}

TEST_CASE("Tile isolate" * doctest::skip(!std::getenv("HAILSTONE_TEST_TIMING"))) {
    const std::string name = std::getenv("HAILSTONE_TEST_TIMING");
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("tile_isolate");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice(name.c_str(), HAILSTONE_RENDERER_TREE);
    enum : unsigned { Zone1 = 1, Modern = 2, Lamps = 4, LampShadows = 8, Samples = 16, Prepass = 32, Ao = 64, Timing = 128, Parts = 256, Bloom = 512, ShareGrid = 1024 };
    const std::pair<const char*, unsigned> variants[] = {
        {"nothing drawn, no effects", 0},
        {"nothing drawn, timed", Timing},
        {"nothing drawn, AO", Ao},
        {"nothing drawn, bloom", Bloom},
        {"zone, classic", Zone1},
        {"zone, classic, light grid", Zone1 | ShareGrid},
        {"zone, modern", Zone1 | Modern | ShareGrid},
        {"zone, modern, pre-pass", Zone1 | Modern | ShareGrid | Prepass},
        {"zone, modern, lamps", Zone1 | Modern | ShareGrid | Lamps},
        {"zone, modern, lamp shadows", Zone1 | Modern | ShareGrid | Lamps | LampShadows},
        {"zone, modern, lamp shadows, parts", Zone1 | Modern | ShareGrid | Lamps | LampShadows | Parts},
        {"zone, modern, 4x", Zone1 | Modern | ShareGrid | Samples},
        {"zone, modern, 4x, pre-pass", Zone1 | Modern | ShareGrid | Samples | Prepass},
        {"zone, modern, 4x, parts", Zone1 | Modern | ShareGrid | Samples | Prepass | Parts},
        {"zone, modern, 4x, parts, AO", Zone1 | Modern | ShareGrid | Samples | Prepass | Parts | Ao},
        {"all, no part", Zone1 | Modern | ShareGrid | Lamps | LampShadows | Samples | Prepass | Ao | Timing | Bloom},
        {"all", Zone1 | Modern | ShareGrid | Lamps | LampShadows | Samples | Prepass | Ao | Timing | Parts | Bloom},
    };
    std::vector<std::byte> white(4 * 4 * 4, std::byte{0xc0});
    for (std::size_t i = 3; i < white.size(); i += 4) white[i] = std::byte{0xff};
    const auto png = encode_png_rgba(white, 4, 4);
    for (const auto& [label, on] : variants) {
        std::printf("isolate %s: begun\n", label);
        std::fflush(stdout);
        platform::WindowDesc desc;
        desc.hidden = true;
        desc.width = 320;
        desc.height = 240;
        auto window = choice.open(desc);
        Display display(choice, window, true);
        assets::Zone zone;
        const auto bytes = std::as_bytes(std::span(png));
        zone.generated_files["stone.png"].assign(bytes.begin(), bytes.end());
        const auto panel = [&](const char* actor, glm::vec3 at, glm::vec3 u, glm::vec3 v) {
            auto& mesh = zone.objects[actor];
            for (const glm::vec2 uv : {glm::vec2{0, 0}, glm::vec2{1, 0}, glm::vec2{1, 1}, glm::vec2{0, 1}}) {
                auto& vertex = mesh.vertices.emplace_back();
                vertex.position = u * uv.x + v * uv.y;
                vertex.normal = glm::normalize(glm::cross(u, v));
                vertex.uv = uv;
                vertex.color = 0xff808080u;
            }
            mesh.indices = {0, 1, 2, 0, 2, 3};
            mesh.parts.push_back({0, 6, 0});
            auto& material = mesh.materials.emplace_back();
            material.frames = {"stone.png"};
            material.two_sided = true;
            auto& placed = zone.placements.emplace_back();
            placed.actor = actor;
            placed.transform[3] = glm::vec4(at, 1.0f);
        };
        panel("floor", {-12, -12, 0}, {24, 0, 0}, {0, 24, 0});
        panel("wall", {-12, 9, 0}, {24, 0, 0}, {0, 0, 14});
        if (on & Lamps) zone.lights.push_back({{-1.0f, -1.5f, 5.0f}, {1.0f, 0.9f, 0.7f}, 30.0f});
        SceneOptions settings;
        settings.modern_lighting = (on & Modern) != 0;
        settings.msaa = on & Samples ? 4 : 1;
        settings.depth_prepass = (on & Prepass) != 0;
        settings.shadow_size = 512;
        settings.light_shadows = on & LampShadows ? 8 : 0;
        settings.ambient_occlusion = (on & Ao) != 0;
        settings.bloom = on & Bloom ? 0.5f : 0.0f;
        settings.tile_parts_off = on & Parts ? 0 : tile_part::kAll;
        display.set_scene_options(settings, shaders);
        auto& device = SceneBindings::context(display);
        const auto& services = choice.scene().services();
        std::unique_ptr<ZoneRenderer> renderer;
        if (on & Zone1) {
            ZoneRenderOptions keyed;
            keyed.light_shadow_keys = (on & LampShadows) != 0;
            renderer = display.make_resource<ZoneRenderer>(zone, shaders, keyed);
            renderer->set_depth_prepass(settings.depth_prepass);
        }
        const glm::vec3 eye{0.5f, -11.0f, 5.0f};
        const auto view_proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 4.0f / 3.0f, 1000.0f, 0.1f) *
                               glm::lookAtRH(eye, glm::vec3(0, 2, 2.5f), glm::vec3(0, 0, 1));
        game::SceneLight scene;
        std::vector<game::LightSource> lamps;
        for (const auto& l : zone.lights) lamps.push_back({l.position, l.color, l.radius});
        PointShadows shadows;
        int drawn = 0;
        try {
            for (; drawn < 12; ++drawn) {
                window.poll_events();
                const auto result = display.frame(true, (on & Timing) != 0, [] {}, [&](FrameTarget& target) {
                    auto& frame = *target.recording;
                    auto lighting = on & Modern ? make_scene_lighting(scene, lamps, 0, LightingMode::Modern, render::daylight(0.0f, true))
                                                : classic_full_bright();
                    std::vector<std::uint32_t> builds;
                    const bool cubes = renderer && device.point_shadow_slots() > 0 && (on & LampShadows);
                    if (cubes) {
                        services.sync_point_shadows(shadows, device);
                        builds = services.plan_point_shadows(shadows, device, zone.lights, eye, 0.1f, nullptr, lighting, nullptr);
                    }
                    if (renderer) renderer->set_lighting(lighting);
                    if (renderer && (on & ShareGrid)) renderer->share_light_grid(frame);
                    if (cubes)
                        services.draw_point_shadows(device, frame, shadows, zone.lights, builds, *renderer, nullptr, nullptr, std::nullopt);
                    device.set_ao_view({});
                    device.begin_scene(frame, {0.05f, 0.05f, 0.1f, 1.0f});
                    game::ViewDistance view;
                    view.fog_start = 500.0f;
                    view.fog_end = 900.0f;
                    if (renderer && (on & Prepass)) renderer->draw_depth(frame, view_proj, eye, view, 0);
                    if (renderer) renderer->draw(frame, view_proj, eye, view, 0, ZonePhase::Opaque);
                    device.begin_translucent(frame);
                    if (renderer) renderer->draw(frame, view_proj, eye, view, 0, ZonePhase::Translucent);
                }, [&](FrameTarget& target) { device.begin_overlay(*target.recording); });
                if (!result || !result->submitted || display.device_lost()) break;
            }
        } catch (const std::exception& e) {
            std::printf("isolate %s: %s\n", label, e.what());
        }
        std::printf("isolate %s: %s after %d frames\n", label, drawn == 12 ? "ok" : "LOST", drawn);
        std::fflush(stdout);
        CHECK(drawn == 12);
        renderer.reset();
    }
}
