// The renderer module's loader (render/renderer_module.h), its fallback (render/renderer_choice.h) and the order the
// module records a frame in.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>

#include <SDL3/SDL_hints.h>

#include "app/startup_error.h"
#include "core/build_info.h"
#include "platform/shared_library.h"
#include "platform/window.h"
#include "render/renderer_choice.h"
#include "render/renderer_module.h"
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
            SDL_SetHint(SDL_HINT_EGL_LIBRARY, "hailstone-has-no-such-library");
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

TEST_CASE("Renderer module: scene scheduling preserves opaque depth, colour and water dependencies") {
    const RendererChoice choice("vulkan", HAILSTONE_RENDERER_TREE);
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
    check({true}, "DCSOAMWGBEF");
    check({true, true}, "SDCOAMWGBEF");
    check({true, true, true, true}, "DSOACMWGBEF");
    check({true, false, false, true, true}, "DOACMGSWBEF");
    trace.clear();
    const auto abort_frame = [] { throw std::runtime_error("failed pass"); };
    CHECK_THROWS_AS(api->prepare({lighting, {}, abort_frame, reflection, begin}), std::runtime_error);
    CHECK(trace == "l");
}
#endif
