#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/type_ptr.hpp>

#include "render/portable_effects.h"
#include "assets/sky.h"
#include "assets/zone.h"
#include "render/atmosphere.h"
#include "render/clouds.h"
#include "render/horizon.h"
#include "render/scene_lighting.h"
#include "render/scene_options.h"
#include "core/png_write.h"
#include "game/scene_light.h"
#include "render/camera.h"
#include "render/portable_zone.h"
#include "render/post_settings.h"
#include "render/renderer.h"
#include "render/target_ring.h"
#include "render/weather_look.h"
#include "render/device_status.h"
#include "ui/imgui_renderer.h"
#include "ui/texture_ids.h"
#include "ui/ui_textures.h"

using namespace hailstone;
using namespace hailstone::render::rhi;

namespace {
constexpr float clear[]{0.25f, 0.5f, 0, 1};
constexpr std::array<std::uint32_t, 3> triangle{0, 1, 2};
constexpr std::array<std::byte, 4> pixel{std::byte{8}, std::byte{31}, std::byte{45}, std::byte{255}};

// Each creation issues fresh native handles. The renderer must replay its own
// copies of uploads and translate the original draw list before resubmitting.
struct Recorder {
    Device device{};
    int creates = 0, destroys = 0, uploads = 0, submits = 0;
    int fail_upload = 0, lose_uploads = 0;
    bool refuse = false, incomplete = false;
    std::uint64_t next = 100;
    std::uint32_t width = 0, height = 0, vsync = 0, msaa = 0;
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> texels;
    Buffer vb{}, ib{};
    Texture image{};
    std::vector<std::uint64_t> freed_buffers, freed_textures;
    std::vector<Draw> commands;
    std::vector<Status> results;
    std::optional<Rings> rings; // the last frame's target rings, as the module was given them
    std::optional<Flora> flora; // and its flora

    bool reject_upload(Error& error) {
        ++uploads;
        if (lose_uploads == 0) return uploads == fail_upload;
        --lose_uploads;
        error.status = Status::DeviceLost;
        return true;
    }

    static Buffer buffer(void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& error) {
        auto& r = *static_cast<Recorder*>(self);
        if (r.reject_upload(error)) return {};
        const auto size = static_cast<std::size_t>(bytes);
        if (kind == BufferKind::Vertex) {
            r.vertices.resize(size / sizeof(Vertex));
            std::memcpy(r.vertices.data(), data, size);
            r.vb = {r.next++};
            return r.vb;
        }
        r.indices.resize(size / sizeof(std::uint32_t));
        std::memcpy(r.indices.data(), data, size);
        r.ib = {r.next++};
        return r.ib;
    }

    static Texture texture(void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* data, Error& error) {
        auto& r = *static_cast<Recorder*>(self);
        if (r.reject_upload(error)) return {};
        r.texels.assign(data, data + std::size_t{w} * h * 4);
        r.image = {r.next++};
        return r.image;
    }

    static Status submit(void* self, const Frame& frame, Error&) {
        auto& r = *static_cast<Recorder*>(self);
        const auto index = static_cast<std::size_t>(r.submits++);
        r.msaa = frame.msaa;
        r.commands.clear();
        if (frame.count) r.commands.assign(frame.draws, frame.draws + frame.count);
        r.rings = frame.rings ? std::optional<Rings>(*frame.rings) : std::nullopt;
        r.flora = frame.flora ? std::optional<Flora>(*frame.flora) : std::nullopt;
        const auto result = index < r.results.size() ? r.results[index] : Status::Ok;
        if (result == Status::Ok && frame.capture) frame.capture[0] = 42;
        return result;
    }

    static Device* create(const DeviceOptions& options, Error&) {
        auto& r = *static_cast<Recorder*>(options.sdl_window);
        ++r.creates;
        if (r.refuse) return nullptr;
        r.width = options.width;
        r.height = options.height;
        r.vsync = options.vsync;
        r.device = {
            &r, buffer, texture,
            [](void* p, Buffer b) { static_cast<Recorder*>(p)->freed_buffers.push_back(b.id); },
            [](void* p, Texture t) { static_cast<Recorder*>(p)->freed_textures.push_back(t.id); },
            r.incomplete ? nullptr : submit
        };
        return &r.device;
    }

    static void destroy(Device* d) { ++static_cast<Recorder*>(d->self)->destroys; }

    render::Renderer open() {
        constexpr Backend api{kVersion, "test", "record", create, destroy};
        return render::Renderer(api,
                                {.sdl_window = this});
    }
};

Draw upload(render::Renderer& renderer) {
    std::array<Vertex, 3> v{};
    v[2].x = 0.75f;
    Draw draw{};
    draw.vertices = renderer.vertices(v);
    draw.indices = renderer.indices(triangle);
    draw.texture = renderer.texture(1, 1, pixel);
    draw.index_count = 3;
    return draw;
}

assets::Mesh panel(float z, assets::BlendMode mode = assets::BlendMode::Opaque) {
    assets::Mesh mesh;
    mesh.vertices = {{{-0.25f, -0.25f, z}}, {{0.25f, -0.25f, z}}, {{0, 0.25f, z}}};
    mesh.vertices[0].uv = {0.125f, 0.75f};
    mesh.vertices[1].color = 0xff332211u;
    mesh.indices.assign(triangle.begin(), triangle.end());
    mesh.parts.push_back({0, 3, 0});
    mesh.materials.emplace_back().blend = mode;
    return mesh;
}
} // namespace

TEST_CASE("Portable renderer: failure during creation or an incomplete table cleans up exactly once") {
    Recorder r;
    r.refuse = true;
    CHECK_THROWS_AS(r.open(), std::runtime_error);
    CHECK(r.destroys == 0);
    r.refuse = false;
    r.incomplete = true;
    CHECK_THROWS_AS(r.open(), std::runtime_error);
    CHECK(r.destroys == 1);
    r.incomplete = false;
    {
        auto renderer = r.open();
        CHECK(renderer.name() == "record");
    }
    CHECK(r.creates == 3);
    CHECK(r.destroys == 2);
}

TEST_CASE("Portable renderer: malformed uploads, invalid handles and short captures never reach submit") {
    Recorder r;
    auto renderer = r.open();
    CHECK_THROWS_AS(renderer.vertices({}), std::invalid_argument);
    CHECK_THROWS_AS(renderer.indices({}), std::invalid_argument);
    CHECK_THROWS_AS(renderer.texture(1, 0, {}), std::invalid_argument);
    CHECK_THROWS_AS(renderer.texture(2, 2, pixel), std::invalid_argument);
    CHECK_THROWS_AS(renderer.texture(UINT32_MAX, UINT32_MAX, {}), std::invalid_argument);
    CHECK(r.uploads == 0);
    const Draw valid = upload(renderer);
    REQUIRE(renderer.has_texture(valid.texture));
    CHECK_FALSE(renderer.has_texture({valid.vertices.id}));
    std::array<std::uint8_t, 3> short_capture{};
    CHECK_THROWS_AS(renderer.present(1, 1, {}, clear, short_capture), std::invalid_argument);
    CHECK_FALSE(renderer.present(0, 1, {}, clear));
    Draw bad = valid;
    auto present = [&] { return renderer.present(16, 16, std::span(&bad, 1), clear); };
    bad.vertices = valid.indices;
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    bad.texture = {valid.vertices.id};
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    bad.first_index = UINT32_MAX;
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    bad.blend = static_cast<Blend>(99);
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    renderer.release(Texture{bad.vertices.id});
    renderer.release(Buffer{bad.texture.id});
    CHECK(r.freed_buffers.empty());
    CHECK(r.freed_textures.empty());
    renderer.release(valid.texture);
    renderer.release(valid.texture);
    CHECK_FALSE(renderer.has_texture(valid.texture));
    CHECK_THROWS_AS(present(), std::logic_error);
    REQUIRE(r.freed_textures.size() == 1);
    CHECK(r.freed_textures.front() == r.image.id);
    CHECK(r.submits == 0);
}

TEST_CASE("Portable renderer: signed base vertex checks only the selected indices") {
    Recorder r;
    auto renderer = r.open();
    Draw draw = upload(renderer);
    auto present = [&] { return renderer.present(8, 8, std::span(&draw, 1), clear); };
    draw.vertex_offset = -1;
    CHECK_THROWS_AS(present(), std::invalid_argument);
    draw.vertex_offset = 1;
    CHECK_THROWS_AS(present(), std::invalid_argument);
    constexpr std::array<std::uint32_t, 6> shifted{UINT32_MAX, 0, 1, 5, 7, 6};
    draw.indices = renderer.indices(shifted);
    draw.vertex_offset = 1; // UINT32_MAX must not wrap to vertex zero.
    CHECK_THROWS_AS(present(), std::invalid_argument);
    CHECK(r.submits == 0);
    draw.first_index = 3;
    draw.vertex_offset = -5;
    REQUIRE(present());
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands[0].first_index == 3);
    CHECK(r.commands[0].vertex_offset == -5);
    draw.vertex_offset = INT32_MIN;
    CHECK_THROWS_AS(present(), std::invalid_argument);
    CHECK(r.submits == 1);
}

TEST_CASE("Portable renderer: loss replays only live resources and retries once with fresh device handles") {
    Recorder r;
    auto renderer = r.open();
    r.fail_upload = 1;
    CHECK_THROWS_AS(renderer.indices(triangle), std::runtime_error);
    const auto extra = renderer.texture(1, 1, pixel);
    renderer.release(extra);
    const auto draw = upload(renderer);
    const auto original_vb = r.vb;
    const auto original_native_texture = r.image;
    r.results = {Status::DeviceLost, Status::Ok, Status::Skip, Status::Failed, Status::DeviceLost, Status::DeviceLost};
    std::array<std::uint8_t, 24> capture{};
    const auto present = [&] { return renderer.present(3, 2, std::span(&draw, 1), clear, capture); };
    REQUIRE(present());
    CHECK(capture.front() == 42);
    CHECK(r.submits == 2);
    CHECK(r.creates == 2);
    CHECK(r.destroys == 1);
    CHECK(r.uploads == 8);
    CHECK(r.width == 3);
    CHECK(r.height == 2);
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands[0].vertices.id == r.vb.id);
    CHECK(r.commands[0].vertices.id != original_vb.id);
    CHECK(r.commands[0].indices.id == r.ib.id);
    CHECK(r.commands[0].texture.id == r.image.id);
    CHECK(r.commands[0].texture.id != original_native_texture.id);
    CHECK(renderer.has_texture(draw.texture));
    REQUIRE(r.vertices.size() == 3);
    CHECK(r.vertices.back().x == 0.75f);
    CHECK((r.indices == std::vector<std::uint32_t>{0, 1, 2}));
    CHECK((r.texels == std::vector<std::uint8_t>{8, 31, 45, 255}));
    CHECK_FALSE(present());
    CHECK_THROWS_AS(present(), std::runtime_error);
    CHECK(r.creates == 2);
    CHECK_THROWS_AS(present(), std::runtime_error);
    CHECK(r.creates == 3);
    CHECK(r.submits == 6);
}

TEST_CASE("Portable renderer: failed recovery tears down the partial device and can restart later") {
    Recorder r;
    auto renderer = r.open();
    const auto draw = upload(renderer);
    r.fail_upload = r.uploads + 2;
    CHECK_THROWS_AS(renderer.restart(false), std::runtime_error);
    CHECK(r.destroys == 2);
    CHECK_THROWS_AS(renderer.present(2, 2, {}, clear), std::runtime_error);
    CHECK_THROWS_AS(renderer.texture(1, 1, pixel), std::runtime_error);
    renderer.restart(false);
    CHECK(r.vsync == 0);
    CHECK(renderer.present(2, 2, std::span(&draw, 1), clear));
    CHECK(r.creates == 3);
}

TEST_CASE("Portable renderer: loss during upload replays the new resource along with previous ones") {
    Recorder r;
    auto renderer = r.open();
    const auto original = upload(renderer);
    const auto old_vertex = r.vb.id;
    const auto old_texture = r.image.id;
    std::array<Draw, 2> draws{original, original};
    r.lose_uploads = 1;
    SUBCASE("Buffer") {
        draws[1].indices = renderer.indices(triangle);
        CHECK(draws[1].indices.id != original.indices.id);
    }
    SUBCASE("Texture") {
        draws[1].texture = renderer.texture(1, 1, pixel);
        CHECK(draws[1].texture.id != original.texture.id);
        CHECK(renderer.has_texture(draws[1].texture));
    }
    CHECK(r.creates == 2);
    CHECK(r.destroys == 1);
    CHECK(r.uploads == 8);
    REQUIRE(renderer.present(8, 8, draws, clear));
    REQUIRE(r.commands.size() == 2);
    CHECK(r.commands[0].vertices.id != old_vertex);
    CHECK(r.commands[0].texture.id != old_texture);
    CHECK(r.commands[0].vertices.id == r.commands[1].vertices.id);
    CHECK((r.commands[0].indices.id != r.commands[1].indices.id ||
           r.commands[0].texture.id != r.commands[1].texture.id));
}

TEST_CASE("Portable renderer: a second loss during upload aborts recovery and discards the failed upload") {
    Recorder r;
    auto renderer = r.open();
    const auto draw = upload(renderer);
    r.lose_uploads = 2;
    CHECK_THROWS_AS(renderer.texture(1, 1, pixel), std::runtime_error);
    CHECK(r.creates == 2);
    CHECK(r.destroys == 2);
    CHECK_THROWS_AS(renderer.present(8, 8, {}, clear), std::runtime_error);
    const auto before = r.uploads;
    renderer.restart(true);
    CHECK(r.uploads == before + 3);
    CHECK(renderer.present(8, 8, std::span(&draw, 1), clear));
}

TEST_CASE("Portable renderer UI: Lua IDs survive device resets and retire only on successful replacement") {
    Recorder r;
    auto renderer = r.open();
    const auto before = ui::texture_id_removals();
    void* replacement = nullptr;
    {
        ui::PortableUiTexture image;
        image.upload(renderer, 1, 1, pixel);
        auto* original = image.id();
        REQUIRE(ui::texture_id_live(original));
        renderer.restart(false);
        CHECK(image.id() == original);
        CHECK(ui::texture_id_live(original));
        r.fail_upload = r.uploads + 1;
        CHECK_THROWS_AS(image.upload(renderer, 1, 1, pixel), std::runtime_error);
        CHECK(ui::texture_id_live(original));
        CHECK(ui::texture_id_removals() == before);
        image.upload(renderer, 1, 1, pixel);
        replacement = image.id();
        CHECK_FALSE(ui::texture_id_live(original));
        CHECK(ui::texture_id_live(replacement));
    }
    CHECK_FALSE(ui::texture_id_live(replacement));
    CHECK(ui::texture_id_removals() == before + 2);
    CHECK(r.freed_textures.size() == 2);
}

TEST_CASE("Portable renderer UI: stale images are skipped and registered alpha pages are updated and released") {
    Recorder r;
    auto renderer = r.open();
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {320, 240};
    io.DisplayFramebufferScale = {2, 2};
    ImTextureData page;
    page.Create(ImTextureFormat_Alpha8, 1, 1);
    page.Pixels[0] = 63;
    ImGui::RegisterUserTexture(&page);
    const Texture stale = renderer.texture(1, 1, pixel);
    renderer.release(stale);
    Texture newest;
    {
        ui::ImGuiRenderer overlay(renderer);
        ImGui::NewFrame();
        auto* list = ImGui::GetForegroundDrawList();
        list->AddImage(ImTextureRef(stale.id), {0, 0}, {5, 5});
        list->PushClipRect({10, 15}, {30, 45});
        list->AddImage(page.GetTexRef(), {0, 0}, {40, 50});
        list->PopClipRect();
        ImGui::Render();
        std::vector<Draw> draws;
        overlay.append(*ImGui::GetDrawData(), draws);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].blend == Blend::Overlay);
        CHECK(draws[0].texture.id == page.GetTexID());
        CHECK(draws[0].x == 20);
        CHECK(draws[0].y == 30);
        CHECK(draws[0].width == 40);
        CHECK(draws[0].height == 60);
        CHECK((r.texels == std::vector<std::uint8_t>{255, 255, 255, 63}));
        REQUIRE(renderer.present(640, 480, draws, clear));
        const Texture previous = draws[0].texture;
        page.Pixels[0] = 92;
        page.SetStatus(ImTextureStatus_WantUpdates);
        draws.clear();
        overlay.append(*ImGui::GetDrawData(), draws);
        REQUIRE(draws.size() == 1);
        CHECK_FALSE(renderer.has_texture(previous));
        newest = draws.front().texture;
        CHECK(renderer.has_texture(newest));
        CHECK((r.texels == std::vector<std::uint8_t>{255, 255, 255, 92}));
        REQUIRE(renderer.present(640, 480, draws, clear));
    }
    CHECK_FALSE(renderer.has_texture(newest));
    CHECK(page.GetTexID() == ImTextureID_Invalid);
    CHECK(page.BackendUserData == nullptr);
    ImGui::UnregisterUserTexture(&page);
}

TEST_CASE("Portable renderer UI: a focused text field keeps its draft and input through a device restart") {
    Recorder r;
    auto renderer = r.open();
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {640, 480};
    io.ConfigInputTrickleEventQueue = false;
    ui::ImGuiRenderer overlay(renderer);
    char draft[64]{};
    const auto frame = [&](bool focus) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize({320, 120});
        ImGui::Begin("Chat");
        if (focus) ImGui::SetKeyboardFocusHere();
        ImGui::InputText("##draft", draft, sizeof(draft));
        ImGui::End();
        ImGui::Render();
        std::vector<Draw> draws;
        overlay.append(*ImGui::GetDrawData(), draws);
        REQUIRE(renderer.present(640, 480, draws, clear));
    };
    frame(true);
    frame(false);
    io.AddInputCharactersUTF8("draft");
    frame(false);
    REQUIRE(std::string_view(draft) == "draft");
    renderer.restart(false);
    io.AddInputCharactersUTF8(" kept");
    frame(false);
    CHECK(io.WantTextInput);
    CHECK(std::string_view(draft) == "draft kept");
    CHECK_FALSE(r.commands.empty());
}

TEST_CASE("Portable renderer: pass ranges, caster types and trailing overlays are validated") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer), upload(renderer)};
    Effects fx{};
    const auto submit = [&] { return renderer.present(64, 64, draws, clear, {}, &fx); };
    fx.shadow_count = 1;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.shadow_size = 8192;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.shadow_size = 128;
    fx.reflection_count = std::numeric_limits<std::uint32_t>::max();
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.reflection_count = 1;
    draws[1].blend = Blend::Overlay;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.reflection_count = 0;
    draws[0].blend = Blend::Alpha;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    draws[0].blend = Blend::Cutout;
    REQUIRE(submit());
    fx.shadow_count = 0;
    std::swap(draws[0], draws[1]);
    CHECK_THROWS_AS(submit(), std::invalid_argument);
}

TEST_CASE("Portable renderer zone: post settings, reverse depth, transient zone effects and temporal AO") {
    static_assert(offsetof(PostParams, zone_effects) == 112 && offsetof(PostParams, ao) == 128);
    static_assert(offsetof(PostParams, horizons) == 144);
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.pitch = 0.25f;
    camera.near_plane = 0.5f;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    options.upscaler = render::Upscaler::Taa;
    options.quality.horizons = options.quality.indirect = options.quality.world_light = true;
    options.exposure = 1.0f;
    options.tonemap = render::Tonemap::AgX;
    options.brightness = 0.15f;
    options.contrast = 1.1f;
    options.gamma = 1.2f;
    options.bloom = 0.75f;
    const render::ColorGrade grade{{0.95f, 1.1f, 1.0f}, 1.2f};
    render::PortableSkyFrame frame;
    frame.far_plane = 2400;
    frame.shafts = true;
    render::Daylight day;
    day.to_sun = camera.forward();
    day.light = {2, 3, 4};
    const auto projection = render::scene_projection(camera, 640, 360, frame.far_plane);
    auto build = [&] {
        std::vector<Draw> draws;
        return passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options,
                              {}, grade, day, 0.25f, frame)->post;
    };
    passes.set_zone_post_effects({1.0f, 0.0f, 0.25f, 0.5f, 1.0f, 0.75f}, 0x123456u);
    auto p = build();
    CHECK(p.flags == (render::kPostEncodeOutput | render::kPostDither | render::kPostAo | render::kPostAoHalf |
                      render::kPostLightingPlus | render::kPostBlur));
    CHECK(p.horizons == 1);
    CHECK(p.exposure == 2.0f);
    CHECK(p.tonemap == static_cast<std::uint32_t>(render::Tonemap::AgX));
    CHECK(p.depth[1] / (1.0f + p.depth[0]) == doctest::Approx(camera.near_plane));
    CHECK(p.depth[1] / p.depth[0] == doctest::Approx(frame.far_plane));
    CHECK(p.depth[2] == options.ao_strength);
    CHECK(p.depth[3] == frame.far_plane);
    const auto ao = camera.ao_view(640, 360, frame.far_plane);
    CHECK(glm::make_vec4(p.ao) == glm::vec4(ao.tan_half_x, ao.tan_half_y, ao.radius, ao.intensity));
    CHECK(glm::make_vec4(p.offset) == glm::vec4(0, 0, ao.tan_half_x, ao.tan_half_y));
    CHECK(glm::make_vec4(p.mood) == glm::vec4(grade.tint, grade.saturation));
    CHECK(glm::make_vec4(p.grade) == glm::vec4(options.brightness, options.contrast, options.gamma, 0.25f));
    CHECK(p.zone_effects[0] == 0xff804000u);
    CHECK(p.zone_effects[1] == 191);
    CHECK(p.zone_effects[2] == 0x123456u);
    CHECK(p.zone_effects[3] == 255);
    CHECK(p.sun[0] == doctest::Approx(0.5f));
    CHECK(p.sun[1] == doctest::Approx(0.5f));
    CHECK(p.sun[2] == doctest::Approx(0.75f));
    CHECK(p.sun[3] == 1.0f);
    CHECK(glm::make_vec3(p.sun_color) == day.light * 0.35f);
    options.quality = {};
    options.ao_half = options.color_grade = options.distance_blur = false;
    options.upscaler = render::Upscaler::Fsr1;
    options.ao_test.term = true;
    frame.shafts = false;
    p = build();
    CHECK(p.flags == (render::kPostEncodeOutput | render::kPostAo | render::kPostAoTerm));
    CHECK(p.horizons == 0);
    CHECK(p.grade[3] == doctest::Approx(0.06f));
    for (auto value : p.zone_effects) CHECK(value == 0);
    CHECK(glm::make_vec4(p.mood) == glm::vec4(1));
    CHECK(glm::make_vec4(p.sun) == glm::vec4(0));
    options.ambient_occlusion = options.ao_test.term = options.dither = false;
    CHECK(build().flags == render::kPostEncodeOutput);
    frame.far_plane = 0;
    CHECK(build().depth[3] == 0);
}

TEST_CASE("Portable renderer zone: atmosphere uses the native sky rays, star rotation and skyline") {
    static_assert(offsetof(CloudParams, extent) == 208 && offsetof(CloudParams, atmosphere) == 224);
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {140, -110, 23};
    camera.yaw = 0.73f;
    camera.pitch = -0.2f;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    render::SceneLighting light;
    light.haze_color = {0.27f, 0.32f, 0.45f, 0.0f};
    render::HorizonSkyline rings;
    rings.center = {40, -60, 21};
    rings.radius = 1000;
    rings.samples.front() = {0.1f, 0.15f, 0.4f, 0.3f};
    rings.samples.back() = {0.3f, 0.04f, 0.23f, 0.17f};
    render::PortableSkyFrame frame{2, false, 17.25f, 0.35f, 0.22f, 1800.0f, 1600.0f, &rings};
    constexpr float storm = 0.3f;
    auto day = render::daylight(frame.hour, true, 0.2f, 0.4f);
    render::apply_storm(day, storm);
    const auto projection = render::scene_projection(camera, 1280, 720, frame.far_plane);
    const auto compose = [&] {
        std::vector<Draw> draws(1);
        draws[0].light[15] = 7;
        return passes.compose(draws, scene, 0, camera, projection, 1280, 720, 1028.5, options, light,
                              {}, day, storm, frame);
    };
    const auto* fx = compose();
    const auto& c = fx->clouds;
    CHECK(c.extent[0] == 0);
    CHECK(c.extent[1] == 0);
    CHECK(c.atmosphere[0][3] == 2.5f);
    CHECK(glm::make_vec3(c.atmosphere[0]) == day.to_sun);
    CHECK(c.atmosphere[1][0] == 4.5f);
    const float heading = assets::sky_sweep_heading(frame.hour) + 256;
    CHECK(c.atmosphere[1][1] == doctest::Approx(-heading * 2.0f * std::numbers::pi_v<float> / 512.0f));
    CHECK(c.atmosphere[1][2] == storm);
    CHECK(c.atmosphere[1][3] == frame.flash);
    CHECK(glm::make_vec3(c.atmosphere[2]) == glm::vec3(light.haze_color));
    CHECK(c.atmosphere[2][3] == doctest::Approx(1.35f));
    CHECK(glm::make_vec3(c.atmosphere[3]) == day.to_moon);
    CHECK(c.atmosphere[3][3] == day.blood_moon);
    const auto inverse = glm::make_mat4(c.inverse_view_proj);
    auto ray = [&](float y) {
        const auto near_clip = inverse * glm::vec4(0, y, 1, 1);
        const auto far_clip = inverse * glm::vec4(0, y, 0, 1);
        return glm::normalize(glm::vec3(far_clip / far_clip.w - near_clip / near_clip.w));
    };
    CHECK(glm::distance(ray(0), camera.forward()) < 0.0001f);
    CHECK(ray(1).z > ray(0).z);
    REQUIRE(fx->skyline);
    const auto* activity = fx->skyline + 18 * 4;
    const float cycle = 4.5f * 2.0f * std::numbers::pi_v<float> / 1024.0f;
    CHECK(activity[0] == doctest::Approx(std::cos(cycle * 8)));
    CHECK(activity[2] == doctest::Approx(0.28f * std::sin(cycle * 3)));
    CHECK(activity[3] == storm * render::horizon_visibility(rings, camera.position, frame.haze_length, 0));
    const auto* eye = fx->skyline + 19 * 4;
    CHECK(glm::make_vec3(eye) == (camera.position - rings.center) / rings.radius);
    CHECK(eye[3] == render::horizon_visibility(rings, camera.position, frame.haze_length, storm));
    CHECK(glm::make_vec4(fx->skyline + 20 * 4) == rings.samples.front());
    CHECK(glm::make_vec4(fx->skyline + 787 * 4) == rings.samples.back());
    frame.skyline = nullptr;
    frame.index = 4;
    fx = compose();
    CHECK(fx->skyline == nullptr);
    CHECK(fx->clouds.atmosphere[0][3] == 1.0f);
    for (int index : {0, 3}) {
        frame.index = index;
        frame.volumetric_clouds = true;
        fx = compose();
        CHECK(fx->clouds.atmosphere[0][3] == 0);
        CHECK(fx->clouds.extent[0] == 0);
    }
}

TEST_CASE("Portable renderer zone: cloud cover, scaled targets, wind and history independent of temporal AA") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone), other(renderer, zone);
    render::FlyCamera camera;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    options.render_scale = 0.625f;
    options.upscaler = render::Upscaler::Fsr1;
    render::PortableSkyFrame frame{1, true, 15.0f, 0, 0, 2000};
    auto day = render::daylight(frame.hour, true);
    float storm = 0;
    auto compose = [&](render::PortableZone& target, double seconds) {
        const auto projection = render::scene_projection(camera, 1281, 719, frame.far_plane);
        std::vector<Draw> draws(1);
        draws[0].light[15] = 7;
        return passes.compose(draws, target, 0, camera, projection, 1281, 719, seconds, options, {},
                              {}, day, storm, frame)->clouds;
    };
    auto c = compose(scene, 4096.5);
    CHECK(c.extent[0] == 401); // 1281 * 0.625 rounds to 801, then half rounded up.
    CHECK(c.extent[1] == 225);
    CHECK(c.extent[2] == 0);
    CHECK(c.params[2] == 0.5f);
    CHECK(c.params[3] == 0);
    CHECK(c.ambient[3] == render::cloud_cover(1, storm).coverage);
    CHECK(glm::make_vec3(c.to_light) == day.to_light);
    CHECK(glm::make_vec3(c.light) == day.light);
    CHECK(glm::make_vec3(c.ambient) == day.sky);
    CHECK(glm::make_vec4(c.wind) == glm::vec4(0, 0, 0, 1));
    options.quality.atmosphere = true;
    c = compose(scene, 4096.75);
    CHECK(c.extent[2] == 128);
    const auto step = render::cloud_wind_step(0.25f, storm);
    CHECK(glm::make_vec2(c.wind) == glm::mod(step, glm::vec2(600.0f)));
    CHECK(c.wind[2] == 3);
    const auto last = camera.projection(1281, 719, frame.far_plane) * glm::mat4(glm::mat3(camera.view()));
    camera.yaw += 0.02f;
    c = compose(scene, 4097.0);
    CHECK(c.wind[2] == 1);
    CHECK(c.wind[3] == 0);
    CHECK(glm::make_mat4(c.last_view_proj) == last);
    c = compose(scene, 4097.25);
    CHECK(c.wind[2] == 2);
    CHECK(c.wind[3] == 0);
    storm = 1;
    render::apply_storm(day, storm);
    c = compose(scene, 4097.5);
    CHECK(c.wind[3] == 1);
    const auto cover = render::cloud_cover(1, storm);
    CHECK(c.light[3] == cover.darkness);
    CHECK(c.ambient[3] == cover.coverage);
    CHECK(c.params[0] == cover.density);
    CHECK(c.params[1] == cover.type);
    CHECK(c.params[3] == 4);
    CHECK(compose(scene, 4097.75).wind[3] == 0);
    camera.yaw += 2.0f;
    CHECK(compose(scene, 4098.0).wind[3] == 1);
    options.render_scale = 1.0f;
    c = compose(scene, 4098.25);
    CHECK(c.wind[3] == 1);
    CHECK(c.extent[0] == 641);
    CHECK(c.extent[1] == 360);
    CHECK(glm::make_vec4(compose(other, 4098.5).wind) == glm::vec4(0, 0, 0, 1));
    frame.volumetric_clouds = false;
    CHECK(compose(other, 4098.75).extent[0] == 0);
    frame.volumetric_clouds = true;
    CHECK(glm::make_vec4(compose(other, 4099.0).wind) == glm::vec4(0, 0, 0, 1));
}

TEST_CASE("Portable renderer zone: independent water and shadow passes reset on a settings change") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.25f));
    zone.terrain.push_back(panel(0.50f));
    zone.terrain.back().materials.front().eqg_shader = assets::EqgShader::Water;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {0.0f, 0.0f, 1.0f};
    const glm::mat4 vp(1.0f);
    REQUIRE(scene.water_height(vp, camera.position) == 0.5f);
    CHECK_FALSE(scene.water_height(vp, {0, 0, 0}));
    std::vector<Draw> draws;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 8192;
    options.quality.reflections = true;
    options.exposure = 1.0f;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    light.params.y = 40;
    const auto build = [&] {
        draws.clear();
        scene.append(draws, vp, camera.position, 0, render::ScenePass::Lit);
        const auto first = draws.size();
        auto& actor = draws.emplace_back(upload(renderer));
        actor.light[15] = 4;
        return passes.compose(draws, scene, first, camera, vp * glm::inverse(camera.view()), 640, 360, 0,
                              options, light, {}, {}, 0);
    };
    const auto* fx = build();
    REQUIRE(fx->shadow_count >= 5); // Actor in all four cascades, plus visible terrain.
    REQUIRE(draws.size() == fx->shadow_count + 5);
    std::array<unsigned, 4> actors{};
    for (std::size_t i = 0; i < fx->shadow_count; ++i) {
        const auto& d = draws[i];
        REQUIRE(d.x < 4096);
        REQUIRE(d.y < 4096);
        const auto x = d.x / 2048, y = d.y / 2048;
        CHECK(d.width > 0);
        CHECK(d.height > 0);
        CHECK(d.x + d.width <= (x + 1) * 2048);
        CHECK(d.y + d.height <= (y + 1) * 2048);
        if (d.light[15] == 4) {
            const auto c = x + 2 * y;
            ++actors[c];
            CHECK(d.transform[12] == doctest::Approx((fx->data[52 + c * 3][3] + (x ? 1 : -1)) * 0.5f));
            CHECK(d.transform[13] == doctest::Approx((fx->data[53 + c * 3][3] + (y ? -1 : 1)) * 0.5f));
        }
    }
    for (auto count : actors) CHECK(count == 1);
    for (int i = 1; i < 4; ++i) {
        CHECK(fx->data[10][i - 1] < fx->data[10][i]);
        CHECK(fx->data[11][i - 1] < fx->data[11][i]);
    }
    REQUIRE(fx->reflection_count == 2);
    CHECK(fx->shadow_size == 4096);
    CHECK(fx->data[6][1] == 1);
    CHECK(fx->data[7][2] == 2);
    CHECK(fx->data[9][0] == 13);
    const auto mirror = fx->shadow_count;
    CHECK(draws[0].light[15] == 2);
    CHECK(draws[mirror].light[15] == 18);
    CHECK(draws[mirror + 1].light[15] == 20);
    CHECK(draws[mirror + 1].transform[10] == -1);
    CHECK(draws[mirror + 1].transform[14] == 1);
    CHECK(renderer.present(640, 360, draws, clear, {}, fx));
    options.quality.reflections = false;
    options.shadow_size = 0;
    fx = build();
    CHECK(fx->shadow_count == 0);
    CHECK(fx->reflection_count == 0);
    CHECK(fx->data[6][1] == 0);
    CHECK(fx->data[1][3] == 0);
    CHECK(draws.size() == 3);
    options.msaa = 1;
    options.smaa = render::SmaaPreset::Ultra;
    CHECK(build()->smaa == 4);
    options.upscaler = render::Upscaler::Taa;
    options.render_scale = 0.67f;
    fx = build();
    CHECK(fx->temporal == 1);
    CHECK(fx->render_scale == 0.67f);
    CHECK(fx->smaa == 0);
    CHECK(fx->reset_history == 1);
    const auto jitter = fx->jitter[0];
    fx = build();
    CHECK(fx->reset_history == 0);
    CHECK(fx->jitter[0] != jitter);
    camera.position.x += 300.0f;
    CHECK(build()->reset_history == 1);
    options.upscaler = render::Upscaler::Fsr1;
    CHECK(build()->temporal == 0);
    options.upscaler = render::Upscaler::Fsr3;
    CHECK(build()->reset_history == 1);
}

TEST_CASE("Portable effects: the flora's shadow cascades land in the atlas quarters the module's lookup reads") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {3, 4, 5};
    render::SceneOptions options;
    options.shadow_size = 2048;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    light.to_light = glm::vec4(glm::normalize(glm::vec3(0.3f, 0.2f, 1.0f)), 0.0f);
    const auto projection = render::scene_projection(camera, 640, 360, 1200);
    std::vector<Draw> draws(1);
    draws[0].light[15] = 4; // an actor: a caster in every cascade
    draws[0].vertices.id = 1;
    render::PortableEffects passes;
    const auto* fx = passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0);
    REQUIRE(fx->shadow_count > 0);
    render::SceneLighting flora;
    passes.atlas_shadows(flora);
    CHECK(flora.shadow_params.x == 1.0f);
    CHECK(flora.shadow_params.y == doctest::Approx(1.0f / 4096.0f));
    CHECK(glm::vec3(flora.shadow_origin) == camera.position);
    CHECK(flora.shadow_splits == glm::make_vec4(fx->data[10]));
    for (int c = 0; c < 4; ++c) {
        // rhi_shared.glsl's shadowAt: the cascade's rows, then its quarter of the atlas.
        const glm::vec4 p(camera.position + camera.forward() * (5.0f + 40.0f * static_cast<float>(c)), 1.0f);
        const int row = 52 + c * 3;
        const glm::vec3 ndc(glm::dot(glm::make_vec4(fx->data[row]), p), glm::dot(glm::make_vec4(fx->data[row + 1]), p),
                            glm::dot(glm::make_vec4(fx->data[row + 2]), p));
        const glm::vec2 origin(static_cast<float>(c & 1) * 0.5f, static_cast<float>(c >> 1) * 0.5f);
        const glm::vec2 atlas = origin + glm::vec2(ndc) * glm::vec2(0.25f, -0.25f) + 0.25f;
        // flora.frag's and lawn.frag's blade_shadow: q.xy * 0.5 + 0.5 and q.z.
        const glm::vec4 s = flora.shadow_view_proj[static_cast<std::size_t>(c)] * p;
        const glm::vec3 q = glm::vec3(s) / s.w;
        CHECK(q.x * 0.5f + 0.5f == doctest::Approx(atlas.x).epsilon(1e-4));
        CHECK(q.y * 0.5f + 0.5f == doctest::Approx(atlas.y).epsilon(1e-4));
        CHECK(q.z == doctest::Approx(ndc.z).epsilon(1e-4));
    }
    // No shadow drawn: none for the flora either.
    options.shadow_size = 0;
    draws.assign(1, draws.back());
    passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0);
    passes.atlas_shadows(flora);
    CHECK(flora.shadow_params.x == 0.0f);
}

TEST_CASE("Portable renderer zone: empty zones and invalid parts emit no draws or empty buffers") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    SUBCASE("No terrain or placements") {}
    SUBCASE("Broken index ranges, missing materials and incomplete triangles") {
        auto mesh = panel(0.5f);
        mesh.indices[2] = 99;
        mesh.parts.push_back({UINT32_MAX, 3, 0});
        mesh.parts.push_back({0, 2, 0});
        mesh.parts.push_back({0, 3, 2});
        zone.terrain.push_back(std::move(mesh));
    }
    SUBCASE("Repeated indices and non-finite transformed positions") {
        auto mesh = panel(0.5f);
        mesh.indices = {0, 0, 1, 1, 2, 2, 2, 1, 2};
        mesh.parts.front().index_count = 9;
        zone.terrain.push_back(std::move(mesh));
        zone.terrain.push_back(panel(std::numeric_limits<float>::infinity()));
        zone.terrain.push_back(panel(0.5f));
        zone.terrain.back().vertices[2].position.x = std::numeric_limits<float>::quiet_NaN();
    }
    SUBCASE("Invisible, empty overlay, distant LOD and missing model") {
        zone.terrain.push_back(panel(0.5f, assets::BlendMode::Invisible));
        zone.terrain.push_back(panel(0.5f));
        zone.terrain.back().parts[0].lod_near = 40;
        zone.terrain.push_back(panel(0.5f));
        zone.terrain.back().materials[0].effect.empty_overlay = true;
        zone.placements.emplace_back().actor = "NOT_PRESENT";
    }
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    scene.append(draws, glm::mat4(1), glm::vec3(0), 0);
    CHECK(draws.empty());
    CHECK(r.vertices.empty());
    CHECK(r.indices.empty());
}

TEST_CASE("Portable renderer zone: adjacent triangles share vertices within one material") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    auto mesh = panel(0.5f);
    mesh.vertices.push_back({{0.5f, 0.25f, 0.5f}});
    mesh.indices = {0, 1, 2, 2, 1, 3};
    mesh.parts.front().index_count = 6;
    zone.terrain.push_back(std::move(mesh));
    render::PortableZone scene(renderer, zone);
    CHECK(r.vertices.size() == 4);
    CHECK((r.indices == std::vector<std::uint32_t>{0, 1, 2, 2, 1, 3}));
}

TEST_CASE("Portable renderer zone: an index upload failure releases earlier uploads") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.5f));
    r.fail_upload = 3;
    CHECK_THROWS_AS(render::PortableZone(renderer, zone), std::runtime_error);
    REQUIRE(r.freed_buffers.size() == 1);
    CHECK(r.freed_buffers[0] == r.vb.id);
    REQUIRE(r.freed_textures.size() == 1);
    CHECK(r.freed_textures[0] == r.image.id);
    renderer.restart(true);
    CHECK(r.uploads == 3);
}

TEST_CASE("Portable renderer zone: placements transform geometry, preserve tints and cull in world space") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.objects["ARCH"] = panel(0.125f);
    zone.draw_objects["ARCH"] = panel(0.25f);
    zone.draw_objects["ARCH"].vertices[0].normal = {0, 1, 2};
    zone.draw_objects["ARCH"].vertices[1].normal = {};
    auto& placement = zone.placements.emplace_back();
    placement.actor = "ARCH";
    placement.transform[2][2] = 2.0f;
    placement.transform[3] = {0.5f, -0.25f, 0.125f, 1};
    placement.vertex_colors = {0x80654321u};
    {
        render::PortableZone scene(renderer, zone);
        REQUIRE(r.vertices.size() == 3);
        CHECK((r.indices == std::vector<std::uint32_t>{0, 1, 2}));
        const auto& v = r.vertices[0];
        CHECK(v.x == 0.25f);
        CHECK(v.y == -0.5f);
        CHECK(v.z == 0.625f);
        CHECK(v.u == 0.125f);
        CHECK(v.v == 0.75f);
        CHECK(v.r == 0x21);
        CHECK(v.g == 0x43);
        CHECK(v.b == 0x65);
        CHECK(v.a == 255);
        CHECK(v.sky == doctest::Approx(128.0f / 255));
        CHECK(v.nx == 0);
        CHECK(v.ny == doctest::Approx(0.70710678f));
        CHECK(v.nz == doctest::Approx(0.70710678f));
        CHECK(r.vertices[1].r == 0x11);
        CHECK(r.vertices[1].nz == 1);
        game::SceneLight light;
        light.ambient.x = 0.25f;
        light.special_ambient.y = 0.5f;
        light.bounce.z = 0.625f;
        light.directional.x = 0.75f;
        light.direction = {0, 0.6f, -0.8f};
        scene.set_scene_light(light);
        std::vector<Draw> draws(1);
        glm::mat4 vp(1);
        vp[3][0] = 2.0f;
        scene.append(draws, vp, glm::vec3(0), 0);
        CHECK(draws.size() == 1);
        vp[3][0] = -0.5f;
        scene.append(draws, vp, glm::vec3(0), 0);
        REQUIRE(draws.size() == 2);
        CHECK(draws[1].transform[12] == -0.5f);
        CHECK(draws[1].index_count == 3);
        CHECK(draws[1].light[0] == 0.25f);
        CHECK(draws[1].light[3] == 0);
        CHECK(draws[1].light[5] == 0.5f);
        CHECK(draws[1].light[7] == 0.6f);
        CHECK(draws[1].light[10] == 0.625f);
        CHECK(draws[1].light[11] == -0.8f);
        CHECK(draws[1].light[12] == 0.75f);
        CHECK(renderer.present(8, 8, std::span(&draws[1], 1), clear));
    }
    CHECK(r.freed_buffers.size() == 2);
    CHECK(r.freed_textures.size() == 1);
}

TEST_CASE("Portable renderer zone: visible opaque and cutout draws precede back-to-front translucent materials") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.4f, assets::BlendMode::Invisible));
    zone.draw_terrain = {panel(0.25f, assets::BlendMode::Transparent50), panel(0.75f, assets::BlendMode::Additive),
                         panel(0.5f, assets::BlendMode::Masked), panel(0.125f), panel(-1.0f), panel(2.0f)};
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    scene.append(draws, glm::mat4(1), glm::vec3(0), 0);
    REQUIRE(draws.size() == 4);
    CHECK(draws[0].blend == Blend::Opaque);
    CHECK(draws[1].blend == Blend::Cutout);
    CHECK(draws[2].blend == Blend::Additive);
    CHECK(draws[3].blend == Blend::Alpha);
    REQUIRE(draws[3].first_index < r.indices.size());
    const auto vertex = r.indices[draws[3].first_index];
    REQUIRE(vertex < r.vertices.size());
    CHECK(r.vertices[vertex].a == 128);
    draws.clear();
    scene.append(draws, glm::mat4(1), glm::vec3(0, 0, 1), 0);
    REQUIRE(draws.size() == 4);
    CHECK(draws[2].blend == Blend::Alpha);
    CHECK(draws[3].blend == Blend::Additive);
}

TEST_CASE("Portable renderer zone: merge contiguous visible faces without drawing hidden ones") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.terrain = {panel(0.1f), panel(0.2f, assets::BlendMode::Masked), panel(0.3f),
                    panel(-2.0f), panel(0.4f)};
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    scene.append(draws, glm::mat4(1), glm::vec3(0), 0);
    REQUIRE(draws.size() == 3);
    CHECK(draws[0].index_count == 6);
    CHECK(draws[1].index_count == 3);
    CHECK(draws[1].first_index == 9);
    CHECK(draws[2].blend == Blend::Cutout);
    CHECK(r.vertices[r.indices[3]].z == 0.3f);
    CHECK(r.vertices[r.indices[9]].z == 0.4f);
    CHECK(renderer.present(8, 8, draws, clear));
}

TEST_CASE("Portable renderer zone: texture animation advances at its authored interval and loops") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    auto mesh = panel(0.5f);
    auto& material = mesh.materials[0];
    material.frame_delay_ms = 100;
    material.frames = {"rhi_first.png", "rhi_second.png"};
    for (const auto& name : material.frames) {
        auto colour = pixel;
        if (name == material.frames.back()) colour[1] = std::byte{72};
        const auto png = encode_png_rgba(colour, 1, 1);
        const auto bytes = std::as_bytes(std::span(png));
        zone.generated_files[name].assign(bytes.begin(), bytes.end());
    }
    zone.terrain.push_back(std::move(mesh));
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    for (auto t : {0u, 99u, 100u, 200u}) scene.append(draws, glm::mat4(1), glm::vec3(0), t);
    REQUIRE(draws.size() == 4);
    CHECK(draws[0].texture.id == draws[1].texture.id);
    CHECK(draws[1].texture.id != draws[2].texture.id);
    CHECK(draws[3].texture.id == draws[0].texture.id);
    CHECK(renderer.has_texture(draws[2].texture));
}

TEST_CASE("Portable renderer zone: scene projection maps near to zero and far to one") {
    render::FlyCamera camera;
    camera.near_plane = 1.0f;
    const auto vp = render::scene_projection(camera, 640, 480, 256.0f) * camera.view();
    const auto depth = [&](float distance) {
        const auto point = vp * glm::vec4(distance, 0, 0, 1);
        return point.z / point.w;
    };
    CHECK(depth(1) == doctest::Approx(0.0f).epsilon(0.00001));
    CHECK(depth(256) == doctest::Approx(1.0f));
    CHECK(depth(2) < depth(4));
}

TEST_CASE("Portable renderer: deferred upload loss keeps a whole zone across failed replay") {
    Recorder r;
    auto renderer = r.open();
    renderer.defer_recovery();
    r.lose_uploads = 2;
    const auto draw = upload(renderer);
    CHECK_FALSE(renderer.device_lost_reason().empty());
    CHECK(r.creates == 1);
    CHECK(r.uploads == 1);
    const auto temp = renderer.texture(1, 1, pixel);
    renderer.release(temp);
    CHECK(r.freed_textures.empty());
    CHECK_THROWS_AS(renderer.present(8, 8, std::span(&draw, 1), clear), render::DeviceLost);
    CHECK(r.submits == 0);
    CHECK_THROWS_AS(renderer.restart(false), render::DeviceLost);
    CHECK_FALSE(renderer.device_lost_reason().empty());
    CHECK_THROWS_AS(renderer.present(8, 8, {}, clear), render::DeviceLost);
    const auto before = r.uploads;
    renderer.restart(false);
    CHECK(renderer.device_lost_reason().empty());
    CHECK(r.uploads == before + 3);
    REQUIRE(renderer.present(8, 8, std::span(&draw, 1), clear));
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands.front().vertices.id == r.vb.id);
    CHECK(r.commands.front().texture.id == r.image.id);
}

TEST_CASE("Portable renderer: a client recovers between frames and preserves scene samples and names") {
    Recorder r;
    auto renderer = r.open();
    renderer.defer_recovery();
    const auto draw = upload(renderer);
    const auto before = r.vb;
    renderer.set_msaa(4);
    r.results = {Status::DeviceLost, Status::Ok};
    const auto draw_frame = [&] { return renderer.present(8, 8, std::span(&draw, 1), clear); };
    CHECK_THROWS_AS(draw_frame(), render::DeviceLost);
    CHECK(r.creates == 1);
    CHECK(r.submits == 1);
    renderer.restart(false);
    CHECK(draw_frame());
    CHECK(r.creates == 2);
    CHECK(r.msaa == 4);
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands.front().vertices.id != before.id);
    CHECK(r.commands.front().vertices.id == r.vb.id);
    renderer.set_msaa(1);
    CHECK(draw_frame());
    CHECK(r.msaa == 1);
}

TEST_CASE("Portable renderer: the target rings reach the module with their places in the draw list checked") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer), upload(renderer)};
    Rings rings{};
    rings.count = 1;
    rings.world_end = 1;
    rings.draw_at = 2; // after the last draw
    rings.rings[0].feet[3] = 3.0f;
    const auto submit = [&] { return renderer.present(64, 64, draws, clear, {}, nullptr, &rings); };
    REQUIRE(submit());
    REQUIRE(recorder.rings);
    CHECK(recorder.rings->count == 1);
    CHECK(recorder.rings->world_end == 1);
    CHECK(recorder.rings->draw_at == 2);
    CHECK(recorder.rings->rings[0].feet[3] == 3.0f);
    // None to draw: the module is given none.
    rings.count = 0;
    REQUIRE(submit());
    CHECK_FALSE(recorder.rings);
    REQUIRE(renderer.present(64, 64, draws, clear));
    CHECK_FALSE(recorder.rings);
    rings.count = 1;
    rings.world_end = 3; // past the list
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    rings.world_end = 2;
    rings.draw_at = 1; // drawn before the depth they lie on is copied
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    rings.draw_at = 2;
    rings.count = Rings::kMax + 1;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
}

TEST_CASE("Target rings: either renderer's instance, and the module's block with its view and places") {
    render::TargetRing ring;
    ring.feet = {1, 2, 3};
    ring.radius = 5.0f;
    ring.color = {0.25f, 0.5f, 0.75f, 0.9f};
    ring.width = 0.2f;
    ring.spin = 1.5f;
    ring.facing = -0.5f;
    ring.pulse = 0.3f;
    ring.flash = 0.4f;
    ring.xray = 0.2f;
    ring.glow = 0.6f;
    const Ring packed = render::ring_instance(ring);
    CHECK(glm::make_vec4(packed.feet) == glm::vec4(1, 2, 3, 5));
    CHECK(glm::make_vec4(packed.color) == ring.color);
    CHECK(glm::make_vec4(packed.shape) == glm::vec4(0.2f, 1.5f, -0.5f, 1.0f + 0.6f * 5.0f)); // the height range
    CHECK(glm::make_vec4(packed.cues) == glm::vec4(0.3f, 0.4f, 0.2f, 0.6f));

    render::TargetRingBatch batch;
    batch.add(ring);
    batch.add(ring);
    render::TargetRingView view;
    view.view_proj[3][0] = 7.0f;
    view.camera = {10, 20, 30};
    view.forward = {0, 1, 0};
    view.near_plane = 0.5f;
    view.far_plane = 900.0f;
    view.haze = {0.1f, 0.2f, 1.0f, 0.4f};
    Rings out{};
    out.count = 7; // replaced
    render::fill_rings(view, batch, 4, 9, out);
    CHECK(out.count == 2);
    CHECK(out.view_proj[12] == 7.0f); // column-major, as a draw's transform
    CHECK(glm::make_vec3(out.camera) == view.camera);
    CHECK(glm::make_vec3(out.forward) == view.forward);
    CHECK(glm::make_vec4(out.haze) == view.haze);
    CHECK(out.near_plane == 0.5f);
    CHECK(out.far_plane == 900.0f);
    CHECK(out.world_end == 4);
    CHECK(out.draw_at == 9);
    CHECK(std::memcmp(&out.rings[1], &packed, sizeof(Ring)) == 0);
    // The rings never go before the depth they lie on is copied.
    render::fill_rings(view, batch, 6, 2, out);
    CHECK(out.draw_at == 6);
}

TEST_CASE("Portable effects: compose's map follows each draw to its new place, the blended after every solid one") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    const auto projection = render::scene_projection(camera, 640, 360, 1000.0f);
    std::vector<Draw> draws;
    const Blend blends[]{Blend::Alpha, Blend::Opaque, Blend::Additive, Blend::Cutout, Blend::Opaque};
    for (std::uint32_t i = 0; i < std::size(blends); ++i) {
        auto& d = draws.emplace_back(upload(renderer));
        d.blend = blends[i];
        d.first_index = i; // which draw it was
    }
    const auto before = draws;
    REQUIRE(passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, {}, {}, {}, 0.0f));
    REQUIRE(draws.size() == before.size()); // no shadow or reflection passes here
    for (std::size_t i = 0; i < before.size(); ++i)
        CHECK(draws[passes.composed_index(i)].first_index == before[i].first_index);
    CHECK(passes.blended_begin() == 3);
    for (std::uint32_t i = 0; i < draws.size(); ++i)
        CHECK((draws[i].blend == Blend::Opaque || draws[i].blend == Blend::Cutout) == (i < passes.blended_begin()));
    CHECK(passes.composed_index(before.size()) == draws.size()); // past the last
}

TEST_CASE("Portable renderer: the flora reaches the module with its pictures as the device names them") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer)};
    const auto picture = renderer.texture(1, 1, pixel);
    const auto native = recorder.image.id;
    REQUIRE(native != picture.id);
    std::array<float, 8> lighting{};
    std::array<float, 40> frame{};
    std::array<std::byte, 2 * Flora::kPlantBytes> plants{};
    Flora flora{};
    flora.lighting = lighting.data();
    flora.lighting_bytes = sizeof(lighting);
    flora.frame = frame.data();
    flora.frame_bytes = sizeof(frame);
    flora.plants = plants.data();
    flora.plant_count = 2;
    flora.textures[0] = picture;
    flora.texture_count = 1;
    flora.draws[0] = {0, 12, 0, 2, {}};
    flora.draw_count = 1;
    flora.draw_at = 1; // after the last draw
    const auto submit = [&] { return renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, &flora); };
    REQUIRE(submit());
    REQUIRE(recorder.flora);
    CHECK(recorder.flora->textures[0].id == native);
    CHECK(recorder.flora->plant_count == 2);
    CHECK(recorder.flora->draws[0].count == 2);
    // None to draw: the module is given none.
    flora.draw_count = 0;
    REQUIRE(submit());
    CHECK_FALSE(recorder.flora);
    flora.draw_count = 1;
    flora.draws[0].count = 3; // past the instances
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    flora.draws[0].count = 2;
    flora.draw_at = 2; // past the list
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    flora.draw_at = 1;
    flora.textures[0].id = 999999; // not a texture the renderer holds
    CHECK_THROWS_AS(submit(), std::invalid_argument);
}
