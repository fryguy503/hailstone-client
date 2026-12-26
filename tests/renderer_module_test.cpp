// The renderer module's loader (render/renderer_module.h), its fallback (render/renderer_choice.h) and the order the
// module records a frame in.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <SDL3/SDL_hints.h>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>

#include "app/startup_error.h"
#include "assets/character.h"
#include "assets/sky.h"
#include "assets/zone.h"
#include "core/build_info.h"
#include "core/frame_sections.h"
#include "core/path_utf8.h"
#include "core/png_write.h"
#include "game/scene_light.h"
#include "game/view_distance.h"
#include "platform/paths.h"
#include "platform/shared_library.h"
#include "platform/window.h"
#include "render/actor_renderer.h"
#include "render/fire_renderer.h"
#include "render/flora_renderer.h"
#include "render/metal/archive_name.h"
#include "render/metal/depth_pass.h"
#include "render/metal/fetch_ahead.h"
#include "render/horizon.h"
#include "render/metal/frame_time.h"
#include "render/object_renderer.h"
#include "render/particle_renderer.h"
#include "render/renderer_choice.h"
#include "render/renderer_module.h"
#include "render/scene_bindings.h"
#include "render/scene_lighting.h"
#include "render/shadows.h"
#include "render/sky_renderer.h"
#include "render/spawn_renderer.h"
#include "render/spell_fx_renderer.h"
#include "render/target_ring_renderer.h"
#include "render/vk_context.h"
#include "render/weather_renderer.h"
#include "render/world_decal_renderer.h"
#include "render/world_geometry_renderer.h"
#include "scoped_env.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

// A copy of the fixture (tests/renderer_module_fixture.cpp) under `install`/renderers.
void install_fixture(const std::filesystem::path& install, const std::string& name) {
    std::filesystem::create_directories(install / "renderers");
    std::filesystem::copy_file(HAILSTONE_RENDERER_FIXTURE, install / "renderers" /
                               ("hailstone_" + name + std::string(platform::shared_library_suffix())));
}

} // namespace

TEST_CASE("Metal renderer: only completed GPU intervals contribute to the frame time") {
    const double invalid = std::numeric_limits<double>::quiet_NaN();
    CHECK(metal::frame_gpu_ms(100.0, 100.0125) == doctest::Approx(12.5f));
    CHECK(metal::frame_gpu_ms(0.0, 1.0) == 0.0f);
    CHECK(metal::frame_gpu_ms(2.0, 2.0) == 0.0f);
    CHECK(metal::frame_gpu_ms(2.0, 1.0) == 0.0f);
    CHECK(metal::frame_gpu_ms(invalid, 1.0) == 0.0f);
    CHECK(metal::frame_gpu_ms(2.0, invalid) == 0.0f);
    CHECK(metal::frame_gpu_ms(2.0, std::numeric_limits<double>::infinity()) == 0.0f);
}

TEST_CASE("Metal renderer: compiled pipelines are kept per GPU, system and shaders, and the others' files go") {
    const std::array<std::uint64_t, 2> shaders{1, 2}, others{2, 1};
    const auto name = metal::archive_name("Apple M4 Max", "Version 26.1", shaders);
    CHECK(name.starts_with("metal-"));
    CHECK(metal::archive_part(name, 12) == name + "12.pipelines");
    CHECK(name == metal::archive_name("Apple M4 Max", "Version 26.1", shaders));
    CHECK(name != metal::archive_name("Apple M4", "Version 26.1", shaders));
    CHECK(name != metal::archive_name("Apple M4 Max", "Version 26.2", shaders));
    CHECK(name != metal::archive_name("Apple M4 Max", "Version 26.1", others));
    CHECK(metal::archive_name("ab", "c", {}) != metal::archive_name("a", "bc", {}));

    test::ScratchDir dir("metal-archives");
    const auto touch = [&](const std::string& file) { std::ofstream(dir.path() / file) << "x"; };
    CHECK(metal::other_archives(dir.path(), name).empty());
    CHECK(metal::other_archives(dir.path() / "missing", name).empty());
    const std::string old = metal::archive_part(metal::archive_name("Apple M4", "Version 15.0", shaders), 1);
    const std::string first = metal::archive_part(name, 1), third = metal::archive_part(name, 3);
    const std::string single = "metal-0123456789abcdef.pipelines"; // the one file up to 0.7.8
    CHECK(metal::archive_parts(dir.path(), name).empty());
    for (const std::string& file : {first, third, old, single, third + ".part", std::string("pipelines.bin"),
                                    std::string("metal-notes.txt")})
        touch(file);
    CHECK(metal::archive_parts(dir.path(), name) == std::vector{1, 3});
    auto found = metal::other_archives(dir.path(), name);
    std::ranges::sort(found);
    std::vector<std::filesystem::path> expected{dir.path() / old, dir.path() / single, dir.path() / (third + ".part")};
    std::ranges::sort(expected);
    CHECK(found == expected);
}

TEST_CASE("Metal renderer: a pipeline that cannot be written does not keep the others from the file") {
    const std::vector<int> all{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    int tries = 0;
    const auto without = [&](std::vector<int> bad) {
        tries = 0;
        return metal::writable(all, [&, bad](const std::vector<int>& some) {
            ++tries;
            return std::ranges::none_of(some, [&](int i) { return std::ranges::find(bad, i) != bad.end(); });
        });
    };
    CHECK(without({}) == all);
    CHECK(tries == 1);
    CHECK(without({7}) == std::vector{1, 2, 3, 4, 5, 6, 8, 9, 10});
    CHECK(tries < 10);
    CHECK(without({1, 10}) == std::vector{2, 3, 4, 5, 6, 7, 8, 9});
    CHECK(without(all).empty()); // each alone fails too
    CHECK(tries == 19);
    CHECK(metal::writable(std::vector<int>{}, [](const std::vector<int>&) { return true; }).empty());
    // A disk that is full: not a try for each of a thousand pipelines.
    tries = 0;
    CHECK(metal::writable(std::vector<int>(1000), [&](const std::vector<int>&) { ++tries; return false; }).empty());
    CHECK(tries == 64);
}

TEST_CASE("Metal renderer: without vertical sync a frame waits for the display only to show one a refresh") {
    using namespace std::chrono_literals;
    CHECK(metal::image_wait(0us, 120.0f) == 0us);
    CHECK(metal::image_wait(8300us, 120.0f) == 0us);
    CHECK(metal::image_wait(8400us, 120.0f) == 100ms); // the frame is slower than the display: every one is shown
    CHECK(metal::image_wait(8400us, 60.0f) == 0us);
    CHECK(metal::image_wait(16'000us, 0.0f) == 0us); // not known: 60
    CHECK(metal::image_wait(17'000us, 0.0f) == 100ms);
    CHECK(metal::image_wait(24h, 120.0f) == 100ms); // the first frame
    CHECK(metal::image_wait(0us, 120.0f, true) == 8333us);
    CHECK(metal::image_wait(24h, 0.0f, true) == 16666us);
    CHECK(metal::image_wait(24h, 20.0f, true) == 25ms);
    CHECK(metal::require_drawable(true, false, false, false));
    CHECK_FALSE(metal::require_drawable(false, false, false, false));
    CHECK_FALSE(metal::require_drawable(true, true, false, false));
    CHECK_FALSE(metal::require_drawable(true, false, true, false));
    CHECK_FALSE(metal::require_drawable(true, false, false, true));

    // The images are fetched one ahead, each given once, and a frame that finds none goes on at once.
    std::mutex mutex;
    std::condition_variable changed;
    int asked = 0, allowed = 1;
    bool none = false;
    const auto allow = [&](int count, bool nothing = false) {
        std::lock_guard lock(mutex);
        allowed = count;
        none = nothing;
        changed.notify_all();
    };
    const auto wait_asked = [&](int count) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, 30s, [&] { return asked >= count; });
    };
    {
        metal::FetchAhead<std::unique_ptr<int>> ahead([&] {
            std::unique_lock lock(mutex);
            const int mine = ++asked;
            changed.notify_all();
            changed.wait(lock, [&] { return allowed >= mine; });
            return none ? nullptr : std::make_unique<int>(mine);
        });
        const auto first = ahead.take(30s);
        REQUIRE(first);
        CHECK(*first == 1);
        CHECK(wait_asked(2)); // the next one, before anybody wants it
        CHECK_FALSE(ahead.take(0us));
        CHECK_FALSE(ahead.take(1ms));
        allow(2);
        const auto second = ahead.take(30s);
        REQUIRE(second);
        CHECK(*second == 2);
        CHECK(wait_asked(3));
        // Nothing to be had (a window the system shows nowhere): not asked for again until somebody wants one.
        allow(3, true);
        CHECK_FALSE(ahead.take(50ms));
        allow(4);
        const auto later = ahead.take(30s);
        REQUIRE(later);
        CHECK(*later == 4);
        allow(1000);
    } // ends with a fetch under way or done
}

TEST_CASE("Metal renderer: only an unchanged depth layer can skip an empty pass") {
    std::uint64_t view{};
    VkRenderingAttachmentInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView = reinterpret_cast<VkImageView>(&view);
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    pass.layerCount = 1;
    pass.pDepthAttachment = &depth;
    REQUIRE(metal::can_defer_depth(pass));
    pass.layerCount = 48; // the lamps' cubes, all faces in one pass
    REQUIRE(metal::can_defer_depth(pass));

    SUBCASE("clear without a draw") { depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; }
    SUBCASE("discard on load") { depth.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; }
    SUBCASE("discard on store") { depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; }
    SUBCASE("depth resolve") { depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT; }
    SUBCASE("resolve target") { depth.resolveImageView = depth.imageView; }
    SUBCASE("unbound depth") { depth.imageView = VK_NULL_HANDLE; }
    SUBCASE("no depth") { pass.pDepthAttachment = nullptr; }
    SUBCASE("colour") { pass.colorAttachmentCount = 1; }
    SUBCASE("stencil") { pass.pStencilAttachment = &depth; }
    SUBCASE("secondary commands") { pass.flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT; }
    SUBCASE("no layer") { pass.layerCount = 0; }
    SUBCASE("multiview") { pass.viewMask = 1; }
    SUBCASE("rendering extension") { pass.pNext = &view; }
    SUBCASE("attachment extension") { depth.pNext = &view; }
    CHECK_FALSE(metal::can_defer_depth(pass));
}

TEST_CASE("Renderer module: only this build's complete table is accepted") {
    const SceneApi good{kSceneVersion, "1.0 (abc)", "test", [](const SceneSetup&) {},
                        [](const SceneLayout&, const SceneJobs&) {}, []() -> const SceneServices& { std::abort(); }};
    const auto problem = [](const SceneApi& api) { return renderer_problem(&api, "test", "1.0 (abc)", "1.0 (abc)"); };
    CHECK(problem(good).empty());
    CHECK_FALSE(renderer_problem(static_cast<const SceneApi*>(nullptr), "test", "1.0 (abc)", "1.0 (abc)").empty());
    auto api = good;
    SUBCASE("another build of the same version") {
        api.build = "1.0 (abd)";
        CHECK(problem(api) == "it is from another build (1.0 (abd); the client is 1.0 (abc))");
    }
    SUBCASE("no build") {
        api.build = nullptr;
        CHECK(problem(api).find("another build (unknown") != std::string::npos);
    }
    SUBCASE("another interface: nothing after the version is read") {
        api.version = kSceneVersion - 1;
        api.build = api.name = reinterpret_cast<const char*>(std::uintptr_t{1}); // following either would crash
        CHECK(problem(api) == "it has interface 3, the client needs 4");
    }
    SUBCASE("another renderer's file under this name") {
        api.name = "other";
        CHECK(problem(api) == "it is the renderer \"other\"");
    }
    SUBCASE("a missing function") {
        api.record = nullptr;
        CHECK(problem(api).find("incomplete") != std::string::npos);
    }
    SUBCASE("the shared runtime library of another build") {
        CHECK(renderer_problem(&good, "test", "1.0 (abc)", "0.9 (def)").find("runtime library") != std::string::npos);
    }
}

TEST_CASE("Renderer module: a draw-list renderer's table gets the same checks") {
    const rhi::Backend good{rhi::kVersion, "1.0 (abc)", "test",
                            [](const rhi::DeviceOptions&, rhi::Error&) -> rhi::Device* { return nullptr; },
                            [](rhi::Device*) {}};
    const auto problem = [](const rhi::Backend& api) { return renderer_problem(&api, "test", "1.0 (abc)", "1.0 (abc)"); };
    CHECK(problem(good).empty());
    CHECK_FALSE(renderer_problem(static_cast<const rhi::Backend*>(nullptr), "test", "1.0 (abc)", "1.0 (abc)").empty());
    auto api = good;
    api.build = "1.0 (abd)";
    CHECK(problem(api).find("another build") != std::string::npos);
    api = good;
    api.name = "other";
    CHECK(problem(api) == "it is the renderer \"other\"");
    api = good;
    api.create = nullptr;
    CHECK(problem(api).find("incomplete") != std::string::npos);
    api = good;
    ++api.version;
    api.build = api.name = reinterpret_cast<const char*>(std::uintptr_t{1}); // following either would crash
    CHECK(problem(api).find("the client needs") != std::string::npos);
}

TEST_CASE("Renderer module: a name is never a path") {
    test::ScratchDir directory("renderer_name");
    for (const std::string_view name : {"", ".", "../fixture", "a/b", "a\\b", "a:b", "a.dll", "DX12", "a b", "a-b",
                                        "a\xc3\xa9"}) {
        CAPTURE(name);
        CHECK_THROWS_WITH(load_renderer(directory.path(), name), doctest::Contains("invalid name"));
    }
    CHECK_THROWS_WITH(load_renderer(directory.path(), std::string_view("a\0b", 3)), doctest::Contains("invalid name"));
}

TEST_CASE("Renderer module: a Vulkan module left by another version stops the start with advice a player can follow") {
    test::ScratchDir install("renderer_stale");
    install_fixture(install.path(), "vulkan");
    std::string what;
    try {
        const RendererChoice choice("vulkan", install.path());
    } catch (const std::runtime_error& e) {
        what = e.what();
    }
    CHECK(what.find("0.0.1 (fixture)") != std::string::npos);
    CHECK(what.find(build_version()) != std::string::npos);
    CHECK(app::classify_startup_error(what) == app::StartupProblem::Renderer);
    CHECK(app::startup_error_text(what, {}).find("Unpack the whole download again") != std::string::npos);
}

TEST_CASE("Renderer module: with no Vulkan module the start fails whatever renderer was asked for") {
    test::ScratchDir install("renderer_none");
    install_fixture(install.path(), "fixture");
    for (const char* name : {"vulkan", "fixture", "missing", ""}) {
        CAPTURE(name);
        CHECK_THROWS_WITH(RendererChoice(name, install.path()), doctest::Contains("hailstone_vulkan"));
    }
}

#ifdef HAILSTONE_RENDERER_TREE
TEST_CASE("Renderer module: a saved renderer that cannot be used falls back to Vulkan and says so") {
    for (const char* name : {"missing", "../vulkan", "Vulkan 2"}) {
        CAPTURE(name);
        const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
        CHECK(choice.name() == "vulkan");
        CHECK(choice.notice().find(name) != std::string::npos);
        CHECK(choice.notice().find("display.renderer=vulkan in hailstone.ini") != std::string::npos);
        CHECK_FALSE(choice.portable());
        CHECK(choice.window({}).surface == platform::WindowSurface::Vulkan);
        REQUIRE_FALSE(choice.menu().empty());
        CHECK(choice.menu().front().key == "vulkan");
    }
    for (const char* name : {"vulkan", ""}) {
        CAPTURE(name);
        const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
        CHECK(choice.name() == "vulkan");
        CHECK(choice.notice().empty());
        CHECK(std::string_view(choice.scene().build) == build_version());
    }
}

#ifdef HAILSTONE_OPENGL_MODULE
TEST_CASE("Renderer module: OpenGL gets its own kind of window, and no OpenGL is a start error the client can recover from") {
    const RendererChoice choice("opengl", HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.portable());
    CHECK(choice.name() == "opengl");
    CHECK(choice.notice().empty());
    CHECK(choice.window({}).surface == platform::WindowSurface::OpenGL);
    CHECK(std::ranges::any_of(choice.menu(), [](const auto& option) { return option.key == "opengl"; }));

    // No library: SDL has no window for OpenGL. A machine with no display fails in the same way, before that. Wayland
    // and SDL's offscreen driver load OpenGL through EGL, whose library has a hint of its own.
    struct Hint {
        Hint() {
            SDL_SetHint(SDL_HINT_OPENGL_LIBRARY, "hailstone-has-no-such-library");
            SDL_SetHint(SDL_HINT_EGL_LIBRARY, "hailstone-has-no-such-library"); // what Wayland's windows load
        }
        ~Hint() {
            SDL_ResetHint(SDL_HINT_OPENGL_LIBRARY);
            SDL_ResetHint(SDL_HINT_EGL_LIBRARY);
        }
    } hint;
    platform::WindowDesc desc;
    desc.hidden = true;
    std::string failed;
    try {
        const platform::Window window = choice.open(desc);
    } catch (const RendererStartError& e) {
        failed = e.name;
    }
    CHECK(failed == "opengl");
}
#endif

#ifdef HAILSTONE_METAL_MODULE
TEST_CASE("Metal renderer: selection uses the full scene module and a Metal window") {
    const RendererChoice choice("metal", HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == "metal");
    CHECK(choice.notice().empty());
    CHECK_FALSE(choice.portable());
    CHECK(choice.window({}).surface == platform::WindowSurface::Metal);
    CHECK(std::string_view(choice.scene().build) == build_version());
    CHECK(std::ranges::any_of(choice.menu(), [](const auto& option) { return option.key == "metal"; }));
}
#else
TEST_CASE("Renderer module: a build without Metal does not offer it, and a saved choice of it falls back") {
    const RendererChoice choice("metal", HAILSTONE_RENDERER_TREE);
    CHECK(choice.name() == "vulkan");
    CHECK(choice.notice().find("metal") != std::string::npos);
    CHECK_FALSE(std::ranges::any_of(choice.menu(), [](const auto& option) { return option.key == "metal"; }));
}
#endif

static void check_scene_order(const char* name) {
    const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == name);
    const auto* api = &choice.scene();
    REQUIRE(api->services);
    CHECK(&api->services() == &api->services());
    std::string trace;
    const auto step = [&](char c) { return [&, c] { trace += c; }; };
    const auto lighting = step('l'), previews = step('p'), clouds = step('c'), reflection = step('r'), begin = step('b');
    api->prepare({lighting, previews, clouds, reflection, begin});
    CHECK(trace == "lpcrb");
    const auto sky = step('S'), depth = step('D'), colour = step('C'), objects = step('O'), actors = step('A');
    const auto markers = step('M'), water = step('W'), grass = step('G'), blend = step('B'), effects = step('E');
    const auto finish = step('F');
    // Copying a job must keep the callable, even when the source slot is reassigned.
    SceneJob source = sky;
    const SceneJob copy = source;
    source = depth;
    trace.clear();
    copy();
    CHECK(trace == "S");
    const SceneJobs jobs{sky, depth, colour, objects, actors, markers, water, grass, blend, effects, finish};
    const auto check = [&](SceneLayout options, std::string_view expected) {
        trace.clear();
        api->record(options, jobs);
        CHECK(trace == expected);
    };
    check({}, "SDCOAMGBEF");
    // The grass before the water's copies where the scene is resolved for them (docs/graphics.md "Tile memory").
    const bool metal = std::string_view(name) == "metal";
    check({true}, metal ? "DCSOAMGWBEF" : "DCSOAMWGBEF");
    check({true, true}, metal ? "SDCOAMGWBEF" : "SDCOAMWGBEF");
    check({true, true, true, true}, metal ? "DSOACMGWBEF" : "DSOACMWGBEF");
    check({true, false, false, true, true}, "DOACMGSWBEF");
    trace.clear();
    const auto abort_frame = [] { throw std::runtime_error("failed pass"); };
    CHECK_THROWS_AS(api->prepare({lighting, {}, abort_frame, reflection, begin}), std::runtime_error);
    CHECK(trace == "l");
}

TEST_CASE("Renderer module: scene scheduling preserves opaque depth, colour and water dependencies") {
    SUBCASE("Vulkan") { check_scene_order("vulkan"); }
#ifdef HAILSTONE_METAL_MODULE
    SUBCASE("Metal") { check_scene_order("metal"); }
#endif
}

// Use the module's virtual scene calls throughout, including after device
// recreation. A direct call to a linked Vulkan function would miss Metal.
static void check_scene_frame(const char* name) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("scene_frame");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    auto window = choice.open(desc);
    Display display(choice, window, true);
    SceneOptions settings;
    settings.shadow_size = 512;
    settings.light_shadows = 0;
    settings.render_scale = 0.75f;
    const auto draw = [&](ZoneRenderer* zone = nullptr, bool timing = false, bool depth_only = false) {
        REQUIRE(window.poll_events());
        display.set_scene_options(settings, shaders);
        auto& device = SceneBindings::context(display);
        std::vector<std::byte> rgba;
        const auto extent = display.swapchain_extent();
        (void)core::frame_sections::take();
        const auto result = display.frame(true, timing, [] {}, [&](FrameTarget& target) {
            REQUIRE(target.recording);
            CHECK(display.scene_extent() == target.size);
            CHECK(display.scene_samples() == static_cast<std::uint32_t>(device.scene_samples()));
            target.recording->depth_only_snapshot = depth_only;
            if (settings.upscaler != Upscaler::Fsr1) {
                REQUIRE(device.temporal());
                const auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 4.0f / 3.0f, 1000.0f, 0.1f);
                device.set_temporal_view(glm::mat4(1.0f), projection);
                device.set_temporal_frame_seconds(1.0f / 60.0f);
            }
            if (settings.modern_lighting) {
                // Clear a layer, then load it with no moving casters. The next
                // pass must still open with its own targets, viewport and scissor.
                ShadowMoverPlan sun;
                sun.passes = {{3, ShadowPassKind::World}, {3, ShadowPassKind::Movers}};
                sun.first_movers = 1;
                choice.scene().services().record_shadow_maps(device, *target.recording, nullptr, false,
                                                            nullptr, nullptr, nullptr, &sun, false, false, nullptr);
                if (zone) {
                    zone->share_light_grid(*target.recording);
                    device.set_ao_view({});
                }
            }
            device.begin_scene(*target.recording, {0.85f, 0.05f, 0.01f, 1.0f});
            if (zone) {
                game::ViewDistance view;
                view.fog_start = 100.0f;
                view.fog_end = 500.0f;
                if (settings.depth_prepass)
                    zone->draw_depth(*target.recording, glm::mat4(1.0f), {0, 0, 2}, view, 0);
                zone->draw(*target.recording, glm::mat4(1.0f), {0, 0, 2}, view, 0, ZonePhase::Opaque);
            }
            device.begin_translucent(*target.recording);
        }, [&](FrameTarget& target) {
            device.begin_overlay(*target.recording);
            REQUIRE(device.begin_hud_cache(*target.recording));
            device.end_hud_cache(*target.recording);
            device.composite_hud_cache(*target.recording);
            REQUIRE(device.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                CHECK(w == extent.width);
                CHECK(h == extent.height);
                rgba = std::move(pixels);
            }));
        });
        REQUIRE(result);
        REQUIRE(result->submitted);
        REQUIRE(result->presented);
        // The two CPU waits are opt-in even on a device without GPU timestamps.
        const auto sections = core::frame_sections::take();
        for (std::string_view label : {"Frame fence", "Acquire image"}) {
            const auto matches = std::ranges::count_if(sections, [&](const auto& row) {
                return row.first == label && row.second >= 0.0f;
            });
            CHECK(matches == (timing ? 1 : 0));
        }
        // How long it waited and how it presents, for /debug_perfdump: known in every frame.
        CHECK(display.frame_waits().frames > 0);
        CHECK(display.frame_waits().gpu_ms >= 0.0f);
        CHECK(display.frame_waits().display_ms >= 0.0f);
        CHECK_FALSE(display.present_mode().empty());
        CHECK(display.hud_cache_valid());
        REQUIRE(rgba.size() == std::size_t{extent.width} * extent.height * 4);
        const auto centre = (std::size_t{extent.height / 2} * extent.width + extent.width / 2) * 4;
        CHECK(rgba.at(0) > rgba.at(2)); // red clear
        if (zone) {
            CHECK(rgba.at(centre + 2) > rgba.at(centre)); // blue material
        } else {
            CHECK(rgba.at(centre) > rgba.at(centre + 2));
        }
        return rgba;
    };
    draw(nullptr, true);
    // The loss below drops the device, which writes the pipelines compiled for it; the next one reads them back.
    settings.upscaler = Upscaler::Taa;
    draw();
    if (SceneBindings::context(display).caps().fsr3) {
        settings.upscaler = Upscaler::Fsr3;
        draw();
        draw(); // reuse the previous frame's history
    }
    settings.frame_gen = true;
    draw();
    draw(); // and the frame between the two
    settings.frame_gen = false;
    display.simulate_device_lost();
    CHECK_FALSE(SceneBindings::context(display).begin_frame_commands());
    REQUIRE(display.device_lost());
    DeviceOptions options{};
    display.release_device(options);
#ifdef HAILSTONE_METAL_MODULE
    if (std::string_view(name) == "metal") {
        // Not every virtual GPU can keep an archive: the frames above and below are drawn either way.
        const auto kept = metal::other_archives(platform::cache_dir(), {});
        WARN_MESSAGE(kept.size() == 1, "no compiled pipelines were kept");
    }
#endif
    // The renderer's own upscaler, where it and the GPU have one: MetalFX, which a virtual machine's may lack.
    const auto own = display.built_in_upscalers();
    WARN_MESSAGE((!own.empty() || std::string_view(name) != "metal"), "MetalFX was not run: this GPU has none");
    CHECK((own.empty() || std::string_view(name) == "metal"));
    display.recreate(options, own.empty() ? std::string_view{} : std::string_view(own.front().name));
    REQUIRE_FALSE(display.device_lost());
    if (!own.empty()) {
        REQUIRE(display.upscaler_provider());
        settings.upscaler = Upscaler::External;
        settings.frame_gen = false;
        // No swapchain or provider switch between sizes. Exercise the exact-size cache
        // and the history reset when returning to a previously used scaler.
        for (const float scale : {0.67f, 0.5f, 0.67f}) {
            settings.render_scale = scale;
            draw();
            draw();
            CHECK(display.active_upscaler_provider());
        }
        for (const float scale : {0.75f, 1.0f, 0.33f})
            for (const bool between : {false, true}) {
                CAPTURE(scale);
                CAPTURE(between);
                settings.render_scale = scale;
                settings.frame_gen = between;
                draw();
                draw();
                CHECK(display.active_upscaler_provider());
            }
        settings.frame_gen = false;
    }
    settings.upscaler = Upscaler::Fsr1;
    settings.msaa = 1;
    settings.render_scale = 1.0f;
    settings.modern_lighting = false;
    settings.depth_prepass = false;
    display.set_scene_options(settings, shaders);

    // Exercise the loaded module's factories, indexed drawing, vertex
    // inputs and bindless material textures with no game folder.
    assets::Zone zone;
    auto& mesh = zone.objects["panel"];
    mesh.vertices = {{{-0.5f, -0.5f, 0}}, {{0.5f, -0.5f, 0}}, {{0.5f, 0.5f, 0}}, {{-0.5f, 0.5f, 0}}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.parts.push_back({0, 6, 0});
    auto& material = mesh.materials.emplace_back();
    material.frames = {"blue.png"};
    material.two_sided = true;
    const std::array pixel{std::byte{0}, std::byte{0}, std::byte{255}, std::byte{255}};
    const auto png = encode_png_rgba(pixel, 1, 1);
    const auto bytes = std::as_bytes(std::span(png));
    zone.generated_files["blue.png"].assign(bytes.begin(), bytes.end());
    auto& panel = zone.placements.emplace_back();
    panel.actor = "panel";
    panel.transform[3].z = 0.75f;
    auto renderer = display.make_resource<ZoneRenderer>(zone, shaders);
    renderer->set_lighting(classic_full_bright());
    draw(renderer.get());
    renderer.reset();

    // The same panel lit only by the sun through the last cascade. Depth 0
    // selects layer 3. A missing light or a lost clear would leave it black.
    settings.modern_lighting = true;
    settings.msaa = 4;
    settings.dither = false; // post.frag changes the dither every frame
    display.set_scene_options(settings, shaders);
    auto lit = display.make_resource<ZoneRenderer>(zone, shaders);
    SceneLighting lighting;
    lighting.params.x = 1.0f;
    lighting.light = {1.0f, 1.0f, 1.0f, 0.0f};
    lighting.shadow_params = {1.0f, 1.0f / 512.0f, 0.0f, 0.0f};
    lighting.shadow_splits = {-3.0f, -2.0f, -1.0f, 10.0f};
    lighting.shadow_view_proj[3] = glm::mat4(1.0f);
    lit->set_lighting(lighting);
    const auto serial = display.gpu_sections_serial();
    const auto opaque = draw(lit.get(), true);
    const auto depth_only = draw(lit.get(), false, true);
    CHECK(std::ranges::equal(opaque, depth_only));
    settings.ao_half = false;
    draw(lit.get(), false, true);
    if (std::string_view(name) == "metal") {
        // The timed frame slot was reused once. Its successor was untimed.
        CHECK(display.gpu_sections_serial() == serial + 1);
        CHECK(display.frame_waits().command_ms > 0.0f);
        const auto splits = display.frame_waits().splits;
        CHECK(splits.frame > 0);
        CHECK(splits.pixels > 0);
        CHECK(splits.reasons[SceneSplits::Snapshot]);
        const auto rows = display.gpu_sections();
        // A row a pass, or one for the frame where the GPU does not sample its clock between stages.
        REQUIRE_FALSE(rows.empty());
        float total = 0.0f;
        for (const auto& timed : rows) {
            CHECK(std::isfinite(timed.ms));
            CHECK(timed.ms >= 0.0f);
            total += timed.ms;
        }
        CHECK(total > 0.0f);
        if (rows.size() == 1) CHECK(std::string_view(rows[0].name) == "Metal frame");
        draw(lit.get());
        CHECK(display.gpu_sections_serial() == serial + 1);
    }
    // A roof cut above the panel selects the regular coverage pipeline without removing any pixels.
    // Its output must match the mask-free solid draw with both single- and multisampled depth.
    for (std::uint32_t samples : {4u, 1u}) {
        lit.reset();
        settings.msaa = samples;
        settings.depth_prepass = false;
        display.set_scene_options(settings, shaders);
        lit = display.make_resource<ZoneRenderer>(zone, shaders);
        lit->set_lighting(lighting);
        const auto solid = draw(lit.get());
        auto cut = lighting;
        cut.reveal_roof = {100.0f, 10.0f, 1.0f, 1.0f};
        lit->set_lighting(cut);
        CHECK(std::ranges::equal(solid, draw(lit.get())));
        settings.depth_prepass = true;
        lit->set_depth_prepass(true);
        CHECK(std::ranges::equal(solid, draw(lit.get())));
        lit->set_lighting(lighting);
        CHECK(std::ranges::equal(solid, draw(lit.get())));
    }
}

// The parts of the drawing for a GPU with tile memory (docs/graphics.md "Tile memory") are other ways to the same
// picture: a lit room with a grate, a pane of glass and a lamp that casts shadows, drawn without them and with each.
static void check_tile_memory(const char* name) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("tile_memory");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    auto window = choice.open(desc);
    Display display(choice, window, true);
    if (!display.tile_memory()) return;

    assets::Zone zone;
    const auto texture = [&](const std::string& file, glm::u8vec3 tint, bool holes) {
        std::vector<std::byte> pixels(32 * 32 * 4, std::byte{0xff});
        for (std::size_t i = 0; i < 32 * 32; ++i) {
            const std::size_t x = i % 32, y = i / 32;
            const int shade = 60 + static_cast<int>((x / 8 + y / 8) % 2) * 40;
            for (int c = 0; c < 3; ++c) pixels[i * 4 + static_cast<std::size_t>(c)] = static_cast<std::byte>(tint[c] * shade / 100);
            if (holes && x % 16 >= 6 && y % 16 >= 6) pixels[i * 4 + 3] = std::byte{0};
        }
        const auto png = encode_png_rgba(pixels, 32, 32);
        const auto bytes = std::as_bytes(std::span(png));
        zone.generated_files[file].assign(bytes.begin(), bytes.end());
    };
    texture("stone.png", {200, 190, 170}, false);
    texture("iron.png", {120, 140, 200}, true);
    texture("glass.png", {90, 200, 120}, false);
    const auto panel = [&](const std::string& actor, const char* file, assets::BlendMode blend, glm::vec3 at, glm::vec3 u,
                           glm::vec3 v) {
        auto& mesh = zone.objects[actor];
        const glm::vec3 normal = glm::normalize(glm::cross(u, v));
        for (const glm::vec2 uv : {glm::vec2{0, 0}, glm::vec2{1, 0}, glm::vec2{1, 1}, glm::vec2{0, 1}}) {
            auto& vertex = mesh.vertices.emplace_back();
            vertex.position = u * uv.x + v * uv.y;
            vertex.normal = normal;
            vertex.uv = uv * 2.0f;
            vertex.color = 0xff808080u;
        }
        mesh.indices = {0, 1, 2, 0, 2, 3};
        mesh.parts.push_back({0, 6, 0});
        auto& material = mesh.materials.emplace_back();
        material.frames = {file};
        material.blend = blend;
        material.two_sided = true;
        auto& placed = zone.placements.emplace_back();
        placed.actor = actor;
        placed.transform[3] = glm::vec4(at, 1.0f);
    };
    using assets::BlendMode;
    panel("floor", "stone.png", BlendMode::Opaque, {-12, -12, 0}, {24, 0, 0}, {0, 24, 0});
    panel("wall", "stone.png", BlendMode::Opaque, {-12, 9, 0}, {24, 0, 0}, {0, 0, 14});
    panel("pillar", "stone.png", BlendMode::Opaque, {2.5f, 2, 0}, {1.5f, 0.4f, 0}, {0, 0, 7});
    panel("grate", "iron.png", BlendMode::Masked, {-5, 1, 0}, {5, 1, 0}, {0, 0, 6});
    panel("pane", "glass.png", BlendMode::Transparent50, {-1.5f, -2, 1}, {4, 0, 0}, {0, 0.5f, 3});
    const bool test_icb = std::string_view(name) == "metal";
    if (test_icb) {
        // An invisible copy of the same floor in a distant chunk. A material range includes both live and empty draws.
        zone.placements.push_back(zone.placements.front());
        zone.placements.back().transform[3].y -= 500.0f;
    }
    zone.lights.push_back({{-1.0f, -1.5f, 5.0f}, {1.0f, 0.9f, 0.7f}, 30.0f});

    const glm::vec3 eye{0.5f, -11.0f, 5.0f};
    const auto look = glm::lookAtRH(eye, glm::vec3(0, 2, 2.5f), glm::vec3(0, 0, 1));
    const auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 4.0f / 3.0f, 1000.0f, 0.1f);
    game::SceneLight scene;
    const auto night = render::daylight(0.0f, true); // macOS's time.h has a daylight too
    const std::array lamps{game::LightSource{zone.lights[0].position, zone.lights[0].color, zone.lights[0].radius}};
    SceneOptions settings;
    settings.modern_lighting = true;
    settings.msaa = 4;
    settings.depth_prepass = true;
    settings.dither = false; // post.frag changes the dither every frame
    settings.shadow_size = 512;
    // A target's ring on the floor: before the grate, over the wall's foot and round the pillar.
    TargetRing ring;
    ring.feet = {1.0f, 4.0f, 0.02f};
    ring.radius = 4.0f;
    ring.width = 0.3f;
    ring.flash = 0.4f;
    ring.color = {0.95f, 0.8f, 0.1f, 0.9f};
    bool with_ring = false, painted = false;
    const GroundShade shade{{-2.0f, -4.0f, 0.0f}, 1.0f, 6.0f};
    const std::array shades{shade, shade};
    std::size_t shade_count = 0;
    unsigned dynamic_count = 0;
    std::vector<game::LightSource> sources(lamps.begin(), lamps.end());
    // Fog over the whole room: its zone ends 400 units to the west.
    std::vector<HorizonTriangle> land;
    for (float x = -3000.0f; x < -400.0f; x += 100.0f)
        for (float y = -1300.0f; y < 1300.0f; y += 100.0f) {
            const glm::vec3 a(x, y, 0), b(x + 100, y, 0), c(x + 100, y + 100, 0), d(x, y + 100, 0);
            land.push_back({a, b, c, false});
            land.push_back({a, c, d, false});
        }
    const ZoneFogField field = zone_fog_field(horizon_field(land, horizon_land(land, 0.0f)));
    REQUIRE(field.valid());
    bool with_fog = false;
    const auto draw = [&](std::uint32_t parts_off, std::uint32_t light_shadows = 8) {
        settings.tile_parts_off = parts_off;
        settings.light_shadows = light_shadows;
        display.set_scene_options(settings, shaders);
        auto& device = SceneBindings::context(display);
        device.reset_history(); // 24 frames is three complete jitter cycles at native resolution
        std::array<VkDescriptorSet, VkContext::kFramesInFlight> sets{};
        device.set_zone_fog_field(with_fog ? field : ZoneFogField{});
        const auto& services = choice.scene().services();
        ZoneRenderOptions keyed;
        keyed.light_shadow_keys = true; // the lamp's pool on the zone finds its cube
        auto renderer = display.make_resource<ZoneRenderer>(zone, shaders, keyed);
        renderer->set_depth_prepass(true);
        const auto rings = display.make_resource<TargetRingRenderer>(shaders);
        PointShadows shadows;
        std::vector<std::byte> rgba;
        for (int i = 0; i < 24; ++i) { // the lamp's cube takes some frames, and fades in
            REQUIRE(window.poll_events());
            const auto result = display.frame(true, false, [] {}, [&](FrameTarget& target) {
                REQUIRE(target.recording);
                auto& frame = *target.recording;
                const auto set = device.shadow_set();
                REQUIRE(set != VK_NULL_HANDLE);
                for (std::size_t slot = 0; slot < sets.size(); ++slot)
                    if (sets[slot]) CHECK((set == sets[slot]) == (slot == frame.frame_slot));
                sets[frame.frame_slot] = set;
                if (settings.upscaler == Upscaler::Taa) {
                    REQUIRE(device.scene_motion());
                    device.set_temporal_view(look, projection);
                }
                const auto view_proj = jittered(projection, device.projection_jitter()) * look;
                auto lighting = make_scene_lighting(scene, sources, dynamic_count, LightingMode::Modern, night);
                std::vector<std::uint32_t> builds;
                if (device.point_shadow_slots() > 0) {
                    services.sync_point_shadows(shadows, device);
                    builds = services.plan_point_shadows(shadows, device, zone.lights, eye, 0.1f, nullptr, lighting, nullptr);
                }
                renderer->set_lighting(lighting);
                renderer->share_light_grid(frame, &view_proj);
                if (device.point_shadow_slots() > 0)
                    services.draw_point_shadows(device, frame, shadows, zone.lights, builds, *renderer, nullptr, nullptr,
                                                std::nullopt);
                AoView ao;
                ao.tan_half_y = std::tan(glm::radians(30.0f));
                ao.tan_half_x = ao.tan_half_y * 4.0f / 3.0f;
                ao.near_plane = 0.1f;
                device.set_ao_view(ao);
                device.set_ground_shades(look, std::span(shades).first(shade_count));
                if (with_fog) {
                    ZoneFogView fog = zone_fog_view(field, look, eye, lighting, 0.0);
                    fog.color = {0.3f, 0.35f, 0.5f};
                    device.set_zone_fog(fog);
                }
                const std::array block{ring_instance(ring)};
                painted = with_ring && device.set_ground_rings(block);
                frame.depth_only_snapshot = frame.snapshot_unread = true; // the glass does not read the copies
                device.begin_scene(frame, {0.05f, 0.05f, 0.1f, 1.0f});
                game::ViewDistance view;
                view.fog_start = 500.0f;
                view.fog_end = 900.0f;
                renderer->draw_depth(frame, view_proj, eye, view, 0);
                if (settings.quality.culling == CullMode::Gpu) {
                    REQUIRE(renderer->gpu_visibility());
                    renderer->cull_opaque(frame);
                }
                renderer->draw(frame, view_proj, eye, view, 0, ZonePhase::Opaque);
                if (with_ring && !painted) {
                    REQUIRE(device.begin_depth_projectors(frame));
                    TargetRingView at;
                    at.view_proj = view_proj;
                    at.camera = eye;
                    at.forward = glm::normalize(glm::vec3(0, 2, 2.5f) - eye);
                    at.near_plane = 0.1f;
                    at.far_plane = 1000.0f;
                    at.haze = lighting.haze;
                    TargetRingBatch batch;
                    batch.add(ring);
                    rings->draw(frame, at, batch);
                }
                device.begin_translucent(frame);
                renderer->draw(frame, view_proj, eye, view, 0, ZonePhase::Translucent);
            }, [&](FrameTarget& target) {
                device.begin_overlay(*target.recording);
                REQUIRE(device.request_frame([&](std::vector<std::byte> pixels, std::uint32_t, std::uint32_t) {
                    rgba = std::move(pixels);
                }));
            });
            REQUIRE(result);
            REQUIRE(result->submitted);
        }
        // The last picture of each, where someone asks to see them.
        if (const char* out = std::getenv("HAILSTONE_TEST_PICTURES")) {
            const auto size = display.swapchain_extent();
            const auto png = encode_png_rgba(rgba, size.width, size.height);
            std::ofstream file(std::filesystem::path(out) / (std::string(name) + "_tile_off_" + std::to_string(parts_off) +
                                                             "_lamps_" + std::to_string(light_shadows) + "_msaa_" +
                                                             std::to_string(settings.msaa) + (with_ring ? "_ring" : "") +
                                                             (shade_count ? "_shades_" + std::to_string(shade_count) : "") +
                                                             (with_fog ? "_fog" : "") +
                                                             (settings.upscaler == Upscaler::Taa ? "_taa" : "") + ".png"),
                               std::ios::binary);
            file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        }
        return rgba;
    };
    // The share of a picture's pixels that differ by more than a rounding step.
    const auto differ = [&](const std::vector<std::byte>& one, const std::vector<std::byte>& other) {
        REQUIRE_FALSE(one.empty());
        REQUIRE(other.size() == one.size());
        std::size_t pixels = 0;
        for (std::size_t i = 0; i < one.size(); i += 4)
            for (std::size_t c = 0; c < 3; ++c)
                if (std::abs(std::to_integer<int>(one[i + c]) - std::to_integer<int>(other[i + c])) > 2) {
                    ++pixels;
                    break;
                }
        return static_cast<double>(pixels) / static_cast<double>(one.size() / 4);
    };
    const auto usual = draw(tile_part::kAll);
    CHECK(differ(usual, draw(tile_part::kAll)) == 0.0);
    CHECK(differ(usual, draw(tile_part::kAll, 0)) > 0.02); // the lamp's shadows are in the picture
    for (const auto& [part, bit] : tile_part::kNames) {
        INFO(part);
        // The glass's edges are not smoothed once the scene is resolved before it.
        CHECK(differ(usual, draw(tile_part::kAll & ~bit)) <= (bit == tile_part::kEarlyResolve ? 0.02 : 0.0));
    }
    CHECK(differ(usual, draw(0)) <= 0.02);

    // The ring painted by the ground itself, against the decal over the depth's copy: with one sample the same but
    // for the edges of what stands in it. (With four the decal has one depth for a pixel's samples, some of which hide
    // it on ground seen at a slant: there the painted one covers what it does with one.)
    double covered = 0.0;
    for (const int msaa : {1, 4}) {
        INFO(msaa);
        settings.msaa = msaa;
        with_ring = false;
        const auto none = draw(tile_part::kAll & ~tile_part::kMergedPasses);
        with_ring = true;
        const auto ground = draw(tile_part::kAll & ~tile_part::kMergedPasses);
        CHECK(painted);
        const double ring_share = differ(none, ground);
        CHECK(ring_share > 0.03);
        // Both mapped buffers held rings. Neither may bring one back when its slot is used again.
        with_ring = false;
        CHECK(differ(none, draw(tile_part::kAll & ~tile_part::kMergedPasses)) == 0.0);
        with_ring = true;
        const auto decal = draw(tile_part::kAll);
        CHECK_FALSE(painted);
        if (msaa == 1) {
            covered = ring_share;
            CHECK(differ(decal, ground) <= 0.004);
        } else {
            CHECK(ring_share == doctest::Approx(covered).epsilon(0.1));
        }
    }
    // Without the split a frame of one sample has nothing else to differ in.
    with_ring = false;
    settings.msaa = 1;
    const auto clear = draw(tile_part::kAll);
    CHECK(differ(clear, draw(0)) == 0.0);
    // Two coincident soft shades multiply. If the destination colour factor is missing, the first writes
    // black across its rectangle and the second cannot darken it any further.
    shade_count = 1;
    const auto shaded = draw(0);
    CHECK(differ(clear, shaded) > 0.0);
    shade_count = 2;
    CHECK(differ(shaded, draw(0)) > 0.0);
    shade_count = 0;
    // The eighth dynamic light is outside the room. Its addition crosses the Metal mask
    // threshold without changing the contribution of the first seven.
    for (unsigned i = 0; i < 7; ++i)
        sources.insert(sources.begin(), game::LightSource{{static_cast<float>(i) - 3, 1, 1}, {1, 0.25f, 0.1f}, 3});
    dynamic_count = 7;
    const auto seven = draw(0, 0);
    sources.insert(sources.begin() + 7, game::LightSource{{0, -100, 1}, {1, 1, 1}, 3});
    dynamic_count = 8;
    CHECK(differ(seven, draw(0, 0)) == 0.0);
    dynamic_count = 0;
    sources.assign(lamps.begin(), lamps.end());
    if (test_icb) {
        const auto previous = std::exchange(settings.quality.culling, CullMode::Gpu);
        CHECK(differ(clear, draw(0)) == 0.0);
        settings.quality.culling = previous;
    }
    // The zone's fog in the final pass, under the AO and the bloom as in passes of their own.
    with_fog = true;
    const auto fogged = draw(tile_part::kAll);
    CHECK(differ(clear, fogged) > 0.03); // the room is small: most of it shows past the walls
    CHECK(differ(fogged, draw(0)) <= 0.002);
    if (SceneBindings::context(display).caps().independent_blend) {
        with_fog = false;
        settings.upscaler = Upscaler::Taa;
        const auto bare = draw(0);
        CHECK(differ(bare, draw(tile_part::kPlainSurfaces | tile_part::kSolidShaders)) == 0.0);
        with_ring = true;
        const auto ground = draw(0);
        REQUIRE(painted);
        CHECK(differ(bare, ground) > 0.03);
        const auto decal = draw(tile_part::kMergedPasses);
        CHECK_FALSE(painted);
        // TAA filters the edges where target_ring.frag reconstructs the floor from neighbouring pixels.
        CHECK(differ(ground, decal) <= 0.015);
    }
    REQUIRE_FALSE(display.device_lost());
}

// The clouds behind the world are marched less often there (tile_part::kClouds), by the last frame's depth: a wall hides
// half the sky for a while, the view turning and the wind blowing, and then is gone. The sky it uncovers has the clouds
// it would have had.
static void check_hidden_clouds(const char* name) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("hidden_clouds");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 640;
    desc.height = 480;
    auto window = choice.open(desc);
    Display display(choice, window, true);
    SceneOptions settings;
    settings.modern_lighting = true;
    settings.shadow_size = 0;
    settings.smaa = SmaaPreset::Off;
    settings.dither = false;
    settings.ambient_occlusion = false;

    assets::Zone zone;
    auto& mesh = zone.objects["wall"];
    mesh.vertices = {{{-1.0f, -1.0f, 0}}, {{0.0f, -1.0f, 0}}, {{0.0f, 1.0f, 0}}, {{-1.0f, 1.0f, 0}}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.parts.push_back({0, 6, 0});
    auto& material = mesh.materials.emplace_back();
    material.frames = {"grey.png"};
    material.two_sided = true;
    const std::array pixel{std::byte{90}, std::byte{90}, std::byte{90}, std::byte{255}};
    const auto png = encode_png_rgba(pixel, 1, 1);
    const auto bytes = std::as_bytes(std::span(png));
    zone.generated_files["grey.png"].assign(bytes.begin(), bytes.end());
    auto& wall = zone.placements.emplace_back();
    wall.actor = "wall";
    wall.transform[3].z = 0.75f;

    // The frame with the wall and the first one without it.
    const auto draw = [&](std::uint32_t parts_off, bool clouds) {
        settings.tile_parts_off = parts_off;
        display.set_scene_options(settings, shaders);
        auto& device = SceneBindings::context(display);
        assets::Sky sky;
        sky.index = 1;
        auto& dome = sky.dome.emplace().mesh;
        dome.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        dome.indices = {0, 1, 2};
        dome.parts.push_back({0, 3, 0});
        dome.materials.emplace_back();
        auto renderer = display.make_resource<SkyRenderer>(sky, shaders);
        auto walls = display.make_resource<ZoneRenderer>(zone, shaders);
        walls->set_lighting(classic_full_bright());
        const auto day = render::daylight(12.0f, true); // <time.h> has another on macOS
        SkyFrame state;
        state.hour = 12.0f;
        state.atmosphere = true;
        state.volumetric_clouds = clouds;
        state.to_sun = day.to_sun;
        state.to_moon = day.to_moon;
        state.to_light = day.to_light;
        state.light = day.light;
        state.sky_light = day.sky;
        state.cloud_light = glm::vec3(1.0f);
        const glm::mat4 projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 4.0f / 3.0f, 1000.0f, 0.1f);
        std::array<std::vector<std::byte>, 2> pictures;
        constexpr int kFrames = 72;
        for (int i = 0; i < kFrames; ++i) {
            REQUIRE(window.poll_events());
            state.real_seconds = 100.0 + i / 60.0;
            const float yaw = 0.002f * static_cast<float>(i);
            const glm::mat4 view = glm::lookAtRH(glm::vec3(0.0f), glm::vec3(std::cos(yaw), std::sin(yaw), 0.6f), glm::vec3(0, 0, 1));
            const auto result = display.frame(true, false, [] {}, [&](FrameTarget& target) {
                REQUIRE(target.recording);
                auto& frame = *target.recording;
                renderer->prepare(frame, projection, view, state);
                device.begin_scene(frame, glm::vec4(0.0f));
                game::ViewDistance far;
                far.fog_start = 500.0f;
                far.fog_end = 900.0f;
                if (i + 1 < kFrames)
                    walls->draw(frame, glm::mat4(1.0f), {0, 0, 2}, far, 0, ZonePhase::Opaque);
                renderer->draw(frame, projection, view, state);
                device.begin_translucent(frame);
            }, [&](FrameTarget& target) {
                device.begin_overlay(*target.recording);
                if (i + 2 < kFrames) return;
                REQUIRE(device.request_frame([&](std::vector<std::byte> pixels, std::uint32_t, std::uint32_t) {
                    pictures[static_cast<std::size_t>(i + 2 - kFrames)] = std::move(pixels);
                }));
            });
            REQUIRE(result);
            REQUIRE(result->submitted);
        }
        return pictures;
    };
    // The pictures, where someone asks to see them.
    const auto keep = [&](const std::vector<std::byte>& rgba, const std::string& what) {
        const char* out = std::getenv("HAILSTONE_TEST_PICTURES");
        if (!out) return;
        const auto size = display.swapchain_extent();
        const auto picture = encode_png_rgba(rgba, size.width, size.height);
        std::ofstream file(std::filesystem::path(out) / (std::string(name) + "_clouds_" + what + "_msaa_" +
                                                         std::to_string(settings.msaa) + ".png"), std::ios::binary);
        file.write(reinterpret_cast<const char*>(picture.data()), static_cast<std::streamsize>(picture.size()));
    };
    // The largest and the mean difference of two pictures' colours, in steps.
    const auto differ = [&](const std::vector<std::byte>& one, const std::vector<std::byte>& other) {
        REQUIRE_FALSE(one.empty());
        REQUIRE(other.size() == one.size());
        int most = 0;
        double sum = 0.0;
        for (std::size_t i = 0; i < one.size(); ++i) {
            const int by = std::abs(std::to_integer<int>(one[i]) - std::to_integer<int>(other[i]));
            most = std::max(most, by);
            sum += by;
        }
        return std::pair{most, sum / static_cast<double>(one.size())};
    };
    for (const std::uint32_t msaa : {1u, 4u}) {
        INFO(msaa);
        settings.msaa = msaa;
        const auto usual = draw(tile_part::kAll, true);
        const auto less = draw(tile_part::kAll & ~tile_part::kClouds, true);
        const auto clear = draw(tile_part::kAll, false);
        keep(usual[1], "usual");
        keep(less[1], "less_often");
        CHECK(differ(usual[0], usual[1]).second > 5.0); // the wall was there, and is gone
        CHECK(differ(usual[1], clear[1]).second > 3.0); // the clouds are in the picture
        const auto behind = differ(usual[0], less[0]), uncovered = differ(usual[1], less[1]);
        MESSAGE("with the wall ", behind.first, " steps at the most, ", behind.second, " in the mean; uncovered ",
                uncovered.first, ", ", uncovered.second);
        CHECK(behind.first <= 1);
        // Fewer marches average out less of their noise, for the moment, along the clouds' edges.
        CHECK(uncovered.first <= 32);
        CHECK(uncovered.second <= 0.3);
    }
    REQUIRE_FALSE(display.device_lost());
}

// A temporal upscaler's scene has two more images, the motion and the reactive mask, so every renderer that draws in it
// has other pipelines for it. With each upscaler this renderer has: all of them are made, and a wall is drawn.
static void check_scene_motion(const char* name) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("scene_motion");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    auto window = choice.open(desc);
    Display display(choice, window, true);

    assets::Zone zone;
    auto& mesh = zone.objects["wall"];
    mesh.vertices = {{{-1.0f, -1.0f, 0}}, {{1.0f, -1.0f, 0}}, {{1.0f, 1.0f, 0}}, {{-1.0f, 1.0f, 0}}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.parts.push_back({0, 6, 0});
    auto& material = mesh.materials.emplace_back();
    material.frames = {"blue.png"};
    material.two_sided = true;
    const std::array pixel{std::byte{0}, std::byte{0}, std::byte{255}, std::byte{255}};
    const auto png = encode_png_rgba(pixel, 1, 1);
    const auto bytes = std::as_bytes(std::span(png));
    zone.generated_files["blue.png"].assign(bytes.begin(), bytes.end());
    auto& wall = zone.placements.emplace_back();
    wall.actor = "wall";
    wall.transform[3].z = 0.75f;
    assets::Sky sky;
    sky.index = 1;
    auto& dome = sky.dome.emplace().mesh;
    dome.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
    dome.indices = {0, 1, 2};
    dome.parts.push_back({0, 3, 0});
    dome.materials.emplace_back();
    const GameDir none(data.path()); // no game's files: the pipelines need none

    std::vector<std::pair<Upscaler, const char*>> upscalers{{Upscaler::Taa, "TAA"}};
    if (SceneBindings::context(display).caps().fsr3) upscalers.emplace_back(Upscaler::Fsr3, "FSR 3.1");
    for (const auto& [upscaler, called] : upscalers) {
        CAPTURE(called);
        SceneOptions settings;
        settings.modern_lighting = true;
        settings.shadow_size = 512;
        settings.smaa = SmaaPreset::Off;
        settings.msaa = 1;
        settings.upscaler = upscaler;
        settings.render_scale = 0.75f;
        display.set_scene_options(settings, shaders);
        auto& device = SceneBindings::context(display);
        REQUIRE(device.scene_motion());
        const auto spawns = display.make_resource<SpawnRenderer>(shaders);
        const auto objects = display.make_resource<ObjectRenderer>(shaders);
        const auto weather = display.make_resource<WeatherRenderer>(shaders);
        const auto fire = display.make_resource<FireRenderer>(shaders);
        const auto geometry = display.make_resource<WorldGeometryRenderer>(shaders);
        const auto decals = display.make_resource<WorldDecalRenderer>(shaders);
        const auto bolts = display.make_resource<SpellFxRenderer>(shaders);
        const auto rings = display.make_resource<TargetRingRenderer>(shaders);
        const auto particles = display.make_resource<ParticleRenderer>(none, shaders);
        const auto plants = display.make_resource<FloraRenderer>(zone, shaders);
        const auto actors = display.make_resource<ActorRenderer>(std::make_shared<const assets::CharacterLibrary>(), shaders);
        const auto heavens = display.make_resource<SkyRenderer>(sky, shaders);
        const auto walls = display.make_resource<ZoneRenderer>(zone, shaders);
        walls->set_lighting(classic_full_bright());
        std::vector<std::byte> rgba;
        for (int i = 0; i < 3; ++i) { // the third is made of the two before it too
            REQUIRE(window.poll_events());
            const auto result = display.frame(true, false, [] {}, [&](FrameTarget& target) {
                REQUIRE(target.recording);
                device.begin_scene(*target.recording, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
                game::ViewDistance far;
                far.fog_start = 500.0f;
                far.fog_end = 900.0f;
                walls->draw(*target.recording, glm::mat4(1.0f), {0, 0, 2}, far, 0, ZonePhase::Opaque);
                device.begin_translucent(*target.recording);
            }, [&](FrameTarget& target) {
                device.begin_overlay(*target.recording);
                REQUIRE(device.request_frame([&](std::vector<std::byte> pixels, std::uint32_t, std::uint32_t) {
                    rgba = std::move(pixels);
                }));
            });
            REQUIRE(result);
            REQUIRE(result->submitted);
        }
        const auto size = display.swapchain_extent();
        const auto centre = (std::size_t{size.height / 2} * size.width + size.width / 2) * 4;
        REQUIRE(rgba.size() == std::size_t{size.width} * size.height * 4);
        CHECK(rgba.at(centre + 2) > rgba.at(centre)); // the blue wall, not the red behind it
    }
    REQUIRE_FALSE(display.device_lost());
}

TEST_CASE("Vulkan renderer: every renderer of the scene is made for a temporal upscaler's"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    check_scene_motion("vulkan");
}

#ifdef HAILSTONE_METAL_MODULE
// A device made again and again with the same settings compiles less each time and at last nothing; other settings add
// their own, also after the files of the runs before were read.
TEST_CASE("Metal renderer: pipelines one run compiles are kept for the next, and new ones beside them"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("kept_pipelines");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice("metal", HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == "metal");
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    auto window = choice.open(desc);
    const auto files = [&] {
        std::vector<std::string> names;
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(data.path(), ec), end; !ec && it != end; it.increment(ec)) {
            const auto name = path_utf8(it->path().filename());
            if (name.starts_with(metal::kArchivePrefix)) names.push_back(name);
        }
        std::ranges::sort(names);
        return names;
    };
    const auto run = [&](Upscaler upscaler) {
        Display display(choice, window, true);
        SceneOptions settings;
        settings.modern_lighting = true;
        settings.shadow_size = 512;
        settings.msaa = 1;
        settings.smaa = SmaaPreset::Off;
        settings.upscaler = upscaler;
        settings.render_scale = 0.75f;
        display.set_scene_options(settings, shaders);
        const auto objects = display.make_resource<ObjectRenderer>(shaders);
        const auto fire = display.make_resource<FireRenderer>(shaders);
        const auto decals = display.make_resource<WorldDecalRenderer>(shaders);
        REQUIRE_FALSE(display.device_lost());
    };
    // Until a run finds everything: one may end before its last pipelines are in the file.
    const auto settle = [&](Upscaler upscaler) {
        auto before = files();
        for (int i = 0; i < 8; ++i) {
            run(upscaler);
            const auto after = files();
            if (after == before) return after;
            before = after;
        }
        FAIL("each run still adds pipelines");
        return before;
    };
    const auto first = settle(Upscaler::Fsr1);
    REQUIRE_FALSE(first.empty());
    for (const auto& name : first) CHECK(name.ends_with(metal::kArchiveSuffix)); // none cut short
    const auto both = settle(Upscaler::Taa);
    CHECK(both.size() > first.size());
    CHECK(std::ranges::includes(both, first));
    run(Upscaler::Fsr1); // still all there
    CHECK(files() == both);
}

TEST_CASE("Metal renderer: every renderer of the scene is made for a temporal upscaler's"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    check_scene_motion("metal");
}
#endif

// Frames with vertical sync off, on and off again, some of them read back: each is the one it was asked for before.
// Metal's window is shown: with vertical sync off some of its frames get one of the display's images and the others
// one of the renderer's own, and either can be read back.
static void check_unsynced(const char* name, bool hidden) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("unsynced");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
    REQUIRE(choice.name() == name);
    platform::WindowDesc desc;
    desc.hidden = hidden;
    desc.width = 320;
    desc.height = 240;
    auto window = choice.open(desc);
    Display display(choice, window, true);
    SceneOptions settings;
    settings.shadow_size = 0;
    settings.smaa = SmaaPreset::Off;
    display.set_scene_options(settings, shaders);
    for (const Vsync vsync : {Vsync::Off, Vsync::On, Vsync::Off}) {
        CAPTURE(static_cast<int>(vsync));
        display.set_vsync(vsync);
        const int frames = vsync == Vsync::Off ? 400 : 20;
        int drawn = 0, asked = 0, read = 0;
        bool red = false; // the frame being drawn
        const auto from = std::chrono::steady_clock::now();
        for (int i = 0; i < frames; ++i) {
            REQUIRE(window.poll_events());
            auto& device = SceneBindings::context(display);
            red = !red;
            if (i % 9 == 8 || i + 5 > frames) { // one now and then, of either colour, and some in a row
                ++asked;
                REQUIRE(device.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                    REQUIRE(pixels.size() == std::size_t{w} * h * 4);
                    CHECK((pixels[0] > pixels[2]) == red);
                    ++read;
                }));
            }
            const auto result = display.frame(true, false, [] {}, [&](FrameTarget& target) {
                device.begin_scene(*target.recording, red ? glm::vec4(1, 0, 0, 1) : glm::vec4(0, 0, 1, 1));
                device.begin_translucent(*target.recording);
            }, [&](FrameTarget& target) { device.begin_overlay(*target.recording); });
            if (!result) continue; // the swap chain was made again
            CHECK(result->submitted);
            ++drawn;
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        const auto waits = display.frame_waits();
        MESSAGE(display.present_mode(), ": ", drawn / seconds, " frames/s, ", waits.shown_mean * 100.0f, " % drawable, ",
                waits.display_mean_ms, " ms for the display, ", read, " of ", asked, " read back");
        CHECK(drawn >= frames - 3);
        CHECK(read >= asked - 3);
    }
    REQUIRE_FALSE(display.device_lost());
}

TEST_CASE("Vulkan renderer: frames without vertical sync are read back as they were drawn"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    check_unsynced("vulkan", true);
}

#ifdef HAILSTONE_METAL_MODULE
TEST_CASE("Metal renderer: frames without vertical sync are read back as they were drawn, shown or not"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    check_unsynced("metal", false);
}
#endif

TEST_CASE("Vulkan renderer: clouds the world hid come out as they would have been"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    test::ScopedEnv forced("HAILSTONE_GPU_FALLBACKS", "tile-memory");
    check_hidden_clouds("vulkan");
}

#ifdef HAILSTONE_METAL_MODULE
TEST_CASE("Metal renderer: clouds the world hid come out as they would have been"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    check_hidden_clouds("metal");
}
#endif

TEST_CASE("Vulkan renderer: the parts for a GPU with tile memory draw the same picture"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    test::ScopedEnv forced("HAILSTONE_GPU_FALLBACKS", "tile-memory"); // a GPU of the usual kind has them only by name
    check_tile_memory("vulkan");
}

#ifdef HAILSTONE_METAL_MODULE
TEST_CASE("Metal renderer: the parts for a GPU with tile memory draw the same picture"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    test::ScopedEnv icb("HAILSTONE_METAL_ICB", "1");
    check_tile_memory("metal");
}
#endif

TEST_CASE("Vulkan renderer: loaded scene draws and reads back before and after recovery"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    check_scene_frame("vulkan");
}

#ifdef HAILSTONE_METAL_MODULE
TEST_CASE("Metal renderer: loaded scene draws and reads back before and after recovery"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    check_scene_frame("metal");
}
#endif
#endif
