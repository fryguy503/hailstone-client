#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <unordered_set>

#include <imgui_internal.h>

#include "app/group_indicator_options.h"
#include "app/group_indicators.h"
#include "app/lua_ui.h"
#include "fuzz_support.h"
#include "game/server_ext.h"
#include "mq/map_filter.h"
#include "mq_test_world.h"

namespace {
using namespace hailstone;
using Access = net::GameConnectionTestAccess;

struct IndicatorFilter final : game::ServerExtension {
    bool deny = false;
    mutable int calls = 0;
    std::function<void()> on_marker;
    bool map_visible(const net::GameConnection&, const game::Spawn& s, std::uint32_t purpose) const override {
        CHECK(purpose == 0);
        CHECK(s.id == 12);
        ++calls;
        if (on_marker) on_marker();
        return !deny;
    }
};

struct IndicatorScene {
    std::shared_ptr<IndicatorFilter> filter = std::make_shared<IndicatorFilter>();
    mq_test::World world;
    app::UiHost host;
    mq::MapFilters filters;
    app::GroupIndicatorOptions settings;
    game::Spawn snapshot;
    std::unordered_set<std::uint32_t> invisible;
    glm::mat4 vp{0.0f};
    IndicatorScene() : world("group_indicators", options()) {
        host.conn = world.conn.get();
        host.map_filters = &filters;
        host.in_game = true;
        host.group_indicator_pins.set("gRoUpie", true);
        // Camera looks down +X, -Y is to the right. Reverse Z, near 1.
        vp[0][3] = 1;
        vp[1][0] = -1;
        vp[2][1] = 2;
        vp[3][2] = 1;
        actor().heights.avatar_height = 4;
        actor().heights.view_height = 7;
    }
    net::ConnectionOptions options() const {
        net::ConnectionOptions opts;
        opts.plugins = filter;
        return opts;
    }
    game::Spawn& actor() { return Access::world(*world.conn).spawns.at(12); }
    app::GroupIndicators collect(std::uint32_t hidden = 0, glm::vec3 feet = {0, 0, 5}) {
        return app::group_indicators(host, vp, feet, hidden, invisible, settings, snapshot);
    }
};

TEST_CASE("Group indicators: camera bearing, member feet, frame edges and reordering") {
    IndicatorScene scene;
    auto& s = scene.actor();
    s.position = {50, -70, 27};
    auto marks = scene.collect();
    REQUIRE(marks.count == 1);
    CHECK(marks.members[0].key == 2);
    CHECK(marks.members[0].name == "Groupie");
    CHECK(marks.members[0].direction.x > 0);
    CHECK(marks.members[0].elevation == 18);
    CHECK_FALSE(marks.members[0].behind);
    s.display_valid = true;
    s.display_position = {50, 50, 0};
    CHECK(scene.collect().count == 0);
    s.display_position = {50, 0, 26}; // lower body is in view
    CHECK(scene.collect().count == 0);
    s.display_position = {50, 0, 30};
    marks = scene.collect();
    REQUIRE(marks.count == 1);
    CHECK(marks.members[0].direction.y < 0);
    s.display_position = {50, 90, -3};
    marks = scene.collect();
    REQUIRE(marks.count == 1);
    CHECK(marks.members[0].direction.x < 0);
    CHECK(marks.members[0].elevation == -12);
    s.display_position = {-50, -10, 9};
    marks = scene.collect();
    REQUIRE(marks.count == 1);
    CHECK(marks.members[0].behind);
    CHECK(marks.members[0].direction.x > 0);
    CHECK(marks.members[0].direction.y > 0);
    CHECK(marks.members[0].elevation == 0);
    auto& group = Access::group(*scene.world.conn);
    std::swap(group.slots[0], group.slots[3]);
    group.slots[0].name = "Newmember";
    s.display_position.y = 0;
    marks = scene.collect();
    REQUIRE(marks.count == 1);
    CHECK(marks.members[0].key == 3);
    CHECK(marks.members[0].direction.y == doctest::Approx(1.0));
    s.display_position.x = std::numeric_limits<float>::quiet_NaN();
    CHECK(scene.collect().count == 0);
}

TEST_CASE("Group indicators: membership, visibility, zoning and map permission gate the overlay") {
    IndicatorScene scene;
    REQUIRE(scene.collect().count == 1);
    scene.filter->deny = true;
    CHECK(scene.collect().count == 0);
    scene.filter->deny = false;
    scene.filter->calls = 0;
    scene.filters.set_vanilla_enabled(true);
    CHECK(scene.collect().count == 0);
    scene.filters.set_vanilla_enabled(false);
    CHECK(scene.collect(12).count == 0);
    scene.invisible.insert(12);
    CHECK(scene.collect().count == 0);
    scene.invisible.clear();
    auto& member = Access::group(*scene.world.conn).slots[0];
    member.offline = true;
    CHECK(scene.collect().count == 0);
    member.offline = false;
    auto& actor = scene.actor();
    actor.is_corpse = true;
    CHECK(scene.collect().count == 0);
    actor.is_corpse = false;
    actor.linkdead = true;
    CHECK(scene.collect().count == 0);
    actor.linkdead = false;
    scene.host.group_indicator_pins.set("Groupie", false);
    CHECK(scene.collect().count == 0);
    scene.host.group_indicator_pins.set("Groupie", true);
    Access::state(*scene.world.conn) = net::ConnectionState::Zoning;
    CHECK(scene.collect().count == 0);
    CHECK(scene.filter->calls == 0);
}

TEST_CASE("Group indicators: a stationary member still has a bearing until the actor leaves the zone") {
    IndicatorScene scene;
    scene.actor().stalled = true;
    CHECK(scene.collect().count == 1);
    Access::world(*scene.world.conn).spawns.erase(12);
    CHECK(scene.collect().count == 0);
}

TEST_CASE("Group indicators: all members respects permissions and uses known HP and 3D foot distance") {
    IndicatorScene scene;
    scene.host.group_indicator_pins.clear();
    scene.actor().position = {-2, 9, 22}; // 3, 4, 12 units from the player
    scene.actor().hp_percent = 83;
    scene.actor().hp_known = false;
    const auto all = [&] {
        scene.settings.all = true;
        auto result = scene.collect(0, {1, 5, 6});
        scene.settings.all = false;
        return result;
    };
    const auto marks = all();
    REQUIRE(marks.count == 1);
    CHECK(marks.members[0].range == doctest::Approx(13));
    CHECK(marks.members[0].hp == -1);
    scene.actor().hp_known = true;
    CHECK(all().members[0].hp == 83);
    scene.actor().hp_percent = 255;
    CHECK(all().members[0].hp == -1);
    CHECK(scene.collect().count == 0); // changing mode left the pins alone
    scene.filter->deny = true;
    CHECK(all().count == 0);
    scene.filter->deny = false;
    scene.filters.set_vanilla_enabled(true);
    CHECK(all().count == 0);
}

TEST_CASE("Group indicators: fade is optional and relative to the selected opacity") {
    app::GroupIndicatorOptions o;
    o.opacity = 80;
    CHECK(o.alpha(10000) == doctest::Approx(0.8));
    o.fade = 50;
    o.fade_span = 200;
    o.fade_min = 25;
    CHECK(o.alpha(10) == doctest::Approx(0.8));
    CHECK(o.alpha(50) == doctest::Approx(0.8));
    CHECK(o.alpha(150) == doctest::Approx(0.5));
    CHECK(o.alpha(250) == doctest::Approx(0.2));
    CHECK(o.alpha(300) == doctest::Approx(0.2));
    o.fade_min = 0;
    CHECK(o.alpha(250) == 0);
}

TEST_CASE("Group indicators: only offscreen candidates need a fresh visibility check") {
    IndicatorScene scene;
    auto& s = scene.actor();
    s.title.assign(50, 'T');
    s.properties.assign(16, 1);
    constexpr int frames = 120;
    for (const bool offscreen : {false, true}) {
        s.position = {50, offscreen ? 90 : 0, 5};
        for (int i = 0; i < 30; ++i) scene.collect();
        scene.filter->calls = 0;
        std::size_t shown = 0;
        fuzz::start_allocation_count();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < frames; ++i) shown += scene.collect().count;
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto allocations = fuzz::stop_allocation_count();
        MESSAGE(std::format("Collect {}: {} queries, {} new calls, {} bytes over {} frames, {:.3f} us/frame",
                            offscreen ? "offscreen" : "in view", scene.filter->calls, allocations.calls,
                            allocations.bytes, frames, std::chrono::duration<double, std::micro>(elapsed).count() / frames));
        CHECK(shown == (offscreen ? frames : 0));
        CHECK(scene.filter->calls == (offscreen ? frames : 0));
    }
    scene.settings.fade = 10;
    scene.settings.fade_span = 20;
    scene.settings.fade_min = 0;
    CHECK(scene.collect().count == 0);
    CHECK(scene.filter->calls == frames);
    scene.settings.fade = 0;
    scene.filter->deny = true;
    CHECK(scene.collect().count == 0);
    scene.filter->deny = false;
    scene.filter->on_marker = [&] { s.position = {50, 0, 5}; };
    CHECK(scene.collect().count == 0);
    CHECK(scene.filter->calls == frames + 2);
}

TEST_CASE("Group indicators: a visibility callback cannot authorize a replacement actor or roster") {
    IndicatorScene scene;
    scene.filter->on_marker = [&] { ++scene.actor().incarnation; };
    CHECK(scene.collect().count == 0);
    scene.filter->on_marker = [&] { scene.host.in_game = false; };
    CHECK(scene.collect().count == 0);
    scene.host.in_game = true;
    scene.filter->on_marker = [&] { Access::group(*scene.world.conn).slots[0].name = "Other"; };
    CHECK(scene.collect().count == 0);
    CHECK(scene.filter->calls == 3);
}

TEST_CASE("Group indicators: the live draw respects viewport, HUD space, stacked members and height band") {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1100, 720};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({80, 220});
    ImGui::SetNextWindowSize({180, 180});
    ImGui::Begin("Group");
    ImGui::End();
    auto& list = *ImGui::GetBackgroundDrawList();
    app::GroupIndicators sample;
    sample.members[0] = {"Torren", 2, {-1, 0}, 18, false};
    sample.members[1] = {"Liora", 3, {-1, 0}, -12, false};
    sample.members[2] = {"Kest", 4, {0, 1}, 4, true};
    sample.count = 3;
    app::GroupIndicatorOptions options;
    const auto paint = [&] { app::paint_group_indicators(list, sample, options, {80, 30, 900, 560}, 1); };
    paint();
    CHECK(list.VtxBuffer.empty());
    options.enabled = true;
    paint();
    REQUIRE_FALSE(list.VtxBuffer.empty());
    const std::array<ImU32, 3> colors = {IM_COL32(130, 210, 255, 255), IM_COL32(255, 189, 133, 255),
                                         IM_COL32(177, 239, 216, 255)};
    std::array<float, 3> top{720, 720, 720};
    bool contained = true, clear = true;
    for (const auto& v : list.VtxBuffer) {
        if (v.pos.x < 80 || v.pos.x > 980 || v.pos.y < 30 || v.pos.y > 590) contained = false;
        if (v.pos.x < 260 && v.pos.y > 220 && v.pos.y < 400) clear = false;
        for (std::size_t i = 0; i < colors.size(); ++i)
            if (v.col == colors[i]) top[i] = std::min(top[i], v.pos.y);
    }
    CHECK(contained);
    CHECK(clear);
    CHECK(top[0] < 720);
    CHECK(top[1] < 720);
    CHECK(std::abs(top[1] - top[0]) > 35);
    CHECK(top[2] > 490);
    CHECK(top[2] < 590);
    ImGui::EndFrame();
}

TEST_CASE("Group indicators: fixed edges, pointer-only mode, custom colour, opacity and label data") {
    using O = app::GroupIndicatorOptions;
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1000, 600};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
    auto& list = *ImGui::GetBackgroundDrawList();
    app::GroupIndicators sample;
    sample.members[0] = {"Liora", 3, {0, 1}, -12, true, 150, 84};
    sample.count = 1;
    O options;
    options.enabled = true;
    options.name = options.rear = options.elevation = false;
    options.color_below = 0x345678;
    options.opacity = 80;
    options.fade = 100;
    options.fade_min = 0;
    // A directly rearward bearing is parallel to either side. Its position must remain finite.
    const auto draw = [&] {
        const int first = list.VtxBuffer.Size;
        app::paint_group_indicators(list, sample, options, {0, 0, 1000, 600}, 1);
        REQUIRE(list.VtxBuffer.Size > first);
        ImRect bounds(list.VtxBuffer[first].pos, list.VtxBuffer[first].pos);
        bool tinted = false;
        for (int i = first; i < list.VtxBuffer.Size; ++i) {
            const auto& v = list.VtxBuffer[i];
            bounds.Add(v.pos);
            if (v.col == IM_COL32(0x34, 0x56, 0x78, 102)) tinted = true;
        }
        CHECK(tinted);
        return bounds;
    };
    for (const int shape : {O::Arrow, O::Triangle, O::Chevron}) {
        options.shape = shape;
        options.placement = O::Left;
        const auto left = draw();
        CHECK(left.Min.x >= 0);
        CHECK(left.Max.x < 50);
        CHECK(left.Min.y > 540);
        CHECK(left.Max.y <= 600);
        options.placement = O::Right;
        CHECK(draw().Min.x > 950);
        options.placement = O::Top;
        CHECK(draw().Max.y < 50);
        options.placement = O::TopBottom;
        CHECK(draw().Min.y > 550);
    }
    options.placement = O::Sides;
    sample.members[0].direction = {-1, 0};
    const auto plain = draw();
    CHECK(plain.Max.x < 50);
    options.size = 160;
    CHECK(draw().GetWidth() > plain.GetWidth() * 1.4f);
    options.health = true;
    const auto hp = draw();
    CHECK(hp.GetWidth() > 90);
    options.distance = true;
    CHECK(draw().GetWidth() > hp.GetWidth());
    options.background = false;
    options.name = options.elevation = options.rear = true;
    CHECK(draw().GetHeight() > hp.GetHeight());
    sample.members[0].range = 200;
    const int before = list.VtxBuffer.Size;
    app::paint_group_indicators(list, sample, options, {0, 0, 1000, 600}, 1);
    CHECK(list.VtxBuffer.Size == before);
    // A wide compass blocks the nearest point. Top only should use the space beside it first.
    ImGui::SetNextWindowPos({240, 0});
    ImGui::SetNextWindowSize({520, 50});
    ImGui::Begin("Compass");
    ImGui::End();
    options.placement = O::Top;
    sample.members[0].direction = {0, -1};
    sample.members[0].range = 150;
    options.size = 100;
    const auto beside = draw();
    CHECK(beside.Min.y < 35);
    CHECK((beside.Max.x < 240 || beside.Min.x > 760));
    ImGui::EndFrame();
}

TEST_CASE("Group indicators: warmed five-member overlay reuses ImGui buffers as bearings and data change") {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1600, 900};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    app::GroupIndicators sample;
    sample.count = sample.members.size();
    app::GroupIndicatorOptions options;
    options.enabled = options.health = options.distance = true;
    options.fade = 80;
    const auto frame = [&](int step) {
        for (std::size_t i = 0; i < sample.count; ++i) {
            const float angle = static_cast<float>(i) * 1.2f + static_cast<float>(step) * 0.025f;
            sample.members[i] = {"Member", static_cast<int>(i) + 2, {std::cos(angle), std::sin(angle)},
                                 7.0f * static_cast<float>(i) - 14.0f, i == 2, 40.0f + static_cast<float>(step),
                                 100 - step % 60};
        }
        ImGui::NewFrame();
        auto& list = *ImGui::GetBackgroundDrawList();
        const int allocs = ctx->DebugAllocInfo.TotalAllocCount;
        const auto start = std::chrono::steady_clock::now();
        app::paint_group_indicators(list, sample, options, {0, 0, 1600, 900}, 1);
        const auto draw = std::chrono::steady_clock::now() - start;
        const int added = ctx->DebugAllocInfo.TotalAllocCount - allocs;
        REQUIRE_FALSE(list.VtxBuffer.empty());
        ImGui::EndFrame();
        return std::pair{added, std::chrono::duration<double, std::micro>(draw).count()};
    };
    constexpr int frames = 120;
    for (int i = 0; i < frames; ++i) frame(i);
    for (const bool moving : {false, true}) {
        int allocations = 0;
        double us = 0;
        for (int i = 0; i < frames; ++i) {
            const auto [count, elapsed] = frame(moving ? i : 0);
            allocations += count;
            us += elapsed;
        }
        MESSAGE(std::format("Five indicators {}: {} ImGui allocations over {} frames, {:.3f} us/frame",
                            moving ? "changing" : "steady", allocations, frames, us / frames));
        CHECK(allocations == 0);
    }
}
} // namespace
