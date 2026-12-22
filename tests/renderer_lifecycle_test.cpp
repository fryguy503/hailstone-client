#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "app/item_preview_view.h"
#include "core/game_dir.h"
#include "game/particles.h"
#include "game/view_distance.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/actor_capacity.h"
#include "render/actor_renderer.h"
#include "render/flora_renderer.h"
#include "render/particle_renderer.h"
#include "render/render_quality.h"
#include "render/zone_texture_stream.h"
#include "render/pipeline_objects.h"
#include "scratch_dir.h"
#include "ui/imgui_vk_textures.h"
#include "ui/web_textures.h"
#include "web/browser_host.h"

using namespace hailstone;

TEST_CASE("Quality presets preserve defaults, allow overrides and bound the UI keys") {
    using namespace render;
    const auto original = render_quality({});
    CHECK(original.culling == CullMode::Adaptive);
    CHECK_FALSE(original.streaming);
    CHECK_FALSE(original.indirect);
    const auto economy = render_quality({1});
    CHECK(economy.culling == CullMode::Adaptive);
    CHECK(economy.streaming);
    CHECK(economy.animation_lod);
    CHECK_FALSE(economy.materials);
    const auto balanced = render_quality({2});
    CHECK(balanced.horizons);
    CHECK(balanced.materials);
    CHECK_FALSE(balanced.reflections);
    const auto cinema = render_quality({3, 3, 1, 2});
    CHECK(cinema.culling == CullMode::Gpu);
    CHECK_FALSE(cinema.streaming);
    CHECK(cinema.animation_lod);
    CHECK(cinema.reflections);
    CHECK(cinema.atmosphere);
    CHECK(cinema.indirect);
    CHECK_FALSE(original.world_light);
    CHECK_FALSE(balanced.world_fx);
    CHECK(cinema.world_light);
    CHECK(cinema.world_fx);
    CHECK_FALSE(render_quality({3, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1}).world_light);
    CHECK(quality_limit("world_fx") == 2);
    CHECK(quality_limit("animation_lod") == 2);
    CHECK(quality_limit("render_preset") == 3);
    CHECK(quality_limit("unknown") == -1);
}

TEST_CASE("No rendering preset changes GPU culling") {
    using namespace render;
    for (int preset = 0; preset <= quality_limit("render_preset"); ++preset) {
        CHECK(render_quality({preset}).culling == CullMode::Adaptive);
        CHECK(render_quality({preset, 1}).culling == CullMode::Cpu);
        CHECK(render_quality({preset, 2}).culling == CullMode::Adaptive);
        CHECK(render_quality({preset, 3}).culling == CullMode::Gpu);
    }
    CHECK(shown_quality_choice("gpu_culling", 0) == 2);
    CHECK(shown_quality_choice("gpu_culling", 1) == 1);
    CHECK(shown_quality_choice("gpu_culling", 3) == 3);
    CHECK(shown_quality_choice("render_preset", 0) == 0);
    // A lost device still falls back to the CPU's path.
    SceneOptions options;
    options.quality.culling = CullMode::Gpu;
    options.limit_after_device_loss();
    CHECK(options.quality.culling == CullMode::Cpu);
}

TEST_CASE("The viewer culls as the game does unless HAILSTONE_GPU_CULL says otherwise") {
    using namespace render;
    constexpr const char* kName = "HAILSTONE_GPU_CULL";
    constexpr const char* kOldName = "NMSC_GPU_CULL"; // core::env still reads it
    // An empty value is read as CPU, so unsetting has to remove the variable.
    const auto set = [](const char* name, const char* value) {
#ifdef _WIN32
        _putenv_s(name, value ? value : "");
#else
        if (value) setenv(name, value, 1);
        else unsetenv(name);
#endif
    };
    const auto get = [](const char* name) -> std::optional<std::string> {
        if (const char* value = std::getenv(name)) return value;
        return std::nullopt;
    };
    const auto before = get(kName), old_before = get(kOldName);
    set(kName, nullptr);
    set(kOldName, nullptr);
    CHECK(viewer_quality().culling == CullMode::Adaptive);
    CHECK_FALSE(viewer_quality().streaming);
    CHECK_FALSE(viewer_quality().materials);
    for (const auto& [value, mode] : {std::pair{"0", CullMode::Cpu}, std::pair{"1", CullMode::Gpu},
                                      std::pair{"auto", CullMode::Adaptive}}) {
        set(kName, value);
        CHECK(viewer_quality().culling == mode);
    }
    set(kName, before ? before->c_str() : nullptr);
    set(kOldName, old_before ? old_before->c_str() : nullptr);
}

TEST_CASE("Ray lighting is a separate opt-in at device creation") {
    CHECK_FALSE(render::DeviceOptions{}.ray_light);
    CHECK(render::quality_limit("ray_light") == -1);
}

TEST_CASE("Character and zone texture detail share heap headroom") {
    using namespace render::zone_stream;
    constexpr std::uint64_t mib = 1 << 20;
    for (auto total : {0u, 3u, 120u, 1024u}) {
        auto bytes = total * mib;
        CHECK(pool_share(bytes, true, true) + pool_share(bytes, false, true) == bytes);
        CHECK(pool_share(bytes, true, true) <= 64 * mib);
        CHECK(pool_share(bytes, false, false) == bytes);
    }
    CHECK(pool_share(120 * mib, true, true) == 30 * mib);
    CHECK(pool_share(120 * mib, true, true, 115 * mib) == 5 * mib);
    CHECK(pool_share(120 * mib, false, true, 200 * mib) == 0);
    CHECK(pool_share(120 * mib, true, false) == 64 * mib);
}

TEST_CASE("Distant vegetation shrinks smoothly before each plant leaves the retained fraction") {
    CHECK(render::flora_coverage(1, 0.75f) == 1);
    CHECK(render::flora_coverage(0.775f, 0.75f) == doctest::Approx(0.5));
    CHECK(render::flora_coverage(0.75f, 0.75f) == 0);
    CHECK(render::flora_coverage(0.23f, 0.5f) == 0);
}

TEST_CASE("Only small, distant, non-focus characters can reduce their animation rate") {
    using render::pose_interval_ms;
    CHECK(pose_interval_ms(89, 1, false) == 0);
    CHECK(pose_interval_ms(130, 1, false) == 33);
    CHECK(pose_interval_ms(300, 2, false) == 66);
    CHECK(pose_interval_ms(300, 20, false) == 0);
    CHECK(pose_interval_ms(300, 1, true) == 0);
}

TEST_CASE("Character detail keeps a wider exit band but always obeys the remaining heap budget") {
    using namespace render;
    CHECK(actor_detail_fits(actor_detail_priority(120.0f, false), 12, 12));
    CHECK_FALSE(actor_detail_fits(actor_detail_priority(121.0f, false), 12, 12));
    CHECK(actor_detail_fits(actor_detail_priority(150.0f, true), 12, 12));
    CHECK_FALSE(actor_detail_fits(actor_detail_priority(151.0f, true), 12, 12));
    CHECK_FALSE(actor_detail_fits(actor_detail_priority(1.0f, true), 12, 11));
}

TEST_CASE("Actor resources leave room for other pools and grow previews only on demand") {
    using namespace render;
    constexpr std::uint32_t budget = 500000;
    const auto world = actor_texture_capacity(65535, budget, 2, true);
    const auto preview = actor_texture_capacity(65535, budget, 2, false);
    CHECK(kActorSetBuffers == 3);
    CHECK(2 * (world + kActorSetBuffers + 3 * (preview + kActorSetBuffers)) <= budget / 4);
    CHECK(actor_texture_capacity(65535, 48, 2, true) == 1);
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

    std::array<R::PoseJob, 4> crowded{{
        {0, nullptr, 0, 1, false, P::Shadow},
        {1, nullptr, 0, 1, false, P::Equipment},
        {2, nullptr, 0, 1, false, P::Visible},
        {3, nullptr, 0, 1, false, P::Focus},
    }};
    CHECK(R::fit_poses(crowded, 2) == 2);
    CHECK(crowded[1].first == 2); // only the all-clips equipment bound touched the view
    CHECK(crowded[2].first == 1);
    CHECK(crowded[3].first == 0);
    CHECK(R::fit_poses(crowded, 3) == 3);
    CHECK(crowded[1].first == 2);
    CHECK(crowded[0].first == 3);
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
    static inline PFN_vkCmdDrawIndexed draw;
    static inline std::uint32_t indices;
    static VKAPI_ATTR void VKAPI_CALL count_draw(VkCommandBuffer cmd, std::uint32_t count, std::uint32_t instances,
                                                std::uint32_t first, std::int32_t vertex, std::uint32_t base) {
        indices += count * instances;
        draw(cmd, count, instances, first, vertex, base);
    }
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
        draw = std::exchange(vkCmdDrawIndexed, &count_draw);
        make_view = std::exchange(vkCreateImageView, &create_view);
        allocate = std::exchange(vkAllocateDescriptorSets, &request);
        destroy = std::exchange(vkDestroyDescriptorPool, &drop);
        update = std::exchange(vkUpdateDescriptorSets, &write);
    }
    ~DescriptorProbe() {
        vkCmdDrawIndexed = draw;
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

    {
        // New world actors may use the placeholder, but neither a visible nor an offscreen body
        // may upload its default mesh ahead of the worker. A meshless actor stays invisible.
        auto library = std::make_shared<assets::CharacterLibrary>();
        render::ActorRenderer actors(vk, library, shaders);
        actors.set_build_budget_ms(0.0);
        actors.set_pose_view(glm::mat4(1.0f), false);
        auto world = std::make_unique<game::WorldState>();
        for (std::uint32_t id : {1u, 2u, 3u}) {
            auto& spawn = world->spawns[id];
            spawn.id = id;
            spawn.race = 1;
            spawn.heights.model_scale = 1.0f;
            if (id == 2) spawn.position.x = 50.0f;
            auto model = std::make_shared<assets::CharacterModel>();
            model->code = id == 3 ? "IVM" : "TST";
            model->parents = {-1};
            model->order = {0};
            model->bone_names = {"root"};
            model->clips[""].tracks = {{assets::BonePose{}}};
            if (id != 3) {
                model->vertices.resize(3);
                model->indices = {0, 1, 2};
                model->parts.resize(1);
                model->parts[0].index_count = 3;
                model->materials.resize(1);
            }
            actors.set_spawn_model(id, model);
        }
        auto frame = vk.begin_frame_commands();
        REQUIRE(frame);
        actors.prepare_spawns(*frame, {}, *world, 0, 0.0f);
        CHECK(actors.stats().undressed == 3);
        CHECK(actors.stats().dressed == 0);
        CHECK(actors.stats().models == 0);
        vk.begin_scene(*frame, glm::vec4(0.0f));
        const auto& skip_boxes = actors.draw_prepared(*frame, glm::mat4(1.0f), {}, game::ViewDistance{});
        CHECK_FALSE(skip_boxes.contains(1));
        CHECK(skip_boxes.contains(2));
        CHECK(skip_boxes.contains(3));
        REQUIRE(vk.end_frame(*frame).submitted);
        vk.wait_idle();
    }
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
        // Reuse two addresses deterministically, as the allocator can when switching items. A new object
        // at an old address must submit its own indices after either replacement or closing the preview.
        auto slots = std::make_shared<std::array<std::optional<assets::CharacterMesh>, 2>>();
        constexpr std::size_t order[] = {0, 1, 0, 0, 1};
        std::array<void*, render::VkContext::kFramesInFlight> ids{};
        DescriptorProbe::writes = 0;
        for (int i = 0; i < 5; ++i) {
            REQUIRE(window.poll_events());
            if (i == 3) preview.clear_subject();
            auto& mesh = (*slots)[order[i]].emplace();
            const auto count = 3u * static_cast<std::uint32_t>(i + 1);
            mesh.vertices.resize(3);
            mesh.vertices[1].position.x = 1;
            mesh.vertices[2].position.y = 1;
            for (int j = 0; j <= i; ++j) mesh.indices.insert(mesh.indices.end(), {0, 1, 2});
            mesh.parts.push_back({0, count, 0});
            mesh.materials.emplace_back().frames.push_back("preview.bmp");
            preview.set_subject(model, std::shared_ptr<const assets::CharacterMesh>(slots, &mesh), 1.0f, 0.0f, true);
            const auto slot = vk.next_frame_slot();
            void* id = preview.image(40 + i * 4, 60);
            REQUIRE(id != nullptr);
            if (ids[slot]) CHECK(ids[slot] == id);
            ids[slot] = id;
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            DescriptorProbe::fail_view = i == 4;
            DescriptorProbe::indices = 0;
            preview.record(*frame);
            CHECK(DescriptorProbe::indices == count);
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
