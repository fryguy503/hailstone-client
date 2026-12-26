// app/login_scene_reach.h: the standing poses' real width, sampled from the clips the drawing plays.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include "app/login_scene_reach.h"
#include "assets/character.h"
#include "game/appearance.h"
#include "game/login_scene_camera.h"
#include "game/spawn_heights.h"
#include "game_files.h"
#include "render/actor_draw.h"
#include "render/actor_packs.h"
#include "render/actor_layers.h"
#include "render/camera.h"

using namespace hailstone;

namespace {

// Two bones at the origin: bone 0 turns in the idle clips, bone 1 holds a point outside the body.
assets::CharacterModel reach_model() {
    assets::CharacterModel model;
    model.code = "TST";
    model.bone_names = {"TST_ROOT_DAG", "TST_HAND_DAG"};
    model.parents = {-1, -1};
    model.order = {0, 1};
    // The T-pose is 10 wide (y from -5 to 5).
    model.bounds_min = {-1.0f, -5.0f, 0.0f};
    model.bounds_max = {1.0f, 5.0f, 4.0f};
    assets::AnimationClip rest;
    rest.frame_ms = 100;
    rest.frame_count = 1;
    rest.tracks.resize(2);
    rest.tracks[0].push_back(assets::BonePose{});
    rest.tracks[1].push_back(assets::BonePose{});
    model.clips[""] = rest;
    return model;
}

// The idle clip turns bone 0 about x, bringing (0, +-5, 0) to (0, +-2, +-...): width 4. Bone 1 moves its point by
// `hand`.
assets::AnimationClip idle_clip(glm::vec3 hand = {0.0f, 0.0f, 0.0f}) {
    assets::AnimationClip idle;
    idle.frame_ms = 100;
    idle.frame_count = 1;
    idle.tracks.resize(2);
    assets::BonePose turn;
    turn.rotation = glm::angleAxis(std::acos(0.4f), glm::vec3(1.0f, 0.0f, 0.0f));
    idle.tracks[0].push_back(turn);
    assets::BonePose held;
    held.translation = hand;
    idle.tracks[1].push_back(held);
    return idle;
}

assets::CharacterMesh body_mesh() {
    assets::CharacterMesh mesh;
    for (float y : {-5.0f, 5.0f}) {
        assets::SkinnedVertex v;
        v.position = {0.0f, y, 0.0f};
        v.bones[0] = 0;
        mesh.vertices.push_back(v);
    }
    return mesh;
}

assets::SkinnedVertex hand_point(float y) {
    assets::SkinnedVertex held;
    held.position = {0.0f, y, 0.0f};
    held.bones[0] = 1;
    return held;
}

render::ActorDraw actor_for(const assets::CharacterModel& model) {
    render::ActorDraw actor;
    actor.model = &model;
    actor.scale = 1.0f;
    return actor;
}

// The dressed mesh's world points over 8 moments of `clip`, skinned as the renderer draws them.
void collect_points(const render::ActorDraw& actor, const assets::CharacterMesh& dressed,
                    const assets::AnimationClip& clip, std::vector<glm::vec3>& out) {
    const assets::CharacterModel& model = *actor.model;
    const glm::mat4 instance = render::actor_draw_matrix(actor);
    const float duration = clip.duration_seconds();
    std::vector<assets::BonePose> local, previous;
    std::vector<glm::mat4> world;
    for (int i = 0; i < 8; ++i) {
        render::ActorDraw draw = actor;
        draw.clip = &clip;
        draw.time = duration * static_cast<float>(i) / 8.0f;
        draw.loop = true;
        draw.previous_clip = nullptr;
        draw.previous_time = 0.0f;
        draw.previous_loop = true;
        draw.blend = 1.0f;
        draw.upper_clip = nullptr;
        draw.upper_previous_clip = nullptr;
        draw.upper_blend = 1.0f;
        draw.bone_groups = nullptr;
        render::pose_actor(model, render::actor_pose_input(draw), local, previous, world);
        model.skin(world);
        assets::CharacterMesh::PoseClock clock;
        clock.time_ms = draw.global_ms;
        clock.camera_view = draw.camera_view ? &*draw.camera_view : nullptr;
        clock.instance = instance;
        REQUIRE(dressed.append_skin_bones(world, dressed.posed.empty() ? nullptr : &clock));
        for (const assets::SkinnedVertex& v : dressed.vertices) {
            glm::mat4 skin(0.0f);
            bool bound = false;
            for (std::size_t k = 0; k < v.bones.size(); ++k) {
                const float w = v.weights[static_cast<glm::length_t>(k)];
                if (k > 0 && !(w > 0.0f)) continue;
                const std::size_t bone = v.bones[k];
                if (bone < world.size()) {
                    skin += world[bone] * w;
                    bound = true;
                }
            }
            if (bound) out.push_back(glm::vec3(instance * skin * glm::vec4(v.position, 1.0f)));
        }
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

} // namespace

TEST_CASE("login scene reach: the idle pose is narrower than the T-pose") {
    assets::CharacterModel model = reach_model();
    model.clips["P01"] = idle_clip();
    const assets::CharacterMesh mesh = body_mesh();
    const auto reach = app::login_scene_reach(actor_for(model), mesh);
    REQUIRE(reach);
    CHECK(reach->hi.y - reach->lo.y == doctest::Approx(4.0f).epsilon(0.001));
    CHECK(reach->lo.y == doctest::Approx(-2.0f).epsilon(0.001));
    CHECK(reach->hi.y == doctest::Approx(2.0f).epsilon(0.001));
}

TEST_CASE("login scene reach: a held variant counts only while the character holds something") {
    assets::CharacterModel model = reach_model();
    // P01 keeps the hand point (at y 8) at the origin; its held variant P01B leaves it out at y 8.
    model.clips["P01"] = idle_clip({0.0f, -8.0f, 0.0f});
    model.clips["P01B"] = idle_clip();
    model.held_aliases["P01"] = "P01B";
    assets::CharacterMesh mesh = body_mesh();
    mesh.vertices.push_back(hand_point(8.0f));
    render::ActorDraw actor = actor_for(model);
    actor.holding = false;
    const auto plain = app::login_scene_reach(actor, mesh);
    REQUIRE(plain);
    CHECK(plain->lo.y == doctest::Approx(-2.0f).epsilon(0.001));
    CHECK(plain->hi.y == doctest::Approx(2.0f).epsilon(0.001));
    actor.holding = true;
    const auto held = app::login_scene_reach(actor, mesh);
    REQUIRE(held);
    CHECK(held->lo.y == doctest::Approx(-2.0f).epsilon(0.001));
    CHECK(held->hi.y == doctest::Approx(8.0f).epsilon(0.001));
}

TEST_CASE("login scene reach: the other standing clips count too, so the character does not jump") {
    assets::CharacterModel model = reach_model();
    model.clips["P01"] = idle_clip({0.0f, -8.0f, 0.0f});
    model.clips["O01"] = idle_clip();
    assets::CharacterMesh mesh = body_mesh();
    mesh.vertices.push_back(hand_point(8.0f));
    const auto reach = app::login_scene_reach(actor_for(model), mesh);
    REQUIRE(reach);
    CHECK(reach->lo.y == doctest::Approx(-2.0f).epsilon(0.001));
    CHECK(reach->hi.y == doctest::Approx(8.0f).epsilon(0.001));
}

TEST_CASE("login scene reach: without a clip or without points there is no result") {
    assets::CharacterModel model = reach_model();
    model.clips.clear();
    const assets::CharacterMesh mesh = body_mesh();
    CHECK_FALSE(app::login_scene_reach(actor_for(model), mesh));
    model.clips["P01"] = idle_clip();
    const assets::CharacterMesh empty;
    CHECK_FALSE(app::login_scene_reach(actor_for(model), empty));
}

TEST_CASE("login scene reach: the ogre's spear in hand stays right of the card at 1600x900" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    auto library = assets::CharacterLibrary::load(game, "", true);
    auto model = library.model("OGM");
    if (!model) {
        MESSAGE("EQ_GAME_DIR has no OGM model: the check was skipped");
        return;
    }
    auto racedata = game.read("racedata.txt");
    auto moddat = game.read("Resources/moddat.ini");
    if (!racedata || !moddat) {
        MESSAGE("EQ_GAME_DIR has no racedata.txt or Resources/moddat.ini: the check was skipped");
        return;
    }
    const auto text = [](const std::vector<std::byte>& bytes) {
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    const game::HeightTables tables = game::parse_height_tables(text(*racedata), text(*moddat));
    game::Spawn spawn;
    spawn.race = 10;
    spawn.gender = 0;
    spawn.class_id = 1;
    spawn.appearance.material[game::kSlotPrimary] = 10;
    game::normalize_appearance(spawn.appearance, spawn.race);
    game::set_heights(spawn.heights, game::height_inputs(&tables, spawn.race, spawn.gender, true), 0.0f, 1.0f);
    auto dressed = library.dress(*model, spawn.appearance);
    REQUIRE(dressed);
    render::ActorDraw actor = render::actor_spawn_draw(spawn, *model, &tables);
    actor.holding = game::holds_item(spawn.appearance);
    actor.pack = render::spawn_pack_state(spawn);
    const auto reach = app::login_scene_reach(actor, *dressed);
    REQUIRE(reach);

    // The script's scene area for 1600x900 with the wide card (x0 584, x1 1582, y0 82, y1 884), shrunk by air (5%):
    const auto air = [](float lo, float hi) {
        const float d = 0.05f * (hi - lo);
        return std::pair<float, float>{lo + d, hi - d};
    };
    const auto [x0, x1] = air(584.0f, 1582.0f);
    const auto [y0, y1] = air(82.0f, 884.0f);
    game::LoginCameraInput in;
    in.lo = {reach->lo.x, reach->lo.y, actor.position.z + model->bounds_min.z * actor.scale};
    in.hi = {reach->hi.x, reach->hi.y, actor.position.z + model->bounds_max.z * actor.scale};
    in.middle = {spawn.position.x, spawn.position.y, (in.lo.z + in.hi.z) * 0.5f};
    in.area = {x0 / 1600.0f, y0 / 900.0f, x1 / 1600.0f, y1 / 900.0f};
    in.middle_x = 1083.0f / 1600.0f;
    in.pitch = -4.0f;
    in.width = 1600;
    in.height = 900;
    in.min_distance = 1.0f;
    in.max_distance = 200.0f;
    const game::LoginCamera cam = game::login_scene_camera(in);

    std::vector<const assets::AnimationClip*> clips{model->clip("P01", true, actor.pack),
                                                   model->clip("O01", true, actor.pack)};
    clips.erase(std::remove(clips.begin(), clips.end(), nullptr), clips.end());
    std::sort(clips.begin(), clips.end());
    clips.erase(std::unique(clips.begin(), clips.end()), clips.end());
    REQUIRE_FALSE(clips.empty());
    std::vector<glm::vec3> points;
    for (const assets::AnimationClip* clip : clips) collect_points(actor, *dressed, *clip, points);
    REQUIRE_FALSE(points.empty());
    float leftmost = 1.0f;
    for (const glm::vec3& p : points) leftmost = std::min(leftmost, screen_position(in, cam, p).x);
    CHECK(leftmost > 584.0f / 1600.0f);
}
