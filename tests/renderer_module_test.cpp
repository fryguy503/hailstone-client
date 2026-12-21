#include <doctest/doctest.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "platform/shared_library.h"
#include "render/renderer_module.h"
#include "render/renderer_choice.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {
rhi::Device* create(const rhi::DeviceOptions&, rhi::Error&) { return nullptr; }
void destroy(rhi::Device*) {}
constexpr rhi::Backend builtin{rhi::kAbi, sizeof(rhi::Backend), "test_3", create, destroy, rhi::Surface::Vulkan};
static_assert(!std::is_copy_constructible_v<RendererModule> && !std::is_copy_assignable_v<RendererModule>);
static_assert(std::is_nothrow_move_constructible_v<RendererModule> && std::is_nothrow_move_assignable_v<RendererModule>);
} // namespace

TEST_CASE("Renderer module validates the built-in table before exposing its functions") {
    auto source = builtin;
    SUBCASE("Accept all supported surface types") {
        for (auto surface : {rhi::Surface::Native, rhi::Surface::Vulkan, rhi::Surface::OpenGL}) {
            source.surface = surface;
            auto module = RendererModule::builtin(source, "test_3");
            CHECK(module.backend().surface == surface);
            CHECK(module.backend().create == create);
            CHECK(module.backend().destroy == destroy);
        }
        return;
    }
    SUBCASE("Other ABI") { ++source.abi; }
    SUBCASE("Truncated table") { --source.size; }
    SUBCASE("Missing name") { source.name = nullptr; }
    SUBCASE("Wrong name") { source.name = "other"; }
    SUBCASE("Missing create") { source.create = nullptr; }
    SUBCASE("Missing destroy") { source.destroy = nullptr; }
    SUBCASE("Unknown window surface") { source.surface = static_cast<rhi::Surface>(99); }
    CHECK_THROWS_AS(RendererModule::builtin(source, "test_3"), std::runtime_error);
}

TEST_CASE("Renderer module rejects paths and non-ASCII names before library lookup") {
    test::ScratchDir directory("renderer_name");
    for (const std::string_view name : {"", ".", "../fixture", "a/b", "a\\b", "a:b", "a.dll", "DX12", "a b",
                                        "a-b", "a\xc3\xa9"}) {
        CAPTURE(name);
        auto source = builtin;
        source.name = name.data();
        CHECK_THROWS_AS(RendererModule::builtin(source, name), std::runtime_error);
        CHECK_THROWS_AS(RendererModule::load(directory.path(), name), std::runtime_error);
    }
    CHECK_THROWS_AS(RendererModule::load(directory.path(), std::string_view("a\0b", 3)), std::runtime_error);
}

TEST_CASE("Renderer module refuses a Vulkan table without the native scene interface") {
    auto source = builtin;
    source.name = "vulkan";
    CHECK_THROWS_WITH(RendererModule::builtin(source, "vulkan"), doctest::Contains("hailstone_vulkan_scene_v1"));
}

TEST_CASE("Renderer module selection resolves the old Vulkan name and requires a matching module") {
    CHECK(RendererChoice::canonical("vulkan") == "vulkan");
    CHECK(RendererChoice::canonical("rhi_vulkan") == "vulkan");
    for (const std::string_view name : {"dx12", "opengl", "fixture", "rhi_other"})
        CHECK(RendererChoice::canonical(name) == name);
    test::ScratchDir install("renderer_menu");
    const auto dir = install.path() / "renderers";
    std::filesystem::create_directory(dir);
    const auto add = [&](const char* name) {
        const auto file = std::string("hailstone_") + name + std::string(platform::shared_library_suffix());
        std::filesystem::copy_file(HAILSTONE_RENDERER_FIXTURE, dir / file);
    };
    add("fixture");
    add("rhi_vulkan");
    for (const auto* name : {"vulkan", "rhi_vulkan"})
        CHECK_THROWS_WITH(RendererChoice(name, install.path()), doctest::Contains("Cannot load renderer"));
    CHECK(RendererChoice("fixture", install.path()).menu().empty());

    // These are deliberately mismatched libraries. Discover them for the menu,
    // but only validate their tables when selected.
    for (const auto* name : {"vulkan", "dx12", "opengl"}) add(name);
    const RendererChoice choices("fixture", install.path());
    CHECK(choices.portable());
    CHECK(choices.window({}).surface == platform::WindowSurface::Native);
    REQUIRE(choices.menu().size() == 3);
    CHECK(choices.menu()[0].key == "vulkan");
    CHECK(choices.menu()[1].key == "dx12");
    CHECK(choices.menu()[2].key == "opengl");
    for (const auto* name : {"vulkan", "rhi_vulkan"})
        CHECK_THROWS_WITH(RendererChoice(name, install.path()), doctest::Contains("hailstone_vulkan_scene_v1"));
}

#ifdef HAILSTONE_RENDERER_TREE
TEST_CASE("Renderer module selection uses native Vulkan for both names without creating a device") {
    for (const auto* name : {"vulkan", "rhi_vulkan"}) {
        CAPTURE(name);
        const RendererChoice choice(name, HAILSTONE_RENDERER_TREE);
        CHECK_FALSE(choice.portable());
        platform::WindowDesc desc;
        desc.surface = platform::WindowSurface::Native;
        CHECK(choice.window(desc).surface == platform::WindowSurface::Vulkan);
        REQUIRE_FALSE(choice.menu().empty());
        CHECK(choice.menu().front().key == "vulkan");
        for (const auto& item : choice.menu()) CHECK(item.key != "rhi_vulkan");
    }
}
#endif

TEST_CASE("Renderer module loads only the selected file and keeps it loaded across moves") {
    test::ScratchDir directory("renderer_module");
    const std::filesystem::path fixture = HAILSTONE_RENDERER_FIXTURE;
    const auto path = directory.path() / ("hailstone_fixture" + std::string(platform::shared_library_suffix()));
    CHECK_THROWS_AS(RendererModule::load(directory.path(), "fixture"), std::runtime_error);
    std::filesystem::copy_file(fixture, path);
    CHECK_THROWS_AS(RendererModule::load(directory.path(), "missing"), std::runtime_error);
    const auto other = directory.path() / ("hailstone_other" + std::string(platform::shared_library_suffix()));
    std::filesystem::copy_file(fixture, other);
    CHECK_THROWS_AS(RendererModule::load(directory.path(), "other"), std::runtime_error);
    {
        auto module = RendererModule::load(directory.path(), "fixture");
        const auto& table = module.backend();
        auto moved = std::move(module);
        auto target = RendererModule::builtin(builtin, "test_3");
        target = std::move(moved);
        CHECK(&target.backend() == &table);
        CHECK(std::string_view(table.name) == "fixture");
        rhi::Error error{};
        CHECK(table.create({}, error) == nullptr);
        CHECK(error.text[0] == '!');
    }
    CHECK(std::filesystem::remove(path));
}
