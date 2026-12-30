// The actors' effects under the renderer module (Direct3D 12): fed from the actors as drawn, drawn as draw lists.
#include <doctest/doctest.h>

#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "app/actor_emitters.h"
#include "app/actor_glows.h"
#include "app/drawn_actors.h"
#include "assets/character.h"
#include "core/byte_io.h"
#include "core/game_dir.h"
#include "game/effect_hooks.h"
#include "game/world_state.h"
#include "render/renderer.h"

using namespace hailstone;

namespace {

// Counts the renderer's live resources and keeps the last vertex upload.
struct Trace {
    int alive = 0;
    std::uint64_t next = 1;
    std::vector<render::rhi::Vertex> vertices;
    render::rhi::Device device{
        this,
        [](void* self, render::rhi::BufferKind kind, const void* data, std::uint64_t bytes, render::rhi::Error&) {
            auto& trace = *static_cast<Trace*>(self);
            if (kind == render::rhi::BufferKind::Vertex || kind == render::rhi::BufferKind::FrameVertex) {
                trace.vertices.resize(static_cast<std::size_t>(bytes / sizeof(render::rhi::Vertex)));
                std::memcpy(trace.vertices.data(), data, static_cast<std::size_t>(bytes));
            }
            ++trace.alive;
            return render::rhi::Buffer{trace.next++};
        },
        [](void* self, std::uint32_t, std::uint32_t, const std::uint8_t*, render::rhi::Error&) {
            ++static_cast<Trace*>(self)->alive;
            return render::rhi::Texture{static_cast<Trace*>(self)->next++};
        },
        [](void* self, render::rhi::Buffer) { --static_cast<Trace*>(self)->alive; },
        [](void* self, render::rhi::Texture) { --static_cast<Trace*>(self)->alive; },
        [](void*, const render::rhi::Frame&, render::rhi::Error&) { return render::rhi::Status::Ok; }};
    render::Renderer renderer() {
        constexpr render::rhi::Backend backend{
            render::rhi::kVersion, "test", "effects",
            [](const render::rhi::DeviceOptions& opts, render::rhi::Error&) {
                return &static_cast<Trace*>(opts.sdl_window)->device;
            },
            [](render::rhi::Device*) {}};
        return render::Renderer(backend, {.sdl_window = this});
    }
};

// A 4x4 truecolour TGA, white and opaque.
std::vector<std::byte> white_tga() {
    ByteWriter data;
    data.zeros(2);
    data.le<std::uint8_t>(2);
    data.zeros(9);
    data.le<std::uint16_t>(4);
    data.le<std::uint16_t>(4);
    data.le<std::uint8_t>(32);
    data.le<std::uint8_t>(8);
    for (int i = 0; i < 16 * 4; ++i) data.le<std::uint8_t>(255);
    return data.take();
}

// The camera at the origin looking down -z; what is a few units ahead shows.
glm::mat4 view_proj() {
    glm::mat4 vp(1.0f);
    vp[2][2] = -0.001f;
    return vp;
}
constexpr float kClear[4]{};

// Stands in for a renderer's actors: what each spawn was drawn with.
class FakeActors final : public app::DrawnActors {
public:
    std::unordered_map<std::uint32_t, Drawn> drawn_;
    bool drawn(std::uint32_t id, Drawn& out) const override {
        auto it = drawn_.find(id);
        if (it == drawn_.end()) return false;
        out = it->second;
        return out.mesh != nullptr;
    }
    render::ActorModelQueue::Choice choose_model(const game::Spawn&) const override { return {}; }
    Model ready_model(const game::Spawn&) const override { return nullptr; }
    const assets::CharacterModel* drawn_model(std::uint32_t) const override { return nullptr; }
    bool drawn_transform(std::uint32_t, glm::mat4&) const override { return false; }
    bool drawn_bone(std::uint32_t, int, glm::mat4&) const override { return false; }
    struct Place { glm::vec3 origin{0.0f}, name{0.0f}; float radius = 0.0f; };
    std::unordered_map<std::uint32_t, Place> places_; // the ones with bounds and a name's place
    bool name_position(std::uint32_t id, glm::vec3& position) const override {
        const auto it = places_.find(id);
        if (it != places_.end()) position = it->second.name;
        return it != places_.end();
    }
    bool rider_top(std::uint32_t, glm::vec3&) const override { return false; }
    bool bounds(std::uint32_t id, glm::vec3& center, float& radius) const override {
        const auto it = places_.find(id);
        if (it == places_.end()) return false;
        center = it->second.origin;
        radius = it->second.radius;
        return true;
    }
    bool bone(std::uint32_t, int, glm::mat4& world) const override {
        world = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, -4));
        return true;
    }
    bool playing(std::uint32_t, std::string_view, float&) const override { return false; }
    bool clip(std::uint32_t, const assets::AnimationClip*&, float&, bool&, float&,
              std::optional<assets::SequenceBlend>&) const override {
        return false;
    }
};

// A glow that shows one quad where its bone is.
class QuadRun final : public game::EffectRun {
public:
    bool update(float, const glm::mat4& world) override {
        at_ = glm::vec3(world[3]);
        return true;
    }
    void layers(std::vector<game::EffectLayer>& out) const override {
        auto& l = out.emplace_back();
        l.texture = "glow.tga";
        game::EffectQuad q;
        q.position = at_;
        l.quads.push_back(q);
    }

private:
    glm::vec3 at_{0.0f};
};

bool no_stage(const game::SpellStageRequest&, std::vector<game::StageEffect>&, bool&) { return false; }
std::optional<std::vector<std::byte>> glow_texture(std::string_view name) {
    if (name != "glow.tga") return std::nullopt;
    return white_tga();
}
std::unique_ptr<game::EffectRun> glow_model(std::string_view model, float, bool) {
    if (model != "fire.m2") return nullptr;
    return std::make_unique<QuadRun>();
}

} // namespace

TEST_CASE("the actors' effects are fed from the actors as drawn: emitters, glows, the hands and the view") {
    assets::CharacterMesh lit, glowing, both, bare;
    lit.emitters.emplace_back();
    glowing.glows.push_back({1, glm::mat4(1.0f), 0, "fire.m2", 1.0f});
    both.emitters.emplace_back();
    both.glows = glowing.glows;
    game::WorldState world;
    for (std::uint32_t id : {1u, 2u, 3u, 4u, 5u, 6u}) {
        world.spawns[id].id = id;
        world.spawns[id].incarnation = id * 10;
    }
    world.spawns[3].particle_radius = 7.0f;
    FakeActors actors;
    actors.drawn_[1] = {&lit, true, 0.5f, false};
    actors.drawn_[2] = {&glowing, false, 1.0f, false};
    actors.drawn_[3] = {&both, false, 1.0f, false};
    actors.drawn_[4] = {&bare, false, 1.0f, false}; // nothing to show
    actors.drawn_[5] = {&both, false, 1.0f, true};  // first person's hands
    // 6: not drawn
    std::vector<app::ActorEmitters::Actor> emitters{{99}}, glows{{99}};
    auto in_view = [](std::uint32_t id) { return id != 3 && id != 5; };
    app::collect_effect_actors(world, actors, in_view, emitters, glows);

    std::unordered_map<std::uint32_t, app::ActorEmitters::Actor> e, g;
    for (const auto& a : emitters) e[a.id] = a;
    for (const auto& a : glows) g[a.id] = a;
    CHECK(emitters.size() == 3);
    CHECK(glows.size() == 3);
    REQUIRE(e.contains(1));
    CHECK_FALSE(g.contains(1));
    CHECK(e[1].mesh == &lit);
    CHECK(e[1].standing);
    CHECK(e[1].alpha == 0.5f);
    CHECK(e[1].in_view);
    CHECK(e[1].incarnation == 10);
    CHECK(g.contains(2));
    CHECK_FALSE(e.contains(2));
    REQUIRE(e.contains(3));
    REQUIRE(g.contains(3));
    CHECK_FALSE(e[3].in_view);
    CHECK(e[3].emitter_radius == 7.0f);
    REQUIRE(e.contains(5));
    CHECK(e[5].hands_only);
    CHECK(e[5].in_view); // the hands always count as in view
    CHECK_FALSE(e.contains(4));
    CHECK_FALSE(e.contains(6));

    // Without a view test, every one is in view.
    app::collect_effect_actors(world, actors, {}, emitters, glows);
    for (const auto& a : emitters) CHECK(a.in_view);
}

TEST_CASE("an item's glow is drawn by the renderer module, on the bone it hangs from") {
    const std::size_t before = game::effect_source_count();
    REQUIRE(game::register_effect_source(game::EffectSource{no_stage, glow_texture, glow_model}));
    GameDir game;
    Trace trace;
    {
        auto renderer = trace.renderer();
        assets::CharacterMesh mesh;
        mesh.glows.push_back({1, glm::mat4(1.0f), 41, "fire.m2", 1.0f});
        game::WorldState world;
        world.spawns[5].id = 5;
        FakeActors actors;
        actors.drawn_[5] = {&mesh, true, 1.0f, false};
        std::vector<app::ActorEmitters::Actor> emitters, glows;
        app::collect_effect_actors(world, actors, {}, emitters, glows);
        REQUIRE(glows.size() == 1);
        app::ActorEmitters::BoneWorld bones = [&](std::uint32_t id, int bone, glm::mat4& w) {
            return actors.bone(id, bone, w);
        };

        app::ActorGlows effects(renderer, game);
        std::vector<render::rhi::Draw> draws;
        effects.append(draws, view_proj(), glm::mat4(1.0f), true);
        CHECK(draws.empty()); // nothing running yet
        effects.update(0.1f, glows, bones);
        REQUIRE(effects.running() == 1);
        effects.request_textures();
        effects.append(draws, view_proj(), glm::mat4(1.0f), true);
        CHECK(draws.empty()); // its texture is still loading
        effects.wait_idle();
        effects.prepare();
        effects.append(draws, view_proj(), glm::mat4(1.0f), true);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].blend == render::rhi::Blend::Additive);
        REQUIRE(trace.vertices.size() == 4);
        CHECK(trace.vertices[0].z == doctest::Approx(-4.0f).epsilon(0.2));
        CHECK(renderer.present(16, 16, draws, kClear));

        // Camera fading changes what the glow draws, leaving it attached and running.
        glows[0].fade.primary = 0.15f;
        effects.update(0.1f, glows, bones);
        REQUIRE(effects.simulation().emitters().size() == 1);
        REQUIRE(effects.simulation().emitters()[0].particles.size() == 1);
        CHECK(effects.simulation().emitters()[0].particles[0].color.a == doctest::Approx(0.15f));

        // Gone: nothing is drawn.
        effects.update(0.1f, std::span<const app::ActorEmitters::Actor>{}, bones);
        draws.clear();
        effects.append(draws, view_proj(), glm::mat4(1.0f), true);
        CHECK(draws.empty());
    }
    CHECK(trace.alive == 0);
    game::truncate_effect_sources_for_tests(before);
}

TEST_CASE("a held item's particle cloud is drawn by the renderer module, its textures through the reader") {
    GameDir game;
    Trace trace;
    {
        auto renderer = trace.renderer();
        auto definition = std::make_shared<assets::EmitterDefinition>();
        definition->duration = -9999.0f;
        definition->follow_attachment = 1;
        definition->per_tick = 1;
        definition->ticks_per_second = 10.0f;
        definition->lifetime = 10.0f;
        definition->initial_count = 1;
        definition->scale2 = 1.0f;
        definition->max_opacity = 1.0f;
        definition->texture = "cloud.tga";
        assets::CharacterMesh mesh;
        assets::MeshEmitter cloud;
        cloud.bone = 2;
        cloud.model_code = "IT42";
        cloud.held_item = 42;
        cloud.secondary = true;
        cloud.cloud = definition;
        mesh.emitters.push_back(cloud);
        game::WorldState world;
        world.spawns[7].id = 7;
        FakeActors actors;
        actors.drawn_[7] = {&mesh, true, 1.0f, false};
        std::vector<app::ActorEmitters::Actor> emitters, glows;
        app::collect_effect_actors(world, actors, {}, emitters, glows);
        REQUIRE(emitters.size() == 1);
        emitters[0].fade.secondary = 0.2f;
        app::ActorEmitters::BoneWorld bones = [&](std::uint32_t id, int bone, glm::mat4& w) {
            return actors.bone(id, bone, w);
        };

        app::ActorEmitters effects(renderer, game); // no ActorEmittersNew.edd: the clouds alone
        int reads = 0;
        effects.set_texture_reader([&reads](const std::string& name) -> std::optional<std::vector<std::byte>> {
            ++reads;
            if (name != "cloud.tga") return std::nullopt;
            return white_tga();
        }, true);
        std::vector<render::rhi::Draw> draws;
        for (int i = 0; i < 3; ++i) {
            effects.update(0.1f, emitters, bones, glm::vec3(0.0f));
            effects.simulate_async(0.1f, bones);
            effects.prepare();
        }
        REQUIRE(effects.cloud_simulation().emitters().size() == 1);
        CHECK(effects.cloud_simulation().emitters()[0].held_alpha == doctest::Approx(0.2f));
        effects.update(0.1f, emitters, bones, glm::vec3(0.0f)); // asks the made renderer for the cloud's texture
        effects.wait_idle();
        effects.prepare();
        CHECK(reads == 1);
        REQUIRE(effects.texture_color("cloud.tga", true));
        effects.simulate_async(0.1f, bones);
        effects.append(draws, view_proj(), glm::mat4(1.0f), true);
        REQUIRE_FALSE(draws.empty());
        CHECK(renderer.present(16, 16, draws, kClear));

        // A new reader (another zone's library): the clouds' textures are read again through it.
        int again = 0;
        effects.set_texture_reader([&again](const std::string&) -> std::optional<std::vector<std::byte>> {
            ++again;
            return white_tga();
        }, true);
        CHECK_FALSE(effects.texture_color("cloud.tga", true));
        effects.prepare();
        effects.wait_idle();
        effects.prepare();
        CHECK(again == 1);
        CHECK(effects.texture_color("cloud.tga", true));
        draws.clear();
        effects.append(draws, view_proj(), glm::mat4(1.0f), true);
        CHECK_FALSE(draws.empty());
        CHECK(renderer.present(16, 16, draws, kClear));
    }
    CHECK(trace.alive == 0);
}

TEST_CASE("rain's characters: the drawn ones near the camera, as cylinders from the feet to the name") {
    game::WorldState world;
    FakeActors actors;
    const auto add = [&](std::uint32_t id, glm::vec3 at, float radius) {
        auto& spawn = world.spawns[id];
        spawn.id = id;
        spawn.position = at;
        spawn.size = 6.0f;
        actors.places_[id] = {at, at + glm::vec3(0, 0, 3), radius};
    };
    add(1, {10, 0, 3}, 3.0f);   // a person: a share of the height
    add(2, {20, 0, 3}, 10.0f);  // a long body: a share of its sphere
    add(3, {15, 0, 3}, 3.0f);   // the player's own, hidden
    add(4, {900, 0, 3}, 3.0f);  // far off
    world.spawns[5].id = 5;     // not drawn
    render::RainBodies bodies;
    app::collect_rain_bodies(world, actors, {0, 0, 5}, 3, bodies);
    REQUIRE(bodies.bodies().size() == 2);
    for (const auto& b : bodies.bodies()) {
        CHECK(b.top == doctest::Approx(6));
        CHECK(b.foot.z == doctest::Approx(0));
        CHECK(b.radius == doctest::Approx(b.foot.x < 15 ? 1.8f : 4.5f));
    }
    app::collect_rain_bodies({}, actors, {0, 0, 5}, 0, bodies); // each frame anew
    CHECK(bodies.bodies().empty());
}
