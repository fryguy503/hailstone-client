#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "app/actor_glows.h"
#include "assets/character.h"
#include "game/effect_hooks.h"

using namespace hailstone;

namespace {

// A stand-in effect: one quad where it is placed, its age kept; how many were made and the last place given.
int g_made = 0;
glm::vec3 g_placed{0.0f};
bool g_own = false; // the last effect asked for: an item's own model's parts
bool g_viewed = false; // given the camera before an update

class GlowRun final : public game::EffectRun {
public:
    void set_view(const glm::mat4&) override { g_viewed = true; }
    bool update(float dt, const glm::mat4& world) override {
        age_ += dt;
        at_ = glm::vec3(world[3]);
        g_placed = at_;
        return true;
    }
    void layers(std::vector<game::EffectLayer>& out) const override {
        game::EffectLayer& l = out.emplace_back();
        l.texture = "glow.blp";
        game::EffectQuad q;
        q.position = at_;
        l.quads.push_back(q);
    }

private:
    float age_ = 0.0f;
    glm::vec3 at_{0.0f};
};

// A stand-in for a spawn's own model's effect: the pose it was given last, and a quad at the bone it hangs from.
struct SpawnPoseSeen {
    std::size_t sequence = 0;
    std::uint32_t time = 0;
    float scale = 0.0f;
    glm::vec3 bone_at{0.0f};
    int poses = 0;
    float blend = 0.0f; // the weight of the sequence it blends out of
} g_spawn;

class SpawnRun final : public game::EffectRun {
public:
    void set_spawn_pose(const SpawnBone& bone, std::size_t sequence, std::uint32_t time,
                        const assets::SequenceBlend* from, float scale) override {
        glm::mat4 w(1.0f);
        posed_ = bone(3, w);
        g_spawn = {sequence, time, scale, glm::vec3(w[3]), g_spawn.poses + 1, from ? from->weight : 0.0f};
    }
    bool update(float, const glm::mat4&) override { return true; }
    void layers(std::vector<game::EffectLayer>& out) const override {
        if (!posed_) return;
        game::EffectLayer& l = out.emplace_back();
        l.texture = "flame.blp";
        game::EffectQuad q;
        q.position = g_spawn.bone_at;
        l.quads.push_back(q);
    }

private:
    bool posed_ = false;
};

std::unique_ptr<game::EffectRun> spawn_model(std::string_view model, float scale) {
    if (model != "Creature\\Fire\\Fire.m2" || scale != 3.0f) return nullptr;
    return std::make_unique<SpawnRun>();
}

bool no_stage(const game::SpellStageRequest&, std::vector<game::StageEffect>&, bool&) { return false; }
std::unique_ptr<game::EffectRun> glow_model(std::string_view model, float, bool own) {
    if (model != "glow.m2") return nullptr;
    ++g_made;
    g_own = own;
    return std::make_unique<GlowRun>();
}

} // namespace

TEST_CASE("held items' glows: started on the actor's hand, placed each frame, hidden out of view, stopped when gone "
          "or dressed again") {
    const std::size_t before = game::effect_source_count();
    REQUIRE(game::register_effect_source(game::EffectSource{no_stage, nullptr, glow_model}));
    g_made = 0;

    assets::CharacterMesh mesh;
    mesh.glows.push_back({1, glm::translate(glm::mat4(1.0f), glm::vec3(1, 0, 0)), 0, "glow.m2", 1.0f});
    mesh.glows.push_back({1, glm::mat4(1.0f), 0, "missing.m2", 1.0f}); // gives no effect: never asked again
    assets::CharacterMesh bare;
    std::vector<app::ActorEmitters::Actor> actors{{5, &mesh}, {6, &bare}};
    app::ActorEmitters::BoneWorld bones = [](std::uint32_t id, int bone, glm::mat4& w) {
        if (id != 5 || bone != 1) return false;
        w = glm::translate(glm::mat4(1.0f), glm::vec3(10, 0, 0));
        return true;
    };

    app::ActorGlows glows;
    glows.update(0.1f, actors, bones);
    CHECK(g_made == 1);
    CHECK_FALSE(g_viewed); // no camera given yet
    glows.set_view(glm::mat4(1.0f));
    glows.update(0.1f, actors, bones);
    CHECK(g_viewed);
    CHECK(glows.running() == 1);
    CHECK(g_placed == glm::vec3(11, 0, 0)); // the bone, then the glow's place in the item's space
    REQUIRE(glows.simulation().emitters().size() == 1);
    CHECK(glows.simulation().emitters()[0].still);
    REQUIRE(glows.simulation().emitters()[0].particles.size() == 1);
    CHECK(glows.simulation().emitters()[0].particles[0].position == glm::vec3(11, 0, 0));

    // It follows the bone, and is made once.
    bones = [](std::uint32_t, int, glm::mat4& w) {
        w = glm::translate(glm::mat4(1.0f), glm::vec3(0, 20, 0));
        return true;
    };
    glows.update(0.1f, actors, bones);
    CHECK(g_made == 1);
    CHECK(g_placed == glm::vec3(1, 20, 0));

    // Out of view: nothing shows, and it keeps running.
    actors[0].in_view = false;
    glows.update(0.1f, actors, bones);
    CHECK(glows.simulation().emitters().empty());
    CHECK(glows.running() == 1);
    actors[0].in_view = true;
    glows.update(0.1f, actors, bones);
    CHECK(glows.simulation().emitters().size() == 1);
    CHECK(g_made == 1);

    // Dressed again (another mesh): its glows start afresh.
    const assets::CharacterMesh again = mesh; // a copy is another mesh (MeshSerial)
    actors[0].mesh = &again;
    glows.update(0.1f, actors, bones);
    CHECK(g_made == 2);
    CHECK(glows.simulation().emitters().size() == 1);

    // An item's own model's parts are asked for as such.
    assets::CharacterMesh own_parts;
    own_parts.glows.push_back({1, glm::mat4(1.0f), 0, "glow.m2", 1.0f, true});
    actors[0].mesh = &own_parts;
    glows.update(0.1f, actors, bones);
    CHECK(g_made == 3);
    CHECK(g_own);

    // Only the hand stays lit in first person, even on a mesh with a separate body glow.
    assets::CharacterMesh both;
    both.glows.push_back(own_parts.glows.front());
    both.glows.push_back(own_parts.glows.front());
    both.glows.back().held_item = 41;
    actors[0].mesh = &both;
    glows.update(0.1f, actors, bones);
    CHECK(glows.simulation().emitters().size() == 2);
    const int made = g_made;
    actors[0].hands_only = true;
    glows.update(0.1f, actors, bones);
    CHECK(glows.simulation().emitters().size() == 1);
    CHECK(g_made == made);
    actors[0].hands_only = false;
    glows.update(0.1f, actors, bones);
    CHECK(glows.simulation().emitters().size() == 2);
    ++actors[0].incarnation;
    glows.update(0.1f, actors, bones);
    CHECK(g_made == made + 2);
    // A redress moves the hand entry without changing the effect run or giving its key back to the pool.
    auto hand = both;
    hand.glows.erase(hand.glows.begin());
    actors[0].mesh = &hand;
    glows.update(0.1f, actors, bones);
    CHECK(g_made == made + 2);
    CHECK(glows.simulation().emitters().size() == 1);
    auto swapped = hand;
    swapped.glows[0].held_item = 42;
    actors[0].mesh = &swapped;
    glows.update(0.1f, actors, bones);
    CHECK(g_made == made + 3);
    CHECK(glows.simulation().emitters().size() == 1);
    actors[0].mesh = &own_parts;

    // Gone: stopped.
    glows.update(0.1f, std::span<const app::ActorEmitters::Actor>{}, bones);
    CHECK(glows.running() == 0);
    CHECK(glows.simulation().emitters().empty());

    glows.update(0.1f, actors, bones);
    CHECK(glows.running() == 1);
    glows.clear();
    CHECK(glows.running() == 0);
    CHECK(glows.simulation().emitters().empty());

    game::truncate_effect_sources_for_tests(before);
}

TEST_CASE("an M2 creature's own glow: on the spawn's bones, on the M2 sequence and time of the clip it plays") {
    const std::size_t before = game::effect_source_count();
    REQUIRE(game::register_effect_source(
        game::EffectSource{no_stage, nullptr, nullptr, nullptr, spawn_model}));
    g_spawn = {};

    assets::CharacterMesh mesh;
    assets::MeshGlow own;
    own.model = "Creature\\Fire\\Fire.m2";
    own.scale = 3.0f;
    own.spawn_bones = true;
    mesh.glows.push_back(own);
    std::vector<app::ActorEmitters::Actor> actors{{7, &mesh}};
    app::ActorEmitters::BoneWorld bones = [](std::uint32_t id, int bone, glm::mat4& w) {
        if (id != 7) return false;
        w = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<float>(bone), 0, 0));
        return true;
    };
    // A death clip of 3 s made of M2 sequence 10, played backwards here; 1 s in.
    assets::AnimationClip death;
    death.frame_ms = 33;
    death.duration_ms = 3000;
    death.source_sequence = 10;
    death.source_backwards = true;
    bool drawn = true;
    std::optional<assets::SequenceBlend> blending;
    app::ActorGlows::DrawnClip clip_of = [&](std::uint32_t id, const assets::AnimationClip*& clip, float& time,
                                             bool& loop, float& scale, std::optional<assets::SequenceBlend>& from) {
        if (id != 7 || !drawn) return false;
        clip = &death;
        time = 1.0f;
        loop = false;
        scale = 1.5f;
        from = blending;
        return true;
    };

    app::ActorGlows glows;
    glows.update(0.1f, actors, bones, clip_of);
    CHECK(glows.running() == 1);
    CHECK(g_spawn.poses == 1);
    CHECK(g_spawn.sequence == 10);
    CHECK(g_spawn.time == 2000); // backwards: 3000 - 1000
    CHECK(g_spawn.scale == 1.5f);
    CHECK(g_spawn.bone_at == glm::vec3(3, 0, 0)); // the spawn's bone 3, as drawn
    CHECK(g_spawn.blend == 0.0f);                  // not blending
    REQUIRE(glows.simulation().emitters().size() == 1);
    // Blending out of another sequence: its tracks are given it.
    blending = assets::SequenceBlend{4, 500, 0.25f};
    glows.update(0.1f, actors, bones, clip_of);
    CHECK(g_spawn.blend == 0.25f);
    blending.reset();
    glows.update(0.1f, actors, bones, clip_of);
    CHECK(g_spawn.blend == 0.0f);

    // A clip of no M2 sequence, or none drawn: it shows nothing and is not posed.
    drawn = false;
    glows.update(0.1f, actors, bones, clip_of);
    CHECK(g_spawn.poses == 3);
    CHECK(glows.simulation().emitters().empty());
    drawn = true;
    death.source_sequence = -1;
    glows.update(0.1f, actors, bones, clip_of);
    CHECK(g_spawn.poses == 3);
    // Without a clip to ask: the same.
    death.source_sequence = 10;
    glows.update(0.1f, actors, bones);
    CHECK(g_spawn.poses == 3);
    glows.update(0.1f, actors, bones, clip_of);
    CHECK(g_spawn.poses == 4);

    glows.clear();
    game::truncate_effect_sources_for_tests(before);
}
