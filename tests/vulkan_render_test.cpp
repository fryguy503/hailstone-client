#include <doctest/doctest.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <span>
#include <utility>

#include <imgui.h>

#include "app/world_objects.h"
#include "assets/zone.h"
#include "core/game_dir.h"
#include "core/png_write.h"
#include "game/view_distance.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "scratch_dir.h"
#include "ui/imgui_layer.h"
#include "ui/lua/lua_host.h"

namespace {

// Only the test's render() call sees this replacement for volk's entry point. Maps before the selected
// failure go through to the real driver, including the vertex buffer when the index map fails.
struct FailUpload {
    static inline PFN_vkMapMemory real_map;
    static inline int remaining;

    static VKAPI_ATTR VkResult VKAPI_CALL map(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                             VkDeviceSize size, VkMemoryMapFlags flags, void** p) {
        if (--remaining == 0) return VK_ERROR_MEMORY_MAP_FAILED;
        return real_map(device, memory, offset, size, flags, p);
    }
    explicit FailUpload(int nth) {
        remaining = nth;
        real_map = std::exchange(vkMapMemory, &map);
    }
    ~FailUpload() { vkMapMemory = real_map; }
};

} // namespace

using namespace hailstone;

// Opt in with HAILSTONE_TEST_SHADER_DIR pointing at the built client's shaders. No game files or server needed.
TEST_CASE("Vulkan renderer: zone changes, failed UI uploads and simulated device loss"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("object_renderer");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    render::SceneOptions options;
    options.shadow_size = 512;
    options.light_shadows = 0;
    vk.set_scene_options(options, shaders);
    SUBCASE("ImGui retries an interrupted atlas, vertex or index upload before reusing the HUD") {
        auto layer = std::make_unique<ui::ImGuiLayer>(window, vk);
        REQUIRE(vk.hud_cache_supported());
        const auto draw = [&](int fail_at) {
            REQUIRE(window.poll_events());
            layer->new_frame();
            layer->start_live_overlays(true);
            ImGui::GetBackgroundDrawList()->AddText({20, 20}, IM_COL32_WHITE, "Upload test");
            const auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            if (fail_at) {
                FailUpload failure(fail_at);
                layer->render(*frame, true);
                CHECK(FailUpload::remaining == 0);
            } else {
                layer->render(*frame, true);
            }
            REQUIRE(vk.end_frame(*frame).submitted);
            CHECK(vk.hud_cache_valid() == (fail_at == 0));
            CHECK_FALSE(vk.device_lost());
        };
        draw(1); // new font atlas
        draw(0);
        draw(1); // vertex buffer
        draw(0);
        draw(2); // index buffer
        draw(0);
        layer.reset();
        CHECK(ui::ui_font(1) == nullptr);
        CHECK(ui::chat_font(0) == nullptr);
        CHECK(ui::plate_font() == nullptr);
    }
    SUBCASE("Changing zones reuses the pipelines and forgets the old casters and textures") {
        GameDir game(data.path());
        std::unique_ptr<app::WorldObjects> objects;
        {
            // Make a rebuild on either unload or load fail even if the driver has a warm pipeline cache.
            test::ScratchDir startup("object_shaders");
            for (const char* name : {"object.vert.spv", "object.frag.spv", "object_shadow.vert.spv",
                                     "object_shadow.frag.spv", "object_point_shadow.vert.spv", "object_point_shadow.frag.spv"})
                std::filesystem::copy_file(shaders / name, startup.path() / name);
            objects = std::make_unique<app::WorldObjects>(vk, game, startup.path());
        }

        assets::Mesh mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back().frames = {"door.png"};
        render::SceneLighting lighting;
        lighting.shadow_view_proj[0] = glm::mat4(1.0f);
        assets::Zone zone;
        for (int pass = 0; pass < 3; ++pass) {
            zone.name = "test" + std::to_string(pass);
            objects->set_zone(&zone, nullptr);
            auto* renderer = objects->renderer();
            renderer->set_lighting(lighting);
            bool loaded = false;
            const auto read = [&](std::string_view name) -> std::optional<std::vector<std::byte>> {
                if (name != "door.png") return std::nullopt;
                loaded = true;
                const std::array pixel{std::byte{0xff}, static_cast<std::byte>(pass), std::byte{0}, std::byte{0xff}};
                const auto png = encode_png_rgba(pixel, 1, 1);
                const auto bytes = std::as_bytes(std::span(png));
                return std::vector<std::byte>(bytes.begin(), bytes.end());
            };
            REQUIRE(renderer->add_model(mesh, read) == 0);
            CHECK(loaded);
            const std::array instances{render::ObjectRenderer::Instance{0}};
            for (unsigned i = 0; i < render::VkContext::kFramesInFlight; ++i) {
                REQUIRE(window.poll_events());
                const auto frame = vk.begin_frame_commands();
                REQUIRE(frame);
                renderer->prepare(*frame, instances);
                CHECK(renderer->any_in_reach(glm::vec3(0.0f), 5.0f));
                vk.begin_shadow_cascade(*frame, 0);
                renderer->draw_shadow(*frame, 0);
                vk.end_shadow_cascade(*frame);
                vk.begin_scene(*frame, glm::vec4(0.0f));
                renderer->draw_prepared(*frame, glm::mat4(1.0f), glm::vec3(0.0f), {});
                REQUIRE(vk.end_frame(*frame).submitted);
            }
            objects->set_zone(nullptr, nullptr);
            CHECK_FALSE(objects->renderer()->any_in_reach(glm::vec3(0.0f), 5.0f));
            REQUIRE_FALSE(vk.device_lost());
        }
    }
    SUBCASE("Simulating device loss skips the driver fault query") {
        vk.simulate_device_lost();
        CHECK_FALSE(vk.begin_frame_commands());
        CHECK(vk.device_lost());
        CHECK(vk.device_lost_reason() == "simulated by /debug_gpulost");
    }
}
