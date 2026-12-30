#include <doctest/doctest.h>

#include <glm/gtc/matrix_transform.hpp>

#include "app/camera_obstruction.h"
#include "app/drawn_actors.h"
#include "game/group.h"
#include "game/social.h"
#include "game/world_state.h"

using namespace hailstone;

namespace {

class Scene final : public app::DrawnActors {
public:
    game::WorldState world;
    game::GroupState group;
    game::RaidState raid;
    render::CameraFadeSettings settings;
    render::CameraFadeState state;
    app::CameraSight sight{{-10, 0, 5}, {0, 0, 5}, {1, 0, 0}, false, &group, &raid};
    assets::CharacterModel model;
    assets::CharacterMesh mesh;
    glm::mat4 hand{1.0f};
    float seat_scale = 1.0f;

    Scene() {
        model.bounds_min = {-1, -1, -3};
        model.bounds_max = {1, 1, 3};
        world.player_id = 1;
        auto& me = add(1);
        me.position = {0, 0, 3};
        me.size = 6;
    }
    game::Spawn& add(std::uint32_t id) {
        auto& s = world.spawns[id];
        s.id = id;
        s.incarnation = id;
        s.position = {-5, 0, 3};
        s.heights.model_scale = 1;
        return s;
    }
    render::CameraFade step(std::uint32_t id, float dt = 0.31f) {
        return app::camera_obstruction(state, settings, world, *this, sight, dt).get(id);
    }
    bool bounds(std::uint32_t id, glm::vec3& origin, float& radius) const override {
        origin = world.spawns.at(id).position;
        radius = 20; // long weapon reach should not cause false positives
        return true;
    }
    bool drawn(std::uint32_t id, Drawn& out) const override {
        out.mesh = &mesh;
        return id == 1;
    }
    const assets::CharacterModel* drawn_model(std::uint32_t) const override { return &model; }
    bool drawn_transform(std::uint32_t id, glm::mat4& result) const override {
        const auto& s = world.spawns.at(id);
        const float scale = s.mount_id ? seat_scale : s.heights.model_scale;
        result = glm::scale(glm::translate(glm::mat4(1), s.position), glm::vec3(scale));
        return true;
    }
    bool drawn_bone(std::uint32_t, int, glm::mat4& result) const override {
        result = hand;
        return true;
    }
    render::ActorModelQueue::Choice choose_model(const game::Spawn&) const override { return {}; }
    Model ready_model(const game::Spawn&) const override { return {}; }
    bool name_position(std::uint32_t, glm::vec3&) const override { return false; }
    bool rider_top(std::uint32_t, glm::vec3&) const override { return false; }
    bool bone(std::uint32_t, int, glm::mat4&) const override { return false; }
    bool playing(std::uint32_t, std::string_view, float&) const override { return false; }
    bool clip(std::uint32_t, const assets::AnimationClip*&, float&, bool&, float&,
              std::optional<assets::SequenceBlend>&) const override { return false; }
};

} // namespace

TEST_CASE("camera obstruction: only the obstructing hand and its glow fade after opting in") {
    Scene s;
    using Slot = assets::AttachmentSlot;
    s.mesh.attachments[0] = {Slot::Secondary, 0, {-0.2f,-1,-1}, {0.2f,1,1}};
    s.mesh.attachments[1] = {Slot::Primary, 1, {-1,4,0}, {1,6,2}};
    s.mesh.attachments[2] = {Slot::Head, 2, {3.6f,-0.4f,0}, {4.4f,0.4f,1}};
    s.hand = glm::translate(glm::mat4(1), glm::vec3(-4,0,5));
    CHECK(s.step(1) == render::CameraFade{});
    s.settings.equipment = true;
    const auto fade = s.step(1, 0.15f);
    CHECK(fade.body == 1);
    CHECK(fade.primary == 1);
    CHECK(fade.head == 1);
    CHECK(fade.secondary == doctest::Approx(0.15));
    CHECK(fade.effect(false, 11, true) == fade.opacity(Slot::Secondary));
    CHECK(fade.effect(false, 11, false) == 1);
    s.hand = glm::translate(glm::mat4(1), glm::vec3(-6,0,5));
    CHECK(s.step(1).head == doctest::Approx(0.15));
    s.hand = glm::translate(glm::mat4(1), glm::vec3(-4,-5,5));
    CHECK(s.step(1).primary == doctest::Approx(0.15));
    s.settings.equipment = false;
    CHECK(s.step(1) == render::CameraFade{});
}

TEST_CASE("camera obstruction: close lens, smooth reversal, camera changes and reused spawn ids") {
    Scene s;
    s.sight.camera.x = -2;
    CHECK(s.step(1, 0.075f).body == doctest::Approx(0.6));
    CHECK(s.step(1, 0.075f).body == doctest::Approx(0.2));
    s.sight.camera.x = -12;
    CHECK(s.step(1, 0.15f).body == doctest::Approx(0.6));
    s.sight.camera.x = -2;
    CHECK(s.step(1, 0.0375f).body == doctest::Approx(0.4));
    ++s.world.spawns.at(1).incarnation;
    CHECK(s.step(1, 0.0375f).body == doctest::Approx(0.8));
    s.sight.first_person = true;
    CHECK(s.step(1, 0).body == 1);
    s.sight.first_person = false;
    s.settings.minimum = 40;
    CHECK(s.step(1).body == doctest::Approx(0.45));
    s.settings.enabled = false;
    CHECK(s.step(1, 0).body == 1);
    s.settings.enabled = true;
    s.world.view_id = 2;
    CHECK(s.step(1).body == 1);
}

TEST_CASE("camera obstruction: mounts stay solid even if the server supplies a pet owner") {
    Scene s;
    s.settings.allies = s.settings.pets = true;
    auto& mount = s.add(2);
    mount.is_npc = true;
    mount.rider_id = mount.pet_owner_id = 1;
    s.world.spawns.at(1).mount_id = 2;
    CHECK(s.step(2).body == 1);
    auto& rider = s.add(3);
    rider.name = "Brom";
    s.group.add("Brom", 50, false, {});
    rider.mount_id = 4;
    auto& horse = s.add(4);
    horse.is_npc = true;
    horse.rider_id = horse.pet_owner_id = rider.id;
    rider.position.y = 2;
    CHECK(s.step(3).body == 1);
    s.seat_scale = 2.5f;
    CHECK(s.step(3).body == doctest::Approx(0.25));
    CHECK(s.step(4).body == 1);
    horse.rider_id = 0;
    horse.name = "Brom`s_Mount";
    CHECK(s.step(4).body == 1);
    horse.name = "Steed";
    horse.race = 216;
    CHECK(s.step(4).body == 1);
    s.sight.first_person = true;
    s.sight.camera = s.sight.eye;
    mount.position = {2, 0, 3};
    CHECK(s.step(2).body == 1);
}

TEST_CASE("camera obstruction: an ally must be between the lens and the player") {
    Scene s;
    auto& ally = s.add(2);
    ally.name = "Brom";
    s.group.add("Brom", 50, false, {});
    s.settings.allies = true;
    CHECK(s.step(2).body == doctest::Approx(0.25));
    ally.position.y = 4;
    CHECK(s.step(2, 0.15f).body == doctest::Approx(0.625));
    CHECK(s.step(2, 0.15f).body == doctest::Approx(1));
    ally.position = {2, 0, 3};
    CHECK(s.step(2).body == 1);
    s.sight.first_person = true;
    s.sight.camera = s.sight.eye;
    CHECK(s.step(2).body == doctest::Approx(0.25));
    ally.position.x = 12;
    CHECK(s.step(2).body == 1);
}

TEST_CASE("camera obstruction: only opted-in group and raid members and known companions, targets stay solid") {
    Scene s;
    auto& ally = s.add(2);
    ally.name = "Brom";
    s.group.add("Brom", 50, false, {});
    s.group.active = true;
    auto& pet = s.add(3);
    pet.is_npc = true;
    pet.pet_owner_id = 2;
    CHECK(s.step(2).body == 1);
    s.settings.allies = true;
    CHECK(s.step(2).body == doctest::Approx(0.25));
    CHECK(s.step(3).body == 1);
    s.settings.pets = true;
    CHECK(s.step(3).body == doctest::Approx(0.25));
    s.world.target_id = 2;
    CHECK(s.step(2, 0).body == 1);
    s.world.target_id = 0;
    s.sight.opponent = 2;
    CHECK(s.step(2).body == 1);
    CHECK(s.step(3).body == 1);
    s.sight.opponent = 0;
    s.group.active = false;
    CHECK(s.step(2).body == 1);
    CHECK(s.step(3).body == 1);
    s.raid.active = true;
    s.raid.members.emplace_back().name = "Brom";
    CHECK(s.step(2).body == doctest::Approx(0.25));
    ally.pvp = 1;
    CHECK(s.step(2).body == 1);
    ally.pvp = 0;
    ally.is_npc = true; // same name as an ally
    CHECK(s.step(2).body == 1);
    CHECK(s.step(3).body == 1);
    pet.pet_owner_id = 1;
    CHECK(s.step(3).body == doctest::Approx(0.25));
    pet.pet_owner_id = 0;
    pet.name = "Healer";
    pet.mercenary = true;
    s.group.add("Healer", 50, true, "Brom");
    s.group.active = true;
    CHECK(s.step(3).body == doctest::Approx(0.25));
    s.sight.pvp = true;
    CHECK(s.step(3).body == 1);
    s.sight.pvp = false;
    pet.is_corpse = true;
    CHECK(s.step(3).body == 1);
}
