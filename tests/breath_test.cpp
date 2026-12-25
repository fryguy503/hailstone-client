#include <doctest/doctest.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "app/actor_emitters.h"
#include "assets/spell_effects.h"
#include "game/breath.h"

using namespace hailstone;

namespace {

std::vector<std::uint32_t> step(game::Breathing& b, float dt, bool cold, const std::vector<game::Breather>& near) {
    std::vector<std::uint32_t> ids;
    for (const auto& breath : b.step(dt, cold, near)) ids.push_back(breath.id);
    return ids;
}

// How many breaths each of `near` takes over `seconds`, in steps of `dt`.
std::vector<int> count(game::Breathing& b, float seconds, float dt, std::vector<game::Breather> near,
                       glm::vec3 velocity = glm::vec3(0.0f)) {
    std::vector<int> n(near.size(), 0);
    for (float t = 0.0f; t < seconds; t += dt) {
        for (auto& x : near) x.position += velocity * dt;
        for (const auto id : step(b, dt, true, near))
            for (std::size_t i = 0; i < near.size(); ++i)
                if (near[i].id == id) ++n[i];
    }
    return n;
}

assets::EmitterDefinition named(const char* name) {
    assets::EmitterDefinition d;
    d.name = name;
    d.texture = "smoke01.dds";
    d.width = 1.9f;
    d.width_end = 0.3f;
    d.max_opacity = 0.1f;
    d.duration = 5000.0f;
    d.lifetime = 2.0f;
    d.follow_attachment = 1;
    d.gravity = 0.6f;
    return d;
}

} // namespace

TEST_CASE("breath: who breathes") {
    CHECK(game::breathes(1));  // humanoid
    CHECK(game::breathes(21)); // animal
    CHECK(game::breathes(26)); // dragon
    CHECK_FALSE(game::breathes(0));  // object
    CHECK_FALSE(game::breathes(3));  // undead
    CHECK_FALSE(game::breathes(5));  // construct
    CHECK_FALSE(game::breathes(24)); // elemental
    CHECK_FALSE(game::breathes(100));
    CHECK(game::breathing_now(1, false, 100));  // standing
    CHECK(game::breathing_now(1, false, 110));  // sitting
    CHECK_FALSE(game::breathing_now(1, false, 115)); // feigning death
    CHECK_FALSE(game::breathing_now(1, true, 100));  // a corpse
    CHECK_FALSE(game::breathing_now(3, false, 100)); // undead
}

TEST_CASE("breath: the cold zones breathe in any weather") {
    for (const char* z : {"everfrost", "permafrost", "iceclad", "eastwastes", "greatdivide", "westwastes", "cobaltscar",
                          "kael", "frozenshadow", "velketor", "crystal", "icefall", "valdeholm", "frostcrypt",
                          "eastwastestwo", "greatdividetwo", "kaeltwo", "frozenshadowtwo", "velketortwo",
                          "crystaltwoa", "crystaltwob"})
        CHECK(game::cold_zone(z));
    CHECK(game::cold_zone("EverFrost")); // any case
    CHECK_FALSE(game::cold_zone(""));
    CHECK_FALSE(game::cold_zone("qeynos"));
    CHECK_FALSE(game::cold_zone("skyshrine"));
    CHECK_FALSE(game::cold_zone("kaelt")); // whole names only
}

TEST_CASE("breath: the puff is the actor file's mist made into a short burst") {
    const std::vector<assets::EmitterDefinition> defs{assets::EmitterDefinition{}, named("cool_ice02"),
                                                      named("other"), named("cool_ice10")};
    const auto mist = game::find_breath_mist(defs);
    REQUIRE(mist);
    CHECK(*mist == 3); // cool_ice10 before cool_ice02
    CHECK(game::find_breath_mist(std::vector<assets::EmitterDefinition>(defs.begin(), defs.begin() + 3)) == 1u);
    CHECK_FALSE(game::find_breath_mist(std::vector<assets::EmitterDefinition>{named("other")}));

    const auto d = game::breath_definition(defs[3]);
    CHECK(d.texture == "smoke01.dds");
    CHECK(d.duration < 0.0f); // forced: the caller's duration does not stretch it
    CHECK(d.duration > -1.0f);
    CHECK(d.lifetime < 2.0f);
    CHECK(d.follow_attachment == 0); // left in the air
    CHECK(d.gravity < 0.0f);         // rises
    CHECK(d.max_opacity >= 0.1f);
    CHECK(d.width < 1.9f);
}

TEST_CASE("breath: a classic human breathes from below its mouth point") {
    CHECK(game::breath_mouth_drop("HUMHEAD_POINT_TRACK", false) < 0.0f);
    CHECK(game::breath_mouth_drop("HUFHEAD_POINT_TRACK", false) < 0.0f);
    CHECK(game::breath_mouth_drop("HUMHEAD_POINT_TRACK", true) == 0.0f); // the ini sets its own ZOffset
    CHECK(game::breath_mouth_drop("DWMHEAD_POINT_TRACK", false) == 0.0f);
    CHECK(game::breath_mouth_drop("HUMHEHEAD_TRACK", false) == 0.0f);    // Luclin: the mouth is HEHEAD's own
    CHECK(game::breath_mouth_drop("", false) == 0.0f);
}

TEST_CASE("breath: nothing breathes while it is not cold, and the rhythms are dropped") {
    game::Breathing b;
    const std::vector<game::Breather> near{{1, {}, 5.0f}, {2, {}, 10.0f}};
    step(b, 0.1f, true, near);
    CHECK(b.tracked() == 2);
    for (int i = 0; i < 100; ++i) CHECK(step(b, 0.1f, false, near).empty());
    CHECK(b.tracked() == 0);
}

TEST_CASE("breath: a calm breath every few seconds, each spawn out of step with the others") {
    game::Breathing b;
    std::vector<game::Breather> near;
    for (std::uint32_t id = 1; id <= 8; ++id) near.push_back({id, glm::vec3(static_cast<float>(id) * 3.0f, 0, 0), 5.0f});
    const auto n = count(b, 36.0f, 1.0f / 30.0f, near);
    for (const int x : n) {
        CHECK(x >= 6); // 36 s at 3 to 5 s a breath, and the first one's offset
        CHECK(x <= 13);
    }
    // They do not all start on the same frame.
    game::Breathing c;
    std::vector<std::uint32_t> first(near.size(), 0);
    for (std::uint32_t f = 1; f < 200; ++f)
        for (const auto id : step(c, 1.0f / 30.0f, true, near))
            if (!first[id - 1]) first[id - 1] = f;
    std::sort(first.begin(), first.end());
    CHECK(std::unique(first.begin(), first.end()) - first.begin() > 4);
}

TEST_CASE("breath: each breath has its own length and strength") {
    game::Breathing b;
    const std::vector<game::Breather> one{{11, {}, 5.0f}};
    std::vector<float> strengths, gaps;
    float t = 0.0f, last = -1.0f;
    for (int f = 0; f < 30 * 120; ++f, t += 1.0f / 30.0f)
        for (const auto& breath : b.step(1.0f / 30.0f, true, one)) {
            strengths.push_back(breath.strength);
            if (last >= 0.0f) gaps.push_back(t - last);
            last = t;
        }
    REQUIRE(gaps.size() > 20);
    for (const float s : strengths) {
        CHECK(s >= game::kBreathWeakest);
        CHECK(s <= game::kBreathStrongest);
    }
    const auto [weak, strong] = std::minmax_element(strengths.begin(), strengths.end());
    CHECK(*strong - *weak > 0.3f);
    const auto [short_gap, long_gap] = std::minmax_element(gaps.begin(), gaps.end());
    CHECK(*long_gap - *short_gap > 1.0f);
    for (const float g : gaps) {
        CHECK(g >= game::kBreathCalmMin - 0.05f);
        CHECK(g <= game::kBreathCalmMax + 0.05f);
    }
}

TEST_CASE("breath: a running spawn breathes quicker") {
    game::Breathing calm, running;
    const std::vector<game::Breather> one{{42, {}, 5.0f}};
    const int still = count(calm, 30.0f, 1.0f / 30.0f, one)[0];
    const int ran = count(running, 30.0f, 1.0f / 30.0f, one, glm::vec3(30.0f, 0.0f, 0.0f))[0];
    CHECK(ran > still + 1);
    // Never sooner than 2.5 s, running or not.
    game::Breathing b;
    float t = 0.0f, last = -1.0f;
    glm::vec3 at(0.0f);
    for (int f = 0; f < 30 * 60; ++f, t += 1.0f / 30.0f) {
        at.x += 1.0f; // 30 units a second
        for (const auto& breath : b.step(1.0f / 30.0f, true, std::vector<game::Breather>{{42, at, 5.0f}})) {
            (void)breath;
            if (last >= 0.0f) {
                CHECK(t - last >= game::kBreathHurriedMin - 0.05f);
                CHECK(t - last <= game::kBreathCalmMax + 0.05f);
            }
            last = t;
        }
    }
}

TEST_CASE("breath: only the nearest in range keep a rhythm") {
    game::Breathing b;
    std::vector<game::Breather> near;
    for (std::uint32_t id = 1; id <= 40; ++id) near.push_back({id, {}, static_cast<float>(id)});
    near.push_back({99, {}, game::kBreathRange + 1.0f});
    for (int i = 0; i < 400; ++i)
        for (const auto id : step(b, 1.0f / 30.0f, true, near)) {
            CHECK(id <= game::kMaxBreathers);
            CHECK(id != 99);
        }
    CHECK(b.tracked() == game::kMaxBreathers);
}

TEST_CASE("breath: a long frame breathes once") {
    game::Breathing b;
    const std::vector<game::Breather> one{{3, {}, 1.0f}};
    step(b, 0.0f, true, one);
    CHECK(step(b, 60.0f, true, one).size() == 1);
    CHECK(step(b, 0.01f, true, one).empty());
}

// ---------------------------------------------------------------- the puffs on the actor emitters (no GPU)

namespace {

constexpr std::uint32_t kDrawn = 7;
constexpr int kMouth = 9;

struct BreathRig {
    app::ActorEmitters emitters;
    explicit BreathRig(std::vector<assets::EmitterDefinition> defs) : emitters(std::move(defs)) {
        emitters.set_point_world([](std::uint32_t id, int point, glm::mat4& world) {
            if (id != kDrawn || point != kMouth) return false;
            world = glm::translate(glm::mat4(1.0f), glm::vec3(10, 20, 36));
            return true;
        });
    }
};

} // namespace

TEST_CASE("breath: a puff starts on the mouth point and ends on its own") {
    BreathRig rig({assets::EmitterDefinition{}, named("cool_ice10")});
    REQUIRE(rig.emitters.has_breath());
    CHECK_FALSE(rig.emitters.start_breath(kDrawn + 1)); // not drawn
    CHECK(rig.emitters.point_position(kDrawn, kMouth) == glm::vec3(10, 20, 36));
    CHECK_FALSE(rig.emitters.point_position(kDrawn, 2)); // no such point
    CHECK(rig.emitters.start_breath(kDrawn));
    CHECK(rig.emitters.puff_count() == 1);
    REQUIRE(rig.emitters.emitters() == 1);
    CHECK(rig.emitters.simulation().emitters()[0].origin == glm::vec3(10, 20, 36));
    CHECK(rig.emitters.effect_count() == 0); // the server's effects keep their own room
    const auto none = [](std::uint32_t, int, glm::mat4&) { return false; };
    for (int i = 0; i < 100; ++i) rig.emitters.update(0.05f, {}, none, {});
    CHECK(rig.emitters.emitters() == 0);
    rig.emitters.prune_effects([](std::uint32_t) { return true; });
    CHECK(rig.emitters.puff_count() == 0);
}

TEST_CASE("breath: the puff starts where the breath mouth says") {
    BreathRig rig({assets::EmitterDefinition{}, named("cool_ice10")});
    CHECK(rig.emitters.point_position(kDrawn, app::ActorEmitters::kBreathPoint) == glm::vec3(10, 20, 36)); // unset: the mouth
    rig.emitters.set_breath_mouth([](std::uint32_t id, glm::mat4& world) {
        if (id != kDrawn) return false;
        world = glm::translate(glm::mat4(1.0f), glm::vec3(10, 20, 35.5f));
        return true;
    });
    CHECK(rig.emitters.point_position(kDrawn, app::ActorEmitters::kBreathPoint) == glm::vec3(10, 20, 35.5f));
    CHECK(rig.emitters.point_position(kDrawn, kMouth) == glm::vec3(10, 20, 36)); // the spell point is unchanged
    CHECK(rig.emitters.start_breath(kDrawn));
    REQUIRE(rig.emitters.emitters() == 1);
    CHECK(rig.emitters.simulation().emitters()[0].origin == glm::vec3(10, 20, 35.5f));
}

TEST_CASE("breath: a stronger breath makes a denser, more opaque puff") {
    BreathRig rig({assets::EmitterDefinition{}, named("cool_ice10")});
    CHECK(rig.emitters.start_breath(kDrawn, 0.5f));
    CHECK(rig.emitters.start_breath(kDrawn, 1.3f));
    REQUIRE(rig.emitters.emitters() == 2);
    const auto& e = rig.emitters.simulation().emitters();
    CHECK(e[0].opacity < e[1].opacity);
    CHECK(e[0].density < e[1].density);
    CHECK_FALSE(rig.emitters.start_breath(kDrawn, 0.0f)); // nothing to breathe
}

TEST_CASE("breath: no mist in the file, no puff; a spawn gone takes its puffs") {
    BreathRig bare({assets::EmitterDefinition{}, named("other")});
    CHECK_FALSE(bare.emitters.has_breath());
    CHECK_FALSE(bare.emitters.start_breath(kDrawn));

    BreathRig rig({assets::EmitterDefinition{}, named("cool_ice02")});
    for (std::size_t i = 0; i < app::ActorEmitters::kMaxPuffs + 5; ++i) CHECK(rig.emitters.start_breath(kDrawn));
    CHECK(rig.emitters.puff_count() == app::ActorEmitters::kMaxPuffs);
    rig.emitters.prune_effects([](std::uint32_t) { return false; });
    CHECK(rig.emitters.puff_count() == 0);
    CHECK(rig.emitters.emitters() == 0);
}
