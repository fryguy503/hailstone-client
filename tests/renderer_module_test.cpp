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

TEST_CASE("Renderer module menu lists installed choices without loading unselected code") {
    test::ScratchDir install("renderer_menu");
    const auto dir = install.path() / "renderers";
    std::filesystem::create_directory(dir);
    const RendererChoice only_default("vulkan", install.path());
    REQUIRE(only_default.menu().size() == 1);
    CHECK_FALSE(only_default.portable());
    for (const auto* name : {"other", "vulkan", "opengl"}) {
        const auto file = std::string("hailstone_") + name + std::string(platform::shared_library_suffix());
        std::filesystem::copy_file(HAILSTONE_RENDERER_FIXTURE, dir / file);
    }
    const RendererChoice choices("vulkan", install.path());
    REQUIRE(choices.menu().size() == 3);
    CHECK(choices.menu()[0].key == "vulkan");
    CHECK(choices.menu()[1].key == "rhi_vulkan");
    CHECK(choices.menu()[2].key == "opengl");
    CHECK_THROWS_AS(RendererChoice("rhi_vulkan", install.path()), std::runtime_error);
}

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
