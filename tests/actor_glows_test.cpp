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
    mesh.glows.push_back({1, glm::translate(glm::mat4(1.0f), glm::vec3(1, 0, 0)), "glow.m2", 1.0f});
    mesh.glows.push_back({1, glm::mat4(1.0f), "missing.m2", 1.0f}); // gives no effect: never asked again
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
    own_parts.glows.push_back({1, glm::mat4(1.0f), "glow.m2", 1.0f, true});
    actors[0].mesh = &own_parts;
    glows.update(0.1f, actors, bones);
    CHECK(g_made == 3);
    CHECK(g_own);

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
