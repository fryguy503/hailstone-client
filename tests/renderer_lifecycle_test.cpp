#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <utility>

#include "app/item_preview_view.h"
#include "core/game_dir.h"
#include "game/particles.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/actor_capacity.h"
#include "render/actor_renderer.h"
#include "render/particle_renderer.h"
#include "render/pipeline_objects.h"
#include "scratch_dir.h"
#include "ui/imgui_vk_textures.h"
#include "ui/web_textures.h"
#include "web/browser_host.h"

using namespace hailstone;

TEST_CASE("Actor resources leave room for other pools and grow previews only on demand") {
    using namespace render;
    constexpr std::uint32_t budget = 500000;
    const auto world = actor_texture_capacity(65535, budget, 2, true);
    const auto preview = actor_texture_capacity(65535, budget, 2, false);
    CHECK(2 * (world + 2 + 3 * (preview + 2)) <= budget / 4);
    CHECK(actor_texture_capacity(59, budget, 2, true) == 59);
    CHECK(actor_texture_capacity(65536, 0, 2, true) == 65535);
    CHECK(preview_capacity(1, preview, 64) == 64);
    CHECK(preview_capacity(65, preview, 64) == 128);
    CHECK(preview_capacity(58, 59, 64) == 59);
    CHECK(preview_capacity(64000, 65536, 256) == 65536);
}

TEST_CASE("Actor bone overflow keeps focus and visible actors before shadow-only work in stable draw order") {
    using R = render::ActorRenderer;
    using P = R::PosePriority;
    std::array<R::PoseJob, 4> jobs{{
        {0, nullptr, 0, 3, false, P::Shadow},
        {1, nullptr, 0, 4, false, P::Visible},
        {2, nullptr, 0, 3, false, P::Focus},
        {3, nullptr, 0, 1, false, P::Visible},
    }};
    CHECK(R::fit_poses(jobs, 11) == 11);
    CHECK(jobs[0].first == 0);
    CHECK(jobs[3].first == 10);
    CHECK(R::fit_poses(jobs, 8) == 8);
    CHECK(jobs[0].first == 8);
    CHECK(jobs[1].first == 3);
    CHECK(jobs[2].first == 0);
    CHECK(jobs[3].first == 7);
    CHECK(R::fit_poses(jobs, 4) == 4);
    CHECK(jobs[1].first == 4);
    CHECK(jobs[2].first == 0);
    CHECK(jobs[3].first == 3);
    for (std::size_t i = 0; i < jobs.size(); ++i) CHECK(jobs[i].actor == i);
}

namespace {

struct PageTransport final : web::Transport {
    explicit PageTransport(std::vector<std::byte>& bytes) : input(bytes) {}
    bool start(std::string&) override { return true; }
    void send(std::span<const std::byte>) override {}
    std::size_t receive(std::span<std::byte> out) override {
        const auto n = std::min(input.size(), out.size());
        std::copy_n(input.begin(), n, out.begin());
        input.erase(input.begin(), input.begin() + static_cast<std::ptrdiff_t>(n));
        return n;
    }
    bool alive() override { return true; }
    void stop(int) override {}
    std::vector<std::byte>& input;
};

// Keep the driver for valid operations. Inject only descriptor allocation errors and inspect the type
// submitted to the real driver, on the same thread that owns this test's window.
struct DescriptorProbe {
    static inline PFN_vkAllocateDescriptorSets allocate;
    static inline PFN_vkDestroyDescriptorPool destroy;
    static inline PFN_vkUpdateDescriptorSets update;
    static inline PFN_vkCreateImageView make_view;
    static inline bool fail_view;
    static inline int tries, destroyed, writes;
    static inline VkResult failure;
    static VKAPI_ATTR VkResult VKAPI_CALL create_view(VkDevice d, const VkImageViewCreateInfo* info,
                                                     const VkAllocationCallbacks* callbacks, VkImageView* out) {
        if (std::exchange(fail_view, false)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        return make_view(d, info, callbacks, out);
    }
    static VKAPI_ATTR VkResult VKAPI_CALL request(VkDevice d, const VkDescriptorSetAllocateInfo* info,
                                                 VkDescriptorSet* set) {
        ++tries;
        return failure == VK_SUCCESS ? allocate(d, info, set) : failure;
    }
    static VKAPI_ATTR void VKAPI_CALL drop(VkDevice d, VkDescriptorPool pool, const VkAllocationCallbacks* callbacks) {
        ++destroyed;
        destroy(d, pool, callbacks);
    }
    static VKAPI_ATTR void VKAPI_CALL write(VkDevice d, std::uint32_t count, const VkWriteDescriptorSet* w,
                                           std::uint32_t copies, const VkCopyDescriptorSet* c) {
        if (count == 1 && w->dstBinding == 0 && w->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE &&
            w->pImageInfo->sampler == VK_NULL_HANDLE)
            ++writes;
        update(d, count, w, copies, c);
    }
    explicit DescriptorProbe(VkDevice device) {
        tries = destroyed = writes = 0;
        failure = VK_SUCCESS;
        fail_view = false;
        ui::init_imgui_textures(device);
        make_view = std::exchange(vkCreateImageView, &create_view);
        allocate = std::exchange(vkAllocateDescriptorSets, &request);
        destroy = std::exchange(vkDestroyDescriptorPool, &drop);
        update = std::exchange(vkUpdateDescriptorSets, &write);
    }
    ~DescriptorProbe() {
        vkCreateImageView = make_view;
        vkUpdateDescriptorSets = update;
        vkDestroyDescriptorPool = destroy;
        vkAllocateDescriptorSets = allocate;
        ui::shutdown_imgui_textures();
    }
};

} // namespace

TEST_CASE("Vulkan renderer: descriptor errors, interrupted pipeline creation and reader changes"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("renderer_lifetime");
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
    const auto view = vk.overlay_depth_view();
    REQUIRE(view != VK_NULL_HANDLE);
    constexpr auto layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    {
        DescriptorProbe probe(vk.device());
        DescriptorProbe::failure = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        CHECK(ui::add_imgui_texture(view, layout) == VK_NULL_HANDLE);
        CHECK(DescriptorProbe::tries == 1);
        CHECK(DescriptorProbe::destroyed == 1);
    }
    {
        DescriptorProbe probe(vk.device());
        auto set = ui::add_imgui_texture(view, layout);
        REQUIRE(set != VK_NULL_HANDLE);
        ui::update_imgui_texture(set, view, layout);
        CHECK(DescriptorProbe::writes == 2);
        DescriptorProbe::failure = VK_ERROR_OUT_OF_HOST_MEMORY;
        CHECK(ui::add_imgui_texture(view, layout) == VK_NULL_HANDLE);
        CHECK(DescriptorProbe::tries == 2);
        CHECK(DescriptorProbe::destroyed == 0);
        ui::remove_imgui_texture(set);
        DescriptorProbe::failure = VK_SUCCESS;
        set = ui::add_imgui_texture(view, layout);
        REQUIRE(set != VK_NULL_HANDLE);
        ui::remove_imgui_texture(set);
    }

    auto allocated = [&] {
        vk.wait_idle();
        std::uint64_t bytes = 0;
        for (const auto& heap : vk.heap_use()) bytes += heap.allocated;
        return bytes;
    };
    const auto before = allocated();
    test::ScratchDir partial("actor_shaders");
    for (const char* name : {"actor.vert.spv", "actor_preview.frag.spv", "actor.frag.spv"})
        std::filesystem::copy_file(shaders / name, partial.path() / name);
    // The scene draws the colour passes, then fails trying to load the missing silhouette shader.
    CHECK_THROWS_AS(render::ActorRenderer(vk, nullptr, partial.path()), std::runtime_error);
    CHECK(allocated() == before);
    {
        // A preview needs none of the silhouette or shadow pipelines.
        render::ActorRenderer preview(vk, nullptr, partial.path(), nullptr, false);
        CHECK(allocated() > before);
    }
    CHECK(allocated() == before);

    GameDir game(data.path());
    {
        DescriptorProbe probe(vk.device());
        auto library = std::make_shared<assets::CharacterLibrary>();
        app::ItemPreviewView preview(vk, game, library, shaders);
        auto model = std::make_shared<assets::CharacterModel>();
        model->parents = {-1};
        model->order = {0};
        model->bone_names = {"root"};
        model->clips[""].tracks = {{assets::BonePose{}}};
        preview.set_subject(model, std::make_shared<assets::CharacterMesh>(), 1.0f, 0.0f, true);
        std::array<void*, render::VkContext::kFramesInFlight> ids{};
        DescriptorProbe::writes = 0;
        for (int i = 0; i < 5; ++i) {
            REQUIRE(window.poll_events());
            const auto slot = vk.next_frame_slot();
            void* id = preview.image(40 + i * 4, 60);
            REQUIRE(id != nullptr);
            if (ids[slot]) CHECK(ids[slot] == id);
            ids[slot] = id;
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            DescriptorProbe::fail_view = i == 4;
            preview.record(*frame);
            CHECK_FALSE(DescriptorProbe::fail_view);
            // Both slots resize once. A failed second resize keeps its previous view and descriptor.
            CHECK(DescriptorProbe::writes == std::min(i + 1, 4));
            vk.begin_scene(*frame, glm::vec4(0.0f));
            REQUIRE(vk.end_frame(*frame).submitted);
        }
    }
    CHECK(allocated() == before);

    {
        DescriptorProbe probe(vk.device());
        std::vector<std::byte> input = web::encode_message(web::Ready{});
        web::BrowserHost host([&] { return std::make_unique<PageTransport>(input); });
        const auto tab = host.open("https://example.org/", {});
        REQUIRE(tab != 0);
        host.poll(0);
        ui::WebTextures browser(vk);
        for (std::uint16_t side : std::array<std::uint16_t, 2>{16, 32}) {
            web::Frame page;
            page.tab = tab;
            page.width = page.height = side;
            web::FrameRect all;
            all.width = all.height = side;
            all.bgra.resize(std::size_t{side} * side * 4);
            page.rects.push_back(std::move(all));
            input = web::encode_message(page);
            host.poll(side);
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            DescriptorProbe::fail_view = side == 32;
            browser.record(*frame, host);
            CHECK_FALSE(DescriptorProbe::fail_view);
            CHECK(browser.texture(tab).id != nullptr);
            CHECK(browser.texture(tab).width == 16);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            REQUIRE(vk.end_frame(*frame).submitted);
        }
    }
    CHECK(allocated() == before);

    render::ParticleRenderer particles(vk, game, shaders);
    game::ParticleSystem system;
    assets::EmitterDefinition definition;
    definition.texture = "same.bmp";
    const auto index = system.add_definition(std::move(definition));
    system.set_still(1, index, std::vector<game::Particle>(1));
    int reads = 0;
    const auto missing = [&](const std::string&) {
        ++reads;
        return std::optional<std::vector<std::byte>>{};
    };
    particles.set_texture_reader(missing);
    particles.request_textures(system);
    particles.request_textures(system);
    CHECK(reads == 1);
    // Replace the reader before the old ticket is taken. The same name must be requested again.
    particles.set_texture_reader(missing);
    particles.prepare(system);
    CHECK(reads == 2);
}
