#pragma once

// The portable actors' tests' fixtures: a one-bone WLD character library, a renderer that counts its resources, and
// a human spawn.

#include <cstring>
#include <memory>
#include <vector>

#include "assets/character.h"
#include "game/world_state.h"
#include "pfs_fixtures.h"
#include "render/renderer.h"
#include "wld_fixtures.h"

namespace hailstone::test::portable_actor_fixtures {

using namespace hailstone::render;


// A one-bone actor with an animated material. The absent bitmaps exercise the white fallback.
inline std::shared_ptr<const assets::CharacterLibrary> library() {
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
        const rhi::Backend backend{rhi::kVersion, "test", "actor", create,
                                   [](rhi::Device* device) { delete device; }};
        rhi::DeviceOptions options{};
        options.sdl_window = this;
        return Renderer(backend, options);
    }
};

inline void human(game::WorldState& world, std::uint32_t id) {
    auto& spawn = world.spawns[id];
    spawn.id = id;
    spawn.race = 1;
    spawn.heights.model_scale = 1;
    spawn.stand_state = 100;
}

} // namespace hailstone::test::portable_actor_fixtures
