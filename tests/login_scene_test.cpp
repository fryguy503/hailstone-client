// The login screen's scene preparation, gate and camera (app/login_scene.h, game/login_scene_camera.h): every gate
// transition, the camera fitting boxes from gnome to ogre in the script's free areas, and preparing the real
// character archives on its thread.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <thread>

#include <glm/glm.hpp>

#include "app/login_scene.h"
#include "app/login_scene_reach.h"
#include "assets/character.h"
#include "game/appearance.h"
#include "core/game_dir.h"
#include "game/login_scene_camera.h"
#include "game/spawn_heights.h"
#include "game/view_distance.h"
#include "render/actor_draw.h"
#include "render/camera.h"
#include "game_files.h"
#include "portable_actor_fixtures.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

constexpr auto kPatience = std::chrono::seconds(30);
constexpr double kPrepareDelay = 0.25;

bool wait_prep_ready(const app::LoginScenePrep& prep) {
    const auto until = std::chrono::steady_clock::now() + kPatience;
    while (!prep.ready()) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

app::LoginSceneRequest prep_request(const GameDir& game, bool luclin = false) {
    app::LoginSceneRequest in;
    in.game = game;
    in.zone = "clz";
    in.luclin = luclin;
    in.model.race = 1;
    in.model.gender = 0;
    return in;
}

bool start_prep_soon(app::LoginScenePrep& prep, const app::LoginSceneRequest& request) {
    const auto until = std::chrono::steady_clock::now() + kPatience;
    while (!prep.start(request)) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

app::LoginSceneWish full_wish() {
    app::LoginSceneWish w;
    w.on = true;
    w.idle = true;
    w.base_files = true;
    w.has_look = true;
    w.area = true;
    w.picked = true;
    w.server = "server";
    w.scene = "scene";
    return w;
}

void prepare_gate(app::LoginSceneGate& gate, const app::LoginSceneWish& wish, double start) {
    REQUIRE(gate.step(wish, false, start) == app::LoginSceneStep::None);
    REQUIRE(gate.step(wish, false, start + 0.24) == app::LoginSceneStep::None);
    REQUIRE(gate.step(wish, false, start + kPrepareDelay) == app::LoginSceneStep::Prepare);
}

void load_gate(app::LoginSceneGate& gate, const app::LoginSceneWish& wish, double start) {
    prepare_gate(gate, wish, start);
    REQUIRE(gate.step(wish, true, start + kPrepareDelay) == app::LoginSceneStep::Load);
    gate.loaded(true);
    REQUIRE(gate.shown(wish));
}

struct View {
    int width, height;
    game::SceneArea area;
};

constexpr std::array<View, 4> kViews{{
    {1600, 900, {0.29625f, 0.09111f, 0.99f, 0.98222f}},
    {1024, 768, {0.462f, 0.107f, 0.984f, 0.979f}},
    {3440, 1440, {0.1378f, 0.0569f, 0.9954f, 0.9889f}},
    {700, 900, {0.30f, 0.107f, 0.98f, 0.979f}},
}};

game::LoginCameraInput camera_input(float width, float height, const View& view) {
    const float depth = width * 0.6f;
    const glm::vec3 center{3.0f, -2.0f, 1.0f};
    game::LoginCameraInput in;
    in.lo = {center.x - depth * 0.5f, center.y - width * 0.5f, center.z};
    in.hi = {center.x + depth * 0.5f, center.y + width * 0.5f, center.z + height};
    in.middle = center;
    in.area = view.area;
    in.width = view.width;
    in.height = view.height;
    in.min_distance = 1.0f;
    in.max_distance = 200.0f;
    return in;
}

void check_camera_fits(const game::LoginCameraInput& in, const game::LoginCamera& cam) {
    render::FlyCamera camera;
    camera.position = cam.position;
    camera.yaw = cam.yaw;
    camera.pitch = cam.pitch;
    camera.fov_units = cam.fov_units;
    const glm::mat4 vp = camera.projection(in.width, in.height, 100000.0f) * camera.view();
    const float eps = 2e-3f;
    for (int i = 0; i < 8; ++i) {
        const glm::vec3 p{(i & 1) ? in.hi.x : in.lo.x, (i & 2) ? in.hi.y : in.lo.y, (i & 4) ? in.hi.z : in.lo.z};
        const glm::vec4 clip = vp * glm::vec4(p, 1.0f);
        REQUIRE(clip.w > 0.0f);
        const float sx = clip.x / clip.w * 0.5f + 0.5f;
        const float sy = 0.5f - clip.y / clip.w * 0.5f;
        CAPTURE(i);
        CAPTURE(sx);
        CAPTURE(sy);
        CAPTURE(cam.distance);
        CAPTURE(cam.fov_units);
        CHECK(sx >= in.area.x0 - eps);
        CHECK(sx <= in.area.x1 + eps);
        CHECK(sy >= in.area.y0 - eps);
        CHECK(sy <= in.area.y1 + eps);
    }
}

glm::vec2 screen_position(const game::LoginCameraInput& in, const game::LoginCamera& cam, const glm::vec3& p) {
    render::FlyCamera camera;
    camera.position = cam.position;
    camera.yaw = cam.yaw;
    camera.pitch = cam.pitch;
    camera.fov_units = cam.fov_units;
    const glm::mat4 vp = camera.projection(in.width, in.height, 100000.0f) * camera.view();
    const glm::vec4 clip = vp * glm::vec4(p, 1.0f);
    REQUIRE(clip.w > 0.0f);
    return {clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f};
}

std::string height_line(std::uint32_t race, float male, float female) {
    std::string line = std::to_string(race) + "^0";
    for (int i = 2; i <= 88; ++i) line += "^0";
    line += "^" + std::to_string(male) + "^" + std::to_string(female) + "\n";
    return line;
}

} // namespace

TEST_CASE("login scene camera: every box fits the free area in every window") {
    const std::array<float, 3> widths{2.0f, 4.0f, 7.0f}; // gnome to ogre
    const std::array<float, 3> heights{3.0f, 6.0f, 10.0f};
    for (const View& view : kViews) {
        for (float width : widths) {
            for (float height : heights) {
                CAPTURE(view.width);
                CAPTURE(view.height);
                CAPTURE(width);
                CAPTURE(height);
                const game::LoginCameraInput in = camera_input(width, height, view);
                const game::LoginCamera cam = game::login_scene_camera(in);
                CHECK(cam.yaw == doctest::Approx(std::numbers::pi_v<float>));
                CHECK(cam.pitch == doctest::Approx(-4.0f * std::numbers::pi_v<float> / 180.0f));
                CHECK(cam.fov_units == doctest::Approx(game::kStockFovUnits));
                CHECK(cam.distance >= in.min_distance - 1e-3f);
                CHECK(cam.distance <= in.max_distance + 1e-3f);
                check_camera_fits(in, cam);
            }
        }
    }
}

TEST_CASE("login scene camera: min_distance is respected when max_distance allows it") {
    const View& view = kViews[0];
    game::LoginCameraInput in = camera_input(2.0f, 3.0f, view);
    in.min_distance = 50.0f;
    in.max_distance = 100.0f;
    const game::LoginCamera cam = game::login_scene_camera(in);
    CHECK(cam.distance >= in.min_distance - 1e-3f);
    CHECK(cam.distance <= in.max_distance + 1e-3f);
    CHECK(cam.distance == doctest::Approx(in.min_distance));
    CHECK(cam.fov_units == doctest::Approx(game::kStockFovUnits));
    check_camera_fits(in, cam);
}

TEST_CASE("login scene camera: a tight max_distance grows the field of view, up to 160") {
    const View& view = kViews[0];
    game::LoginCameraInput in = camera_input(7.0f, 10.0f, view);
    in.min_distance = 1.0f;
    in.max_distance = 12.0f;
    const game::LoginCamera grown = game::login_scene_camera(in);
    CHECK(grown.distance == doctest::Approx(in.max_distance));
    CHECK(grown.fov_units > game::kStockFovUnits);
    CHECK(grown.fov_units < 160.0f);
    check_camera_fits(in, grown);

    in.max_distance = 2.0f; // too tight even for 160
    const game::LoginCamera capped = game::login_scene_camera(in);
    CHECK(capped.distance == doctest::Approx(in.max_distance));
    CHECK(capped.fov_units == doctest::Approx(160.0f));
}

// The camera input from the script's look: the free place between the card's right edge and the window's right edge
// (18 px gaps, top 82, bottom 16 at scale s), shrunk by air (5% each side), and the character's place at `place`
// between the card's right edge and the window's right edge.
game::LoginCameraInput look_input(int width, int height, float card_right, float place, float s = 1.0f) {
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const float gap = 18.0f * s, top = 82.0f * s, bottom = 16.0f * s, air = 0.05f;
    const float x0 = card_right + gap, x1 = w - gap, y0 = top, y1 = h - bottom;
    const float dx = air * (x1 - x0), dy = air * (y1 - y0);
    game::LoginCameraInput in;
    in.lo = {-0.3f, -1.2f, 0.0f};
    in.hi = {0.3f, 1.2f, 6.0f};
    in.middle = {0.0f, 0.0f, 3.0f};
    in.area = {(x0 + dx) / w, (y0 + dy) / h, (x1 - dx) / w, (y1 - dy) / h};
    in.middle_x = (card_right + place * (w - card_right)) / w;
    in.width = width;
    in.height = height;
    in.min_distance = 1.0f;
    in.max_distance = 200.0f;
    return in;
}

// A box with a weapon on one side (`variant` 0: symmetric, 1: weapon left, 2: weapon right).
void add_weapon(game::LoginCameraInput& in, int variant) {
    if (variant == 1) {
        in.lo.y = -4.0f;
        in.hi.y = 1.0f;
    } else if (variant == 2) {
        in.lo.y = -1.0f;
        in.hi.y = 4.0f;
    }
}

TEST_CASE("login scene camera: the body middle stands in the middle of the free place") {
    struct Case {
        int width, height;
        float card_right, scale, expected;
    };
    const std::array<Case, 5> cases{{
        {2000, 900, 412.0f, 1.0f, 1206.0f},
        {1600, 900, 500.0f, 1.0f, 1050.0f},
        {1600, 900, 566.0f, 1.0f, 1083.0f},
        {1024, 768, 456.0f, 1.0f, 740.0f},
        {3840, 2053, 996.16f, 1.76f, 2418.0f},
    }};
    for (const Case& c : cases) {
        for (int variant = 0; variant < 3; ++variant) {
            CAPTURE(c.width);
            CAPTURE(c.height);
            CAPTURE(c.card_right);
            CAPTURE(variant);
            game::LoginCameraInput in = look_input(c.width, c.height, c.card_right, 0.5f, c.scale);
            add_weapon(in, variant);
            const game::LoginCamera cam = game::login_scene_camera(in);
            const float x = screen_position(in, cam, in.middle).x * static_cast<float>(c.width);
            CHECK(std::abs(x - c.expected) <= 1.0f);
            check_camera_fits(in, cam);
        }
    }
}

TEST_CASE("login scene camera: the place moves the middle between card and window edge") {
    const std::array<std::pair<float, float>, 3> places{{{0.4f, 979.6f}, {0.5f, 1083.0f}, {0.6f, 1186.4f}}};
    for (const auto& [place, expected] : places) {
        for (int variant = 0; variant < 3; ++variant) {
            CAPTURE(place);
            CAPTURE(variant);
            game::LoginCameraInput in = look_input(1600, 900, 566.0f, place);
            add_weapon(in, variant);
            const game::LoginCamera cam = game::login_scene_camera(in);
            const float x = screen_position(in, cam, in.middle).x * 1600.0f;
            CHECK(std::abs(x - expected) <= 1.0f);
            check_camera_fits(in, cam);
        }
    }
}

TEST_CASE("login scene camera: place 0 and 1 stay at the left and right with room") {
    for (float place : {0.0f, 1.0f}) {
        for (int variant = 0; variant < 3; ++variant) {
            CAPTURE(place);
            CAPTURE(variant);
            game::LoginCameraInput in = look_input(1600, 900, 566.0f, place);
            add_weapon(in, variant);
            const float width = in.area.x1 - in.area.x0;
            const float expected = place < 0.5f ? (in.area.x0 + game::kSceneMiddleEdgeRoom * width) * 1600.0f
                                                : (in.area.x1 - game::kSceneMiddleEdgeRoom * width) * 1600.0f;
            const game::LoginCamera cam = game::login_scene_camera(in);
            CHECK(std::abs(screen_position(in, cam, in.middle).x * 1600.0f - expected) <= 1.0f);
            check_camera_fits(in, cam);
        }
    }
}

TEST_CASE("login scene camera: a deep wide box with a weapon fits at a place off the middle") {
    for (float place : {0.4f, 0.6f}) {
        for (int variant = 1; variant <= 2; ++variant) {
            CAPTURE(place);
            CAPTURE(variant);
            game::LoginCameraInput in = look_input(1600, 900, 566.0f, place);
            in.lo.x = -3.0f;
            in.hi.x = 3.0f;
            add_weapon(in, variant);
            const game::LoginCamera cam = game::login_scene_camera(in);
            CHECK(cam.fov_units == doctest::Approx(game::kStockFovUnits));
            check_camera_fits(in, cam);
        }
    }
}

TEST_CASE("login scene camera: the middle stays in the area and the pitch is clamped") {
    game::LoginCameraInput in = look_input(1600, 900, 566.0f, 0.5f);
    const game::LoginCamera plain = game::login_scene_camera(in);
    // The default middle_x (-1) is the middle of the area.
    game::LoginCameraInput centered = in;
    centered.middle_x = -1.0f;
    const game::LoginCamera centered_cam = game::login_scene_camera(centered);
    const float centered_x = screen_position(centered, centered_cam, centered.middle).x * 1600.0f;
    CHECK(std::abs(centered_x - (centered.area.x0 + centered.area.x1) * 0.5f * 1600.0f) <= 1.0f);
    // Pitch is clamped to -30..10 degrees.
    game::LoginCameraInput low_in = in;
    low_in.pitch = -30.0f;
    in.pitch = -100.0f;
    const game::LoginCamera low = game::login_scene_camera(in);
    const game::LoginCamera low_clamped = game::login_scene_camera(low_in);
    CHECK(low.position.z == doctest::Approx(low_clamped.position.z));
    CHECK(low.pitch == doctest::Approx(low_clamped.pitch));
    CHECK(low.position.z > plain.position.z);
    game::LoginCameraInput high_in = in;
    high_in.pitch = 10.0f;
    in.pitch = 100.0f;
    const game::LoginCamera high = game::login_scene_camera(in);
    const game::LoginCamera high_clamped = game::login_scene_camera(high_in);
    CHECK(high.position.z == doctest::Approx(high_clamped.position.z));
    CHECK(high.pitch == doctest::Approx(high_clamped.pitch));
    CHECK(high.position.z < plain.position.z);
    // A middle outside the area is kept within it.
    for (float middle_x : {-1.0f, 0.0f, 2.0f}) {
        game::LoginCameraInput out = look_input(1600, 900, 566.0f, 0.5f);
        out.middle_x = middle_x;
        const game::LoginCamera cam = game::login_scene_camera(out);
        const float x = screen_position(out, cam, out.middle).x;
        CHECK(x >= out.area.x0 - 2e-3f);
        CHECK(x <= out.area.x1 + 2e-3f);
    }
}

TEST_CASE("login scene camera: an obstacle in the way moves the camera before it") {
    game::LoginCameraInput in = look_input(1600, 900, 566.0f, 0.5f);
    in.emitter_gap = 2.0f;
    const game::LoginCamera plain = game::login_scene_camera(in);
    const std::span<const game::SceneObstacle> none;
    const game::LoginCamera empty = game::login_scene_camera(in, none);
    CHECK(empty.distance == doctest::Approx(plain.distance));
    CHECK(empty.position.x == doctest::Approx(plain.position.x));
    CHECK(empty.fov_units == doctest::Approx(plain.fov_units));

    // Beside the sight line, outside the radius plus free space: the same camera.
    const glm::vec3 mid = (plain.position + in.middle) * 0.5f;
    const game::SceneObstacle beside{mid + glm::vec3(0.0f, 10.0f, 0.0f), 0.5f};
    const std::span<const game::SceneObstacle> side_span(&beside, 1);
    const game::LoginCamera side = game::login_scene_camera(in, side_span);
    CHECK(side.distance == doctest::Approx(plain.distance));
    CHECK(side.fov_units == doctest::Approx(plain.fov_units));

    // Behind the character: the same camera.
    const game::SceneObstacle behind{in.middle - glm::vec3(3.0f, 0.0f, 0.0f), 0.5f};
    const std::span<const game::SceneObstacle> behind_span(&behind, 1);
    const game::LoginCamera back = game::login_scene_camera(in, behind_span);
    CHECK(back.distance == doctest::Approx(plain.distance));
    CHECK(back.fov_units == doctest::Approx(plain.fov_units));

    // At the camera's place: the camera goes before it, the field of view grows, and the middle stays at 1083.
    const game::SceneObstacle at_camera{plain.position, 0.5f};
    const std::span<const game::SceneObstacle> camera_span(&at_camera, 1);
    const game::LoginCamera moved = game::login_scene_camera(in, camera_span);
    CHECK(moved.distance < plain.distance);
    CHECK(moved.fov_units > plain.fov_units);
    CHECK(std::abs(screen_position(in, moved, in.middle).x * 1600.0f - 1083.0f) <= 1.0f);
    check_camera_fits(in, moved);
}

TEST_CASE("login scene camera: an obstacle near the lens within the image moves it, fitting wins near the body") {
    game::LoginCameraInput in = look_input(1600, 900, 566.0f, 0.5f);
    in.emitter_gap = 2.0f;
    const game::LoginCamera plain = game::login_scene_camera(in);

    // A point beside the sight line to the body (outside its free space), but right in front of the lens in the image.
    const float pitch = plain.pitch;
    const glm::vec3 forward{std::cos(pitch) * std::cos(plain.yaw), std::cos(pitch) * std::sin(plain.yaw),
                            std::sin(pitch)};
    const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 0.0f, 1.0f)));
    const game::SceneObstacle near_lens{plain.position + forward * 3.0f + right * 4.0f, 0.5f};
    const std::span<const game::SceneObstacle> lens_span(&near_lens, 1);
    const game::LoginCamera moved = game::login_scene_camera(in, lens_span);
    CHECK(moved.distance < plain.distance);
    CHECK(moved.fov_units > plain.fov_units);
    CHECK(std::abs(screen_position(in, moved, in.middle).x * 1600.0f - 1083.0f) <= 1.0f);
    check_camera_fits(in, moved);

    // A flame right before the body: going before it would need a distance at which even the widest field of view
    // cannot fit the box, so fitting the model wins and the camera stays.
    const glm::vec3 toward = glm::normalize(plain.position - in.middle);
    const game::SceneObstacle close{in.middle + toward * 3.0f, 0.5f};
    const std::span<const game::SceneObstacle> close_span(&close, 1);
    const game::LoginCamera kept = game::login_scene_camera(in, close_span);
    CHECK(kept.distance == doctest::Approx(plain.distance));
    CHECK(kept.fov_units == doctest::Approx(plain.fov_units));
    check_camera_fits(in, kept);
}

TEST_CASE("login scene gate: the option must stay wanted for 0.25 s on one server") {
    const auto wish = full_wish();
    app::LoginSceneGate gate;
    CHECK(gate.step(wish, true, 10.0) == app::LoginSceneStep::None);
    CHECK(gate.step(wish, true, 10.24) == app::LoginSceneStep::None);
    CHECK(gate.step(wish, true, 10.25) == app::LoginSceneStep::Prepare);

    // An interruption resets the wait.
    app::LoginSceneGate interrupted;
    auto lacking = wish;
    lacking.has_look = false;
    CHECK(interrupted.step(wish, true, 10.0) == app::LoginSceneStep::None);
    CHECK(interrupted.step(lacking, true, 10.24) == app::LoginSceneStep::None);
    CHECK(interrupted.step(wish, true, 10.25) == app::LoginSceneStep::None);
    CHECK(interrupted.step(wish, true, 10.49) == app::LoginSceneStep::None);
    CHECK(interrupted.step(wish, true, 10.50) == app::LoginSceneStep::Prepare);

    // Another server starts the wait again.
    app::LoginSceneGate other_server;
    auto other = wish;
    other.server = "other";
    CHECK(other_server.step(wish, true, 10.0) == app::LoginSceneStep::None);
    CHECK(other_server.step(other, true, 10.24) == app::LoginSceneStep::None);
    CHECK(other_server.step(other, true, 10.25) == app::LoginSceneStep::None);
    CHECK(other_server.step(other, true, 10.49) == app::LoginSceneStep::Prepare);

    // Each condition of want is required; picked is only for the note.
    const auto blocked = [&](auto change) {
        app::LoginSceneGate g;
        auto w = wish;
        change(w);
        CHECK(g.step(w, true, 10.0) == app::LoginSceneStep::None);
        CHECK(g.step(w, true, 11.0) == app::LoginSceneStep::None);
    };
    blocked([](auto& w) { w.on = false; });
    blocked([](auto& w) { w.idle = false; });
    blocked([](auto& w) { w.base_files = false; });
    blocked([](auto& w) { w.has_look = false; });
    app::LoginSceneGate unpicked;
    auto no_pick = wish;
    no_pick.picked = false;
    CHECK(unpicked.step(no_pick, true, 10.0) == app::LoginSceneStep::None);
    CHECK(unpicked.step(no_pick, true, 10.25) == app::LoginSceneStep::Prepare);
}

TEST_CASE("login scene gate: the launch's first preparation starts at once without a free area") {
    auto wish = full_wish();
    wish.startup = true;
    wish.area = false;
    app::LoginSceneGate gate;
    CHECK(gate.step(wish, true, 10.0) == app::LoginSceneStep::Prepare);
    // Still no free area: it prepares but does not load or show without one.
    CHECK(gate.step(wish, true, 10.0) == app::LoginSceneStep::None);
    CHECK_FALSE(gate.shown(wish));
    auto no_area = wish;
    no_area.area = false;
    CHECK(gate.step(no_area, true, 11.0) == app::LoginSceneStep::None);
    auto with_area = no_area;
    with_area.area = true;
    CHECK(gate.step(with_area, true, 11.0) == app::LoginSceneStep::Load);
    CHECK_FALSE(gate.shown(with_area));
    gate.loaded(true);
    CHECK_FALSE(gate.shown(no_area));
    CHECK(gate.shown(with_area));

    // Later changes on the login screen still wait 0.25 s, and need a free area before preparing is not required
    // for the wait: the timer runs without it, Load still needs it.
    auto later = full_wish();
    app::LoginSceneGate changed;
    CHECK(changed.step(later, true, 10.0) == app::LoginSceneStep::None);
    CHECK(changed.step(later, true, 10.24) == app::LoginSceneStep::None);
    CHECK(changed.step(later, true, 10.25) == app::LoginSceneStep::Prepare);
    auto no_area_later = later;
    no_area_later.area = false;
    CHECK(changed.step(no_area_later, true, 11.0) == app::LoginSceneStep::None);
    CHECK(changed.step(later, true, 11.0) == app::LoginSceneStep::Load);
}

TEST_CASE("login scene gate: a failed first scene is remembered") {
    auto wish = full_wish();
    wish.startup = true;
    app::LoginSceneGate gate;
    REQUIRE(gate.step(wish, true, 10.0) == app::LoginSceneStep::Prepare);
    REQUIRE(gate.step(wish, true, 11.0) == app::LoginSceneStep::Load);
    gate.loaded(false);
    CHECK(gate.failed(wish));
    auto retry = wish;
    retry.startup = false;
    CHECK(gate.step(retry, true, 12.0) == app::LoginSceneStep::None);
    CHECK(gate.step(retry, true, 13.0) == app::LoginSceneStep::None);
    auto other = retry;
    other.scene = "other";
    CHECK(gate.step(other, true, 14.0) == app::LoginSceneStep::None);
    CHECK(gate.step(other, true, 14.25) == app::LoginSceneStep::Prepare);
}

TEST_CASE("login hold gate: holds only for a normal start and releases on every reason") {
    auto normal = [] {
        app::LoginHoldWish w;
        w.normal_start = true;
        w.option_on = true;
        w.has_look = true;
        return w;
    };
    {
        app::LoginHoldGate gate;
        CHECK(gate.holding(normal(), 0.0));
        CHECK(gate.release() == app::LoginHoldRelease::None);
        CHECK(gate.holding(normal(), 1.0));
        CHECK_FALSE(gate.holding(normal(), app::kLoginHoldTimeoutSeconds));
        CHECK(gate.release() == app::LoginHoldRelease::Timeout);
        CHECK_FALSE(gate.holding(normal(), 0.0));
    }
    {
        app::LoginHoldGate gate;
        CHECK(gate.holding(normal(), 0.0));
        auto shown = normal();
        shown.scene_shown = app::login_scene_complete(false, true);
        CHECK(gate.holding(shown, 0.1)); // the picture was still over the scene
        shown.scene_shown = app::login_scene_complete(true, false);
        CHECK(gate.holding(shown, 0.2)); // the scene went again
        shown.scene_shown = app::login_scene_complete(true, true);
        CHECK_FALSE(gate.holding(shown, 0.3));
        CHECK(gate.release() == app::LoginHoldRelease::SceneShown);
    }
    {
        app::LoginHoldGate gate;
        CHECK(gate.holding(normal(), 0.0));
        auto failed = normal();
        failed.scene_failed = true;
        CHECK_FALSE(gate.holding(failed, 0.1));
        CHECK(gate.release() == app::LoginHoldRelease::SceneFailed);
    }
    {
        app::LoginHoldGate gate;
        CHECK(gate.holding(normal(), 0.0));
        auto lost = normal();
        lost.device_lost = true;
        CHECK_FALSE(gate.holding(lost, 0.1));
        CHECK(gate.release() == app::LoginHoldRelease::DeviceLost);
    }
    const auto not_held = [&](auto change) {
        app::LoginHoldGate gate;
        auto w = normal();
        change(w);
        CHECK_FALSE(gate.holding(w, 0.0));
        CHECK(gate.release() == app::LoginHoldRelease::NotWanted);
    };
    not_held([](auto& w) { w.normal_start = false; });
    not_held([](auto& w) { w.option_on = false; });
    not_held([](auto& w) { w.has_look = false; });
    not_held([](auto& w) { w.setup = true; });
}

TEST_CASE("login scene gate: another scene drops, waits and prepares like another server") {
    auto wish = full_wish();
    wish.scene = "";
    app::LoginSceneGate gate;
    load_gate(gate, wish, 10.0);
    auto other = wish;
    other.scene = "original";
    CHECK(gate.step(other, false, 12.0) == app::LoginSceneStep::Drop);
    CHECK_FALSE(gate.shown(other));
    CHECK(gate.step(other, false, 12.0) == app::LoginSceneStep::None);
    CHECK(gate.step(other, false, 12.24) == app::LoginSceneStep::None);
    CHECK(gate.step(other, false, 12.25) == app::LoginSceneStep::Prepare);
}

TEST_CASE("login scene gate: a load may take several frames, and is dropped in between when unwanted") {
    const auto wish = full_wish();
    app::LoginSceneGate gate;
    prepare_gate(gate, wish, 10.0);
    REQUIRE(gate.step(wish, true, 11.0) == app::LoginSceneStep::Load);
    // Handed out once; not shown until it is answered, and a row without a look meanwhile does not end it.
    auto no_look = wish;
    no_look.has_look = false;
    for (const auto& w : {wish, no_look, wish}) {
        CHECK(gate.step(w, true, 11.1) == app::LoginSceneStep::None);
        CHECK_FALSE(gate.shown(w));
    }
    gate.loaded(true);
    CHECK(gate.shown(wish));

    app::LoginSceneGate other;
    prepare_gate(other, wish, 10.0);
    REQUIRE(other.step(wish, true, 11.0) == app::LoginSceneStep::Load);
    auto server = wish;
    server.server = "other";
    CHECK(other.step(server, true, 11.1) == app::LoginSceneStep::Drop);
}

TEST_CASE("login scene gate: a launcher's boxes keep the scene away until none runs") {
    CHECK(app::login_scene_idle({}));
    CHECK_FALSE(app::login_scene_idle({.login = true}));
    CHECK_FALSE(app::login_scene_idle({.setup = true}));
    CHECK_FALSE(app::login_scene_idle({.box = true}));

    app::LoginSceneGate gate;
    auto wish = full_wish();
    load_gate(gate, wish, 10.0);
    wish.idle = app::login_scene_idle({.box_launching = true});
    CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::Drop);
    CHECK(gate.step(wish, true, 13.0) == app::LoginSceneStep::None);
    CHECK(gate.step(wish, true, 14.0) == app::LoginSceneStep::None);
    wish.idle = app::login_scene_idle({});
    CHECK(gate.step(wish, true, 20.0) == app::LoginSceneStep::None);
    CHECK(gate.step(wish, true, 20.25) == app::LoginSceneStep::Prepare);
}

TEST_CASE("login scene gate: a failed scene is remembered per (server, scene)") {
    auto a = full_wish();
    a.scene = "a";
    app::LoginSceneGate gate;
    prepare_gate(gate, a, 10.0);
    REQUIRE(gate.step(a, true, 11.0) == app::LoginSceneStep::Load);
    gate.loaded(false);
    // The same pair without anything else in between stays failed.
    CHECK(gate.step(a, true, 12.0) == app::LoginSceneStep::None);
    CHECK(gate.step(a, true, 13.0) == app::LoginSceneStep::None);
    // Another scene of the same server may be prepared.
    auto b = a;
    b.scene = "b";
    CHECK(gate.step(b, true, 14.0) == app::LoginSceneStep::None);
    CHECK(gate.step(b, true, 14.25) == app::LoginSceneStep::Prepare);
    // And another server's scene as well.
    app::LoginSceneGate moved;
    prepare_gate(moved, a, 10.0);
    REQUIRE(moved.step(a, true, 11.0) == app::LoginSceneStep::Load);
    moved.loaded(false);
    auto other = a;
    other.scene = "b";
    CHECK(moved.step(other, true, 12.0) == app::LoginSceneStep::None);
    CHECK(moved.step(other, true, 12.25) == app::LoginSceneStep::Prepare);
    auto other_server = a;
    other_server.server = "other";
    CHECK(moved.step(other_server, true, 13.0) == app::LoginSceneStep::Drop);
    CHECK(moved.step(other_server, true, 14.0) == app::LoginSceneStep::None);
    CHECK(moved.step(other_server, true, 14.25) == app::LoginSceneStep::Prepare);
}

TEST_CASE("login scene gate: side is the login card on the left") {
    const auto wish = full_wish();
    app::LoginSceneGate gate;
    CHECK(gate.side(wish));
    auto w = wish;
    w.on = false;
    CHECK_FALSE(gate.side(w));
    w = wish;
    w.picked = false;
    CHECK_FALSE(gate.side(w));
    w = wish;
    w.setup = true;
    CHECK_FALSE(gate.side(w));
    w = wish;
    w.base_files = false;
    CHECK_FALSE(gate.side(w));
    w = wish;
    w.has_look = false; // the note stays on the left
    CHECK(gate.side(w));
    w = wish;
    w.idle = false; // busy keeps the card where it was
    CHECK(gate.side(w));
    // During preparing and loading the card is still at the left.
    prepare_gate(gate, wish, 10.0);
    CHECK(gate.side(wish));
    REQUIRE(gate.step(wish, true, 10.25) == app::LoginSceneStep::Load);
    CHECK(gate.side(wish));
    gate.loaded(false);
    CHECK_FALSE(gate.side(wish));
    auto other_scene = wish;
    other_scene.scene = "other";
    CHECK(gate.side(other_scene));
    auto other_server = wish;
    other_server.server = "other";
    CHECK(gate.side(other_server));
    app::LoginSceneGate loaded;
    load_gate(loaded, wish, 10.0);
    CHECK(loaded.side(wish));
}

TEST_CASE("login scene gate: preparing drops when unwanted and loads when ready and wanted") {
    const auto wish = full_wish();
    const auto drops = [&](auto change) {
        app::LoginSceneGate gate;
        prepare_gate(gate, wish, 10.0);
        auto changed = wish;
        change(changed);
        CHECK(gate.step(changed, true, 11.0) == app::LoginSceneStep::Drop);
        CHECK_FALSE(gate.shown(changed));
        // Back in Off, the wait begins again.
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 12.25) == app::LoginSceneStep::Prepare);
    };
    drops([](auto& w) { w.on = false; });
    drops([](auto& w) { w.idle = false; });
    drops([](auto& w) { w.server = "other"; });

    app::LoginSceneGate gate;
    prepare_gate(gate, wish, 10.0);
    CHECK_FALSE(gate.shown(wish));
    CHECK(gate.step(wish, false, 11.0) == app::LoginSceneStep::None); // not ready yet
    auto no_look = wish;
    no_look.has_look = false;
    CHECK(gate.step(no_look, true, 11.0) == app::LoginSceneStep::None); // stays preparing
    auto no_area = wish;
    no_area.area = false;
    CHECK(gate.step(no_area, true, 11.0) == app::LoginSceneStep::None); // stays preparing
    CHECK(gate.step(wish, true, 11.0) == app::LoginSceneStep::Load);
    CHECK(gate.step(wish, true, 11.0) == app::LoginSceneStep::None); // already loading
    gate.loaded(true);
    CHECK(gate.shown(wish));
}

TEST_CASE("login scene gate: a loaded scene drops when unwanted, and shown follows look and area") {
    const auto wish = full_wish();
    const auto drops = [&](auto change) {
        app::LoginSceneGate gate;
        load_gate(gate, wish, 10.0);
        auto changed = wish;
        change(changed);
        CHECK(gate.step(changed, false, 12.0) == app::LoginSceneStep::Drop);
        CHECK_FALSE(gate.shown(changed));
        CHECK(gate.step(wish, false, 13.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, false, 13.25) == app::LoginSceneStep::Prepare);
    };
    drops([](auto& w) { w.on = false; });
    drops([](auto& w) { w.idle = false; });
    drops([](auto& w) { w.server = "other"; });

    app::LoginSceneGate gate;
    load_gate(gate, wish, 10.0);
    auto no_look = wish;
    no_look.has_look = false;
    CHECK(gate.step(no_look, false, 12.0) == app::LoginSceneStep::None); // stays standing
    CHECK_FALSE(gate.shown(no_look));
    CHECK(gate.shown(wish));
    auto no_area = wish;
    no_area.area = false;
    CHECK(gate.step(no_area, false, 12.0) == app::LoginSceneStep::None);
    CHECK_FALSE(gate.shown(no_area));
    CHECK(gate.step(wish, false, 12.0) == app::LoginSceneStep::None);
    CHECK(gate.shown(wish));
}

TEST_CASE("login scene gate: a failed load remembers the server until another one or the option is cycled") {
    const auto wish = full_wish();
    app::LoginSceneGate failed;
    prepare_gate(failed, wish, 10.0);
    CHECK(failed.step(wish, true, 11.0) == app::LoginSceneStep::Load);
    failed.loaded(false);
    CHECK_FALSE(failed.shown(wish));
    auto playing = wish;
    playing.idle = false;
    CHECK(failed.step(playing, true, 12.0) == app::LoginSceneStep::None);
    CHECK(failed.step(wish, true, 13.0) == app::LoginSceneStep::None);
    CHECK(failed.step(wish, true, 14.0) == app::LoginSceneStep::None); // same server stays failed

    // Option off and on again forgets the failure.
    auto off = wish;
    off.on = false;
    CHECK(failed.step(off, true, 15.0) == app::LoginSceneStep::None);
    CHECK(failed.step(wish, true, 16.0) == app::LoginSceneStep::None);
    CHECK(failed.step(wish, true, 16.25) == app::LoginSceneStep::Prepare);

    // Another server forgets the failure too.
    app::LoginSceneGate moved;
    prepare_gate(moved, wish, 10.0);
    REQUIRE(moved.step(wish, true, 11.0) == app::LoginSceneStep::Load);
    moved.loaded(false);
    auto other = wish;
    other.server = "other";
    CHECK(moved.step(other, true, 12.0) == app::LoginSceneStep::None);
    CHECK(moved.step(other, true, 12.25) == app::LoginSceneStep::Prepare);
    // And the first server may be tried again after another one was tried.
    CHECK(moved.step(wish, true, 13.0) == app::LoginSceneStep::Drop);
    CHECK(moved.step(wish, true, 14.0) == app::LoginSceneStep::None);
    CHECK(moved.step(wish, true, 14.25) == app::LoginSceneStep::Prepare);
}

TEST_CASE("login scene gate: device loss and gone") {
    const auto wish = full_wish();
    // A renderer restart requested is not a failure, whether loading or standing.
    {
        app::LoginSceneGate gate;
        prepare_gate(gate, wish, 10.0);
        CHECK(gate.step(wish, true, 11.0) == app::LoginSceneStep::Load);
        CHECK(gate.device_lost(true, true, false));
        CHECK_FALSE(gate.shown(wish));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 12.25) == app::LoginSceneStep::Prepare);
    }
    {
        app::LoginSceneGate gate;
        load_gate(gate, wish, 10.0);
        CHECK(gate.device_lost(true, false, false));
        CHECK_FALSE(gate.shown(wish));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 12.25) == app::LoginSceneStep::Prepare);
    }
    // A real loss while loading fails the server.
    {
        app::LoginSceneGate gate;
        prepare_gate(gate, wish, 10.0);
        REQUIRE(gate.step(wish, true, 11.0) == app::LoginSceneStep::Load);
        CHECK(gate.device_lost(false, true, false));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 13.0) == app::LoginSceneStep::None);
        auto other = wish;
        other.server = "other";
        CHECK(gate.step(other, true, 14.0) == app::LoginSceneStep::None);
        CHECK(gate.step(other, true, 14.25) == app::LoginSceneStep::Prepare);
    }
    // A real loss while standing: the first is Off, the second fails the server.
    {
        app::LoginSceneGate gate;
        load_gate(gate, wish, 10.0);
        CHECK(gate.device_lost(false, false, false));
        CHECK_FALSE(gate.shown(wish));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 12.25) == app::LoginSceneStep::Prepare);
        REQUIRE(gate.step(wish, true, 12.25) == app::LoginSceneStep::Load);
        gate.loaded(true);
        CHECK(gate.device_lost(false, false, false));
        CHECK(gate.step(wish, true, 13.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 14.0) == app::LoginSceneStep::None);
    }
    // A renderer that keeps its objects: the scene stands through a restart and the first loss. The second one fails
    // it, and the caller is told to unload it, also when the gate is off by then.
    {
        app::LoginSceneGate gate;
        load_gate(gate, wish, 10.0);
        CHECK_FALSE(gate.device_lost(true, false, true));
        CHECK(gate.shown(wish));
        CHECK_FALSE(gate.device_lost(false, false, true));
        CHECK(gate.shown(wish));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.device_lost(false, false, true));
        CHECK_FALSE(gate.shown(wish));
        CHECK_FALSE(gate.side(wish));
        CHECK(gate.device_lost(false, false, true));
        CHECK(gate.step(wish, true, 13.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 14.0) == app::LoginSceneStep::None);
    }
    // One lost while it loads is half made: it does not stand there either.
    {
        app::LoginSceneGate gate;
        prepare_gate(gate, wish, 10.0);
        REQUIRE(gate.step(wish, true, 11.0) == app::LoginSceneStep::Load);
        CHECK(gate.device_lost(false, true, true));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 13.0) == app::LoginSceneStep::None);
    }
    // A real loss during Preparing, before anything is loading, is not a failure.
    {
        app::LoginSceneGate gate;
        prepare_gate(gate, wish, 10.0);
        CHECK(gate.device_lost(false, false, false));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 12.25) == app::LoginSceneStep::Prepare);
    }
    // A late loaded(true) after the scene was already gone does not bring it back.
    {
        app::LoginSceneGate gate;
        prepare_gate(gate, wish, 10.0);
        REQUIRE(gate.step(wish, true, 11.0) == app::LoginSceneStep::Load);
        gate.gone();
        gate.loaded(true);
        CHECK_FALSE(gate.shown(wish));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 12.25) == app::LoginSceneStep::Prepare);
    }
    // The standing-loss count belongs to one server.
    {
        app::LoginSceneGate gate;
        auto first = wish;
        first.server = "first";
        auto second = wish;
        second.server = "second";
        load_gate(gate, first, 10.0);
        CHECK(gate.device_lost(false, false, false));
        CHECK(gate.step(second, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(second, true, 12.25) == app::LoginSceneStep::Prepare);
        REQUIRE(gate.step(second, true, 12.25) == app::LoginSceneStep::Load);
        gate.loaded(true);
        CHECK(gate.device_lost(false, false, false));
        CHECK(gate.step(second, true, 13.0) == app::LoginSceneStep::None);
        CHECK(gate.step(second, true, 13.25) == app::LoginSceneStep::Prepare);
    }
    // gone() unloads without counting as a failure.
    {
        app::LoginSceneGate gate;
        load_gate(gate, wish, 10.0);
        gate.gone();
        CHECK_FALSE(gate.shown(wish));
        CHECK(gate.step(wish, true, 12.0) == app::LoginSceneStep::None);
        CHECK(gate.step(wish, true, 12.25) == app::LoginSceneStep::Prepare);
    }
}

TEST_CASE("login scene gate: note tells when a picked character has no look yet") {
    const auto wish = full_wish();
    CHECK_FALSE(app::LoginSceneGate::note(wish));
    auto w = wish;
    w.has_look = false;
    CHECK(app::LoginSceneGate::note(w));
    w.picked = false;
    CHECK_FALSE(app::LoginSceneGate::note(w));
    w.picked = true;
    w.on = false;
    CHECK_FALSE(app::LoginSceneGate::note(w));
    w.on = true;
    w.idle = false;
    CHECK_FALSE(app::LoginSceneGate::note(w));
}

TEST_CASE("login scene prep: prepares heights and characters on its thread, takes, drops and starts again") {
    test::ScratchDir dir("login_scene_prep");
    std::filesystem::create_directories(dir.path() / "Resources");
    {
        std::ofstream racedata(dir.path() / "racedata.txt");
        constexpr int kSlowLines = 1000000; // keeps the thread busy so drop lands while it reads
        std::string slow;
        slow.reserve(static_cast<std::size_t>(kSlowLines) * 2);
        for (int i = 0; i < kSlowLines; ++i) slow += "1\n";
        racedata << slow << height_line(1, 5.5f, 4.5f);
    }
    std::ofstream(dir.path() / "Resources" / "moddat.ini") << "[HUM]\nROffset=2.5\n";
    GameDir game(dir.path());

    app::LoginScenePrep prep;
    CHECK_FALSE(prep.started());
    CHECK_FALSE(prep.ready());
    CHECK_FALSE(prep.take().heights);
    REQUIRE(prep.start(prep_request(game)));
    CHECK(prep.started());
    REQUIRE(wait_prep_ready(prep));
    CHECK(prep.ready());
    auto result = prep.take();
    CHECK_FALSE(prep.started());
    CHECK_FALSE(prep.ready());
    REQUIRE(result.heights);
    CHECK(result.heights->default_height(1, 0) == doctest::Approx(5.5f));
    CHECK(result.heights->default_height(1, 1) == doctest::Approx(4.5f));
    CHECK(result.heights->roffset("HUM") == doctest::Approx(2.5f));
    REQUIRE(result.characters);
    CHECK(result.characters->loaded());
    prep.wait_ended();

    // Dropped while the thread reads, and started again once it has ended.
    app::LoginScenePrep dropping;
    REQUIRE(dropping.start(prep_request(game)));
    dropping.drop();
    CHECK_FALSE(dropping.started());
    CHECK_FALSE(dropping.ready());
    REQUIRE(start_prep_soon(dropping, prep_request(game)));
    REQUIRE(wait_prep_ready(dropping));
    auto again = dropping.take();
    REQUIRE(again.heights);
    CHECK(again.heights->default_height(1, 0) == doctest::Approx(5.5f));
    CHECK(again.characters);
    CHECK_FALSE(again.objects); // not asked for
    dropping.wait_ended();

    // The destructor waits for the thread too.
    {
        app::LoginScenePrep scoped;
        REQUIRE(scoped.start(prep_request(game)));
    }
    CHECK(true);
}

TEST_CASE("login scene prep: the picked model is built and dressed on the thread, in the archives the client has") {
    test::ScratchDir dir("login_scene_dressed");
    const auto bytes = test::portable_actor_fixtures::archive_bytes();
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    const GameDir game(dir.path());

    app::LoginScenePrep prep;
    REQUIRE(prep.start(prep_request(game)));
    REQUIRE(wait_prep_ready(prep));
    auto first = prep.take();
    REQUIRE(first.characters);
    const auto library = first.characters->library_for_zone(game, "clz");
    REQUIRE(library);
    const auto made = library->cache_memory();
    CHECK(made.models == 1);
    CHECK(made.appearances == 1);
    // What the first frame asks for is what is there: nothing more is made.
    const auto model = library->model("HUM");
    REQUIRE(model);
    const auto look = library->dress(*model, prep_request(game).model.appearance);
    REQUIRE(look);
    CHECK(library->cache_memory().appearances == 1);

    // Archives the client has open are shared, not read again: the model is the same object.
    auto again = prep_request(game);
    again.characters = *first.characters;
    REQUIRE(start_prep_soon(prep, again));
    REQUIRE(wait_prep_ready(prep));
    auto second = prep.take();
    REQUIRE(second.characters);
    const auto shared = second.characters->library_for_zone(game, "clz");
    REQUIRE(shared);
    CHECK(shared != library);
    CHECK(shared->model("HUM") == model);
}

TEST_CASE("login scene prep: the picked server's files are found on the thread and taken by the client") {
    test::ScratchDir dir("login_scene_files");
    const auto base = dir.path() / "base", server = dir.path() / "servers" / "s1";
    std::filesystem::create_directories(base / "Resources");
    std::filesystem::create_directories(server / "assets");
    std::ofstream(base / "racedata.txt") << height_line(1, 5.5f, 4.5f);
    std::ofstream(server / "assets" / "racedata.txt") << height_line(1, 7.5f, 4.5f);
    std::ofstream(server / "assets" / "new.eqg") << "new";
    GameDir game(base);

    auto in = prep_request(game);
    in.overlay = server / "assets";
    app::LoginScenePrep prep;
    CHECK_FALSE(prep.take_files());
    REQUIRE(prep.start(in));
    REQUIRE(wait_prep_ready(prep));
    auto files = prep.take_files();
    REQUIRE(files);
    CHECK_FALSE(prep.take_files()); // once
    CHECK(files->any);
    CHECK(files->changed);
    CHECK_FALSE(files->only);
    CHECK_FALSE(game.overlay());
    game.take_overlay(files->game);
    CHECK(game.overlay() == in.overlay);
    CHECK(game.from_overlay("new.eqg"));
    CHECK(game.files_token() == files->game.files_token()); // nothing was merged again
    // The rest was read from the server's files, and what the client had read is read anew.
    auto result = prep.take();
    REQUIRE(result.heights);
    CHECK(result.heights->default_height(1, 0) == doctest::Approx(7.5f));
    CHECK(result.objects);

    // The same server again: nothing to take. Without a server the overlay goes.
    in.game = game;
    REQUIRE(start_prep_soon(prep, in));
    REQUIRE(wait_prep_ready(prep));
    files = prep.take_files();
    REQUIRE(files);
    CHECK(files->any);
    CHECK_FALSE(files->changed);
    in.overlay.reset();
    REQUIRE(start_prep_soon(prep, in));
    REQUIRE(wait_prep_ready(prep));
    files = prep.take_files();
    REQUIRE(files);
    CHECK_FALSE(files->any);
    CHECK(files->changed);
    game.take_overlay(files->game);
    CHECK_FALSE(game.overlay());
    CHECK_FALSE(game.exists("new.eqg"));
}

TEST_CASE("object index: Resources/OnDemandResources.txt's models by name") {
    const auto index = app::parse_object_index("Trade.eqg^it1.mod^IT1_ACTORDEF^EQGM\r\nb.eqg^b.mod^b_actordef^eqgs\n"
                                               "a.eqg^a.lay^A^EQGL\n../x.eqg^x^X_ACTORDEF^EQGM\ntoo^short\n"
                                               "other.eqg^it1.mod^IT1_ACTORDEF^EQGM");
    REQUIRE(index.size() == 2);
    CHECK(index.at("IT1").archive == "trade.eqg"); // the first line of a name counts
    CHECK(index.at("IT1").member == "it1.mod");
    CHECK_FALSE(index.at("IT1").skinned);
    CHECK(index.at("B").skinned);
    CHECK(app::read_object_index(GameDir{}).empty());
}

TEST_CASE("login scene prep: a missing or broken game folder never crashes the thread") {
    SUBCASE("empty folder") {
        test::ScratchDir dir("login_scene_empty");
        GameDir game(dir.path());
        app::LoginScenePrep prep;
        REQUIRE(prep.start(prep_request(game)));
        REQUIRE(wait_prep_ready(prep));
        auto result = prep.take();
        REQUIRE(result.heights);
        CHECK(result.heights->default_height(1, 0) == doctest::Approx(game::kDefaultHeight));
        prep.wait_ended();
    }
    SUBCASE("no folder at all") {
        GameDir empty;
        app::LoginScenePrep prep;
        REQUIRE(prep.start(prep_request(empty)));
        REQUIRE(wait_prep_ready(prep));
        auto result = prep.take();
        REQUIRE(result.heights);
        prep.wait_ended();
    }
    SUBCASE("broken archives") {
        test::ScratchDir dir("login_scene_broken");
        const std::string garbage(4096, '\xff');
        std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary) << garbage;
        std::ofstream(dir.path() / "clz_chr.s3d", std::ios::binary) << garbage;
        GameDir game(dir.path());
        app::LoginScenePrep prep;
        REQUIRE(prep.start(prep_request(game)));
        REQUIRE(wait_prep_ready(prep));
        auto result = prep.take();
        REQUIRE(result.heights);
        prep.wait_ended();
    }
}

TEST_CASE("login scene: every playable race and gender model's bounds fit the login camera" *
          doctest::skip(!test::game_dir())) {
    const GameDir& game = *test::game_dir();
    app::LoginScenePrep prep;
    REQUIRE(prep.start(prep_request(game)));
    REQUIRE(wait_prep_ready(prep));
    auto result = prep.take();
    REQUIRE(result.heights);
    REQUIRE(result.characters);
    CHECK(result.characters->loaded());
    const auto library = result.characters->library_for_zone(game, "clz");
    REQUIRE(library);

    constexpr std::array<std::uint32_t, 16> kPlayableRaces{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 128, 130, 330, 522};
    const View& view = kViews[0];
    for (std::uint32_t race : kPlayableRaces) {
        for (std::uint8_t gender : {std::uint8_t{0}, std::uint8_t{1}}) {
            const auto code = game::height_model_code(static_cast<std::int32_t>(race), gender);
            CAPTURE(race);
            CAPTURE(gender);
            CAPTURE(code);
            const auto model = library->model(code);
            REQUIRE(model);
            CHECK(model->bounds_max.x > model->bounds_min.x);
            CHECK(model->bounds_max.y > model->bounds_min.y);
            CHECK(model->bounds_max.z > model->bounds_min.z);
            game::Appearance look;
            const auto dressed = library->dress(*model, look);
            REQUIRE(dressed);
            render::ActorDraw actor;
            actor.model = model.get();
            actor.scale = 1.0f;
            const auto reach = app::login_scene_reach(actor, *dressed);
            if (code == "OGM" || code == "HUM" || code == "TRM") {
                REQUIRE(reach);
                CHECK(reach->hi.y - reach->lo.y < model->bounds_max.y - model->bounds_min.y);
            }
            game::LoginCameraInput in;
            if (reach) {
                in.lo = {reach->lo.x, reach->lo.y, model->bounds_min.z};
                in.hi = {reach->hi.x, reach->hi.y, model->bounds_max.z};
            } else {
                in.lo = model->bounds_min;
                in.hi = model->bounds_max;
            }
            in.middle = {0.0f, 0.0f, (in.lo.z + in.hi.z) * 0.5f};
            in.area = view.area;
            in.width = view.width;
            in.height = view.height;
            in.min_distance = 1.0f;
            in.max_distance = 200.0f;
            const game::LoginCamera cam = game::login_scene_camera(in);
            CHECK(cam.fov_units == doctest::Approx(game::kStockFovUnits));
            check_camera_fits(in, cam);
        }
    }
    prep.wait_ended();
}
