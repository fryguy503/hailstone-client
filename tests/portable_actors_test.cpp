#include <doctest/doctest.h>

#include <array>
#include <cstring>
#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

#include "assets/character.h"
#include "game/world_state.h"
#include "game_files.h"
#include "pfs_fixtures.h"
#include "render/actor_draw.h"
#include "render/portable_actors.h"
#include "render/renderer.h"
#include "wld_fixtures.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

// A one-bone actor with an animated material. The absent bitmaps exercise the white fallback.
std::shared_ptr<const assets::CharacterLibrary> library() {
    using namespace test::wld_fixtures;
    WldBuilder b;
    auto a = b.add(kBitmapName, b.str("A_SPRITE"), bitmap_name("a.bmp"));
    auto z = b.add(kBitmapName, b.str("Z_SPRITE"), bitmap_name("z.bmp"));
    ByteWriter info;
    info.le(std::uint32_t{0x18});
    info.le(std::uint32_t{2});
    info.le(std::uint32_t{150});
    info.le(a);
    info.le(z);
    auto bitmap = b.add(kBitmapInfo, b.str("A_SPRITEINFO"), info);
    ByteWriter sprite;
    sprite.le(bitmap);
    sprite.le(std::uint32_t{0});
    auto ref = b.add(kSimpleSprite, 0, sprite);
    auto mat = b.add(kMaterialDef, b.str("A_MDF"), material(kOpaqueRenderMethod, ref));
    auto list = b.add(kMaterialPalette, b.str("A_MP"), refs({mat, mat, mat}));
    auto m = b.add(kMeshDef, b.str("HUM_DMSPRITEDEF"), mesh(list, false));
    ByteWriter mesh_ref;
    mesh_ref.le(m);
    mesh_ref.le(std::uint32_t{0});
    auto mesh_id = b.add(kMeshRef, 0, mesh_ref);
    ByteWriter actor;
    actor.zeros(12);
    actor.le(std::uint32_t{1});
    actor.le(std::uint32_t{0});
    actor.le(mesh_id);
    b.add(kActorDef, b.str("HUM_ACTORDEF"), actor);
    auto bytes = test::pfs_fixtures::make_pfs({{"global_chr.wld", b.build()}});
    auto archive = std::make_shared<assets::CharacterArchive>();
    archive->archive = std::make_shared<assets::PfsArchive>(
        assets::PfsArchive::from_memory(std::move(bytes), "global_chr.s3d"));
    archive->wlds.push_back(assets::wld::WldFile::parse(*archive->archive->read("global_chr.wld"), "global_chr.wld"));
    return std::make_shared<assets::CharacterLibrary>(
        std::vector<std::shared_ptr<const assets::CharacterArchive>>{archive});
}

struct Trace {
    std::uint64_t next = 1;
    int buffers = 0, textures = 0;
    std::vector<rhi::Vertex> vertices;

    static rhi::Device* create(const rhi::DeviceOptions& options, rhi::Error&) {
        return new rhi::Device{
            options.sdl_window,
            [](void* p, rhi::BufferKind kind, const void* data, std::uint64_t bytes, rhi::Error&) {
                auto& t = *static_cast<Trace*>(p);
                if (kind == rhi::BufferKind::Vertex) {
                    t.vertices.resize(static_cast<std::size_t>(bytes / sizeof(rhi::Vertex)));
                    std::memcpy(t.vertices.data(), data, static_cast<std::size_t>(bytes));
                }
                ++t.buffers;
                return rhi::Buffer{t.next++};
            },
            [](void* p, std::uint32_t, std::uint32_t, const std::uint8_t*, rhi::Error&) {
                auto& t = *static_cast<Trace*>(p);
                ++t.textures;
                return rhi::Texture{t.next++};
            },
            [](void* p, rhi::Buffer) { --static_cast<Trace*>(p)->buffers; },
            [](void* p, rhi::Texture) { --static_cast<Trace*>(p)->textures; },
            [](void*, const rhi::Frame&, rhi::Error&) { return rhi::Status::Ok; }
        };
    }

    Renderer renderer() {
        const rhi::Backend backend{rhi::kAbi, sizeof(rhi::Backend), "actor", create,
                                   [](rhi::Device* device) { delete device; }, rhi::Surface::Native};
        rhi::DeviceOptions options{};
        options.sdl_window = this;
        return Renderer(RendererModule::builtin(backend, "actor"), options);
    }
};

void human(game::WorldState& world, std::uint32_t id) {
    auto& spawn = world.spawns[id];
    spawn.id = id;
    spawn.race = 1;
    spawn.heights.model_scale = 1;
    spawn.stand_state = 100;
}

} // namespace

TEST_CASE("Portable actor jobs share a dressed mesh and retire resources on despawn") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    human(*world, 2);
    std::vector<rhi::Draw> draws;
    PortableActors actors(renderer, library());
    auto frame = [&](double seconds, std::uint32_t hidden = 0) {
        draws.clear();
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, hidden, seconds);
    };
    frame(0);
    CHECK_FALSE(actors.ready());
    CHECK(draws.empty());
    actors.wait_idle();
    frame(0); // The model is available. Dressing runs separately.
    CHECK_FALSE(actors.ready());
    actors.wait_idle();
    frame(0);
    REQUIRE(actors.ready());
    REQUIRE(actors.instances() == 2);
    REQUIRE_FALSE(draws.empty());
    CHECK(trace.buffers == 2); // One shared index buffer, one skinned vertex buffer.
    CHECK(trace.textures == 2);
    CHECK(draws.front().vertices.id == draws.back().vertices.id);
    CHECK(draws.front().indices.id == draws.back().indices.id);
    CHECK(draws.front().vertex_offset != draws.back().vertex_offset);
    const auto texture = draws.front().texture;
    const auto indices = draws.front().indices;
    const auto vertex = trace.vertices.front();
    const float clear[4]{};
    CHECK(renderer.present(16, 16, draws, clear));

    auto& first = world->spawns.at(1);
    first.display_valid = true;
    first.display_position.x = 2;
    const std::unordered_set<std::uint32_t> invisible{2};
    actors.set_hidden_spawns(&invisible);
    frame(0.2);
    REQUIRE(actors.instances() == 1);
    REQUIRE_FALSE(draws.empty());
    CHECK(draws.front().indices.id == indices.id);
    CHECK(draws.front().texture.id != texture.id);
    CHECK(trace.vertices.front().x == doctest::Approx(vertex.x + 2));
    CHECK(trace.buffers == 2);
    CHECK(actors.drawn_model(2) == nullptr);
    SpawnPose pose;
    REQUIRE(actors.spawn_pose(1, pose));
    REQUIRE_FALSE(pose.triangles.empty());
    std::vector<glm::vec3> triangles;
    REQUIRE(actors.spawn_local_triangles(1, triangles));
    REQUIRE(pose.triangles.size() == triangles.size());
    CHECK(pose.triangles.front().x == doctest::Approx(triangles.front().x + 2));

    actors.set_hidden_spawns(nullptr);
    first.display_position.x = 10000;
    frame(0.3, 2);
    CHECK(actors.instances() == 0);
    CHECK(draws.empty());
    CHECK(trace.buffers == 1); // Offscreen keeps its geometry.
    glm::vec3 center{};
    float radius = 0;
    REQUIRE(actors.spawn_bounds(1, center, radius));
    CHECK(center.x == doctest::Approx(10000));
    CHECK(radius > 0);
    actors.set_actor_clip(100);
    frame(0.35, 2);
    CHECK_FALSE(actors.spawn_bounds(1, center, radius));
    CHECK_FALSE(actors.spawn_local_triangles(1, triangles));
    world->spawns.clear();
    frame(0.4);
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
    CHECK_FALSE(renderer.has_texture(texture));
}

TEST_CASE("Portable model tools pose explicit meshes synchronously and share their uploads") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    {
        PortableActors actors(renderer, library());
        const auto model = actors.inspect(world->spawns.at(1)).model;
        REQUIRE(model);
        const auto mesh = model->default_mesh();
        ActorDraw first;
        first.model = model.get();
        first.mesh = &mesh;
        first.clip = &model->first_clip({"P01", "O01"});
        std::array<ActorDraw, 3> subjects{first, first, {}};
        subjects[1].attached = true;
        subjects[1].parent[3].x = 3.0f;
        subjects[1].alpha = 0.5f;
        std::vector<rhi::Draw> draws;
        actors.append_models(draws, glm::mat4(1), subjects, 0, true);
        REQUIRE(actors.instances() == 2);
        REQUIRE(draws.size() >= 2);
        CHECK(draws.front().light[15] == 4.0f);
        CHECK(draws.front().indices.id == draws.back().indices.id);
        CHECK(draws.front().blend == rhi::Blend::Opaque);
        CHECK(draws.back().blend == rhi::Blend::Alpha);
        const auto offset = static_cast<std::size_t>(draws.back().vertex_offset);
        REQUIRE(offset > 0);
        REQUIRE(offset < trace.vertices.size());
        CHECK(trace.vertices[offset].x == doctest::Approx(trace.vertices.front().x + 3.0f));
        CHECK(trace.vertices[offset].a == 128);
        CHECK(trace.buffers == 2);
        CHECK(trace.textures == 2);
        const auto indices = draws.front().indices.id;
        const auto texture = draws.front().texture.id;
        const float clear[4]{};
        REQUIRE(renderer.present(16, 16, draws, clear));
        subjects[1].mesh = nullptr;
        draws.clear();
        actors.append_models(draws, glm::mat4(1), subjects, 0.2, false);
        REQUIRE(actors.instances() == 2);
        REQUIRE(draws.size() >= 2);
        CHECK(draws.front().indices.id == indices);
        CHECK(draws.front().texture.id != texture);
        CHECK(draws.front().light[15] == 0.0f);
        CHECK(trace.textures == 2);
        CHECK(trace.buffers == 3);
        REQUIRE(renderer.present(16, 16, draws, clear));
    }
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}

TEST_CASE("Portable actor jobs ignore cancelled spawns and settle missing models") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 5);
    std::vector<rhi::Draw> draws;
    PortableActors actors(renderer, std::make_shared<assets::CharacterLibrary>());
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
    CHECK_FALSE(actors.ready());
    actors.wait_idle();
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 5, 0);
    CHECK(actors.ready());
    world->spawns.at(5).incarnation++;
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
    actors.wait_idle();
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
    CHECK(actors.ready());
    CHECK(draws.empty());
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}

TEST_CASE("Portable actors animate a dressed game character" * doctest::skip(!test::game_dir())) {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 7);
    auto& s = world->spawns.at(7);
    s.velocity.x = 0.3f;
    s.speed_run = 0.3f;
    s.walk_speed = 0.2f;
    s.run_speed = 0.5f;
    assets::CharacterArchiveCache cache(true);
    {
        PortableActors actors(renderer, cache.library_for_zone(*test::game_dir(), "qeynos2"));
        const auto choice = actors.inspect(s);
        REQUIRE(choice.model);
        CHECK_FALSE(choice.human_fallback);
        std::vector<rhi::Draw> draws;
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
        actors.wait_idle();
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
        REQUIRE(actors.instances() == 1);
        REQUIRE_FALSE(draws.empty());
        const auto initial = trace.vertices;
        draws.clear();
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0.15);
        REQUIRE(initial.size() == trace.vertices.size());
        bool moved = false;
        for (std::size_t i = 0; i < initial.size(); ++i) {
            const auto& a = initial[i];
            const auto& b = trace.vertices[i];
            if (a.x != b.x || a.y != b.y || a.z != b.z) moved = true;
        }
        CHECK(moved);
    }
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}
