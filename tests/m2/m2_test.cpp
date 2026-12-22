// M2 models (assets/m2/m2.h, assets/m2/m2_models.h, docs/formats/m2.md): the model and skin read back, the static
// mesh and what it leaves out, refusals, damaged files, the .m2ref and placements.txt files, and models drawn in a
// zone through the extension's loaders and zone hook. The files are built here; none of a game's.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/constants.hpp>

#include "assets/character.h"
#include "assets/dbc/dbc.h"
#include "assets/file_ids.h"
#include "assets/item_model_hooks.h"
#include "assets/m2/m2.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/m2_particles.h"
#include "assets/m2/m2_spells.h"
#include "assets/m2/override_text.h"
#include "assets/model_overrides.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "core/byte_io.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "dbc/db2_writer.h"
#include "game/appearance.h"
#include "game/m2_effects.h"
#include "game/particles.h"
#include "game/sound_rules.h"
#include "m2/m2_fuzz_seeds.h"
#include "mpq/mpq_writer.h"
#include "render/actor_surface.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

void put32(std::vector<std::byte>& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + static_cast<std::size_t>(i)] = static_cast<std::byte>((v >> (8 * i)) & 0xff);
}

// Appends `data` (aligned to 16) and points the array at `field` to it with `count` entries.
void put_array(std::vector<std::byte>& b, std::size_t field, std::uint32_t count, const std::vector<std::byte>& data) {
    while (b.size() % 16) b.push_back(std::byte{0});
    put32(b, field, count);
    put32(b, field + 4, count ? static_cast<std::uint32_t>(b.size()) : 0);
    b.insert(b.end(), data.begin(), data.end());
}

struct TestM2 {
    std::string magic = "MD20";
    std::uint32_t version = 264;
    std::string name = "Crate";
    std::vector<M2Vertex> vertices;
    std::vector<M2Texture> textures;
    std::vector<M2Material> materials;
    std::vector<std::uint16_t> texture_lookup;
};

std::vector<std::byte> make_m2(const TestM2& m) {
    std::vector<std::byte> b(304);
    std::memcpy(b.data(), m.magic.data(), 4);
    put32(b, 4, m.version);
    std::vector<std::byte> name(m.name.size() + 1);
    std::memcpy(name.data(), m.name.data(), m.name.size());
    put_array(b, 8, static_cast<std::uint32_t>(name.size()), name);
    put32(b, 68, 1); // one skin profile
    ByteWriter v;
    for (const M2Vertex& x : m.vertices) {
        for (float f : {x.position.x, x.position.y, x.position.z}) v.f32(f);
        for (auto w : x.bone_weights) v.le(w);
        for (auto i : x.bone_indices) v.le(i);
        for (float f : {x.normal.x, x.normal.y, x.normal.z}) v.f32(f);
        for (const auto& uv : x.uv) {
            v.f32(uv.x);
            v.f32(uv.y);
        }
    }
    put_array(b, 60, static_cast<std::uint32_t>(m.vertices.size()), v.take());
    // Textures: the entries first, then each file name, the entries' arrays pointing at them.
    while (b.size() % 16) b.push_back(std::byte{0});
    const std::size_t entries = b.size();
    put32(b, 80, static_cast<std::uint32_t>(m.textures.size()));
    put32(b, 84, static_cast<std::uint32_t>(entries));
    b.resize(b.size() + m.textures.size() * 16);
    for (std::size_t i = 0; i < m.textures.size(); ++i) {
        put32(b, entries + i * 16, m.textures[i].type);
        put32(b, entries + i * 16 + 4, m.textures[i].flags);
        std::vector<std::byte> file(m.textures[i].file.size() + 1);
        std::memcpy(file.data(), m.textures[i].file.data(), m.textures[i].file.size());
        put_array(b, entries + i * 16 + 8, static_cast<std::uint32_t>(file.size()), file);
    }
    ByteWriter mat;
    for (const M2Material& x : m.materials) {
        mat.le(x.flags);
        mat.le(x.blend);
    }
    put_array(b, 112, static_cast<std::uint32_t>(m.materials.size()), mat.take());
    ByteWriter lookup;
    for (auto x : m.texture_lookup) lookup.le(x);
    put_array(b, 128, static_cast<std::uint32_t>(m.texture_lookup.size()), lookup.take());
    return b;
}

struct TestSection {
    std::uint16_t id = 0, level = 0, first_vertex = 0, vertex_count = 0, first_index = 0, index_count = 0;
};

std::vector<std::byte> make_skin(const std::vector<std::uint16_t>& vertices, const std::vector<std::uint16_t>& indices,
                                 const std::vector<TestSection>& sections, const std::vector<M2Skin::Batch>& batches) {
    std::vector<std::byte> b(48);
    std::memcpy(b.data(), "SKIN", 4);
    ByteWriter v;
    for (auto x : vertices) v.le(x);
    put_array(b, 4, static_cast<std::uint32_t>(vertices.size()), v.take());
    ByteWriter i;
    for (auto x : indices) i.le(x);
    put_array(b, 12, static_cast<std::uint32_t>(indices.size()), i.take());
    ByteWriter s;
    for (const TestSection& x : sections) {
        for (auto f : {x.id, x.level, x.first_vertex, x.vertex_count, x.first_index, x.index_count}) s.le(f);
        s.zeros(36);
    }
    put_array(b, 28, static_cast<std::uint32_t>(sections.size()), s.take());
    ByteWriter bt;
    for (const M2Skin::Batch& x : batches) {
        bt.le(x.flags);
        bt.le(x.priority);
        bt.le(x.shader);
        bt.le(x.section);
        bt.le(x.section); // geoset index
        bt.le(x.color);
        bt.le(x.material);
        bt.le(x.layer);
        bt.le(x.texture_count);
        bt.le(x.texture_combo);
        bt.le(x.uv_combo);
        bt.le(x.transparency_combo);
        bt.le(x.transform_combo);
    }
    put_array(b, 36, static_cast<std::uint32_t>(batches.size()), bt.take());
    return b;
}

M2Vertex vertex(glm::vec3 p, glm::vec2 uv) {
    M2Vertex v;
    v.position = p;
    v.normal = {0.0f, 0.0f, 1.0f};
    v.uv = {uv, uv * 0.5f};
    return v;
}

// A unit quad in the z = 0 plane, counter-clockwise from above, and a triangle above it, each its own section.
TestM2 crate() {
    TestM2 m;
    m.vertices = {vertex({0, 0, 0}, {0, 0}), vertex({1, 0, 0}, {1, 0}), vertex({1, 1, 0}, {1, 1}),
                  vertex({0, 1, 0}, {0, 1}), vertex({0, 0, 2}, {0, 0}), vertex({1, 0, 2}, {1, 0}),
                  vertex({0, 1, 2}, {0, 1})};
    m.textures = {{0, 3, "World\\Crates\\Crate.blp"}, {11, 0, ""}};
    m.materials = {{0, 0}, {0x4, 2}, {0, 5}};
    m.texture_lookup = {0, 1};
    return m;
}

std::vector<std::byte> crate_skin(const std::vector<M2Skin::Batch>& batches) {
    return make_skin({0, 1, 2, 3, 4, 5, 6}, {0, 1, 2, 0, 2, 3, 4, 5, 6}, {{0, 0, 0, 4, 0, 6}, {1, 0, 4, 3, 6, 3}},
                     batches);
}

M2Skin::Batch batch(std::uint16_t section, std::uint16_t material, std::uint16_t texture_combo,
                    std::uint16_t layer = 0) {
    M2Skin::Batch b;
    b.section = section;
    b.material = material;
    b.texture_combo = texture_combo;
    b.layer = layer;
    b.texture_count = 1;
    return b;
}

std::string error_of_m2(const std::vector<std::byte>& bytes) {
    std::string why;
    CHECK_FALSE(read_m2(bytes, &why));
    return why;
}

void write_bytes(const std::filesystem::path& p, const std::vector<std::byte>& b) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary)
        .write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

void write_text(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
}

} // namespace

TEST_CASE("M2: a version 264 model and its skin read back") {
    std::string why;
    const auto m = read_m2(make_m2(crate()), &why);
    REQUIRE_MESSAGE(m, why);
    CHECK(m->version == 264);
    CHECK(m->name == "Crate");
    CHECK(m->skin_profiles == 1);
    REQUIRE(m->vertices.size() == 7);
    CHECK(m->vertices[2].position == glm::vec3(1, 1, 0));
    CHECK(m->vertices[2].normal == glm::vec3(0, 0, 1));
    CHECK(m->vertices[2].uv[1] == glm::vec2(0.5f, 0.5f));
    REQUIRE(m->textures.size() == 2);
    CHECK(m->textures[0].file == "World\\Crates\\Crate.blp");
    CHECK(m->textures[0].flags == 3);
    CHECK(m->textures[1].type == 11);
    CHECK(m->textures[1].file.empty());
    CHECK(m->materials[1].blend == 2);
    CHECK(m->texture_lookup == std::vector<std::uint16_t>{0, 1});

    // A section's index start takes the "level" as its high 16 bits; its vertex start does not (a skin's vertices
    // are counted in 16 bits: a retail skin's level-1 sections start their vertices where the last left off).
    const auto skin = read_m2_skin(make_skin({0}, {0, 0, 0}, {{7, 2, 5, 1, 9, 3}}, {batch(0, 1, 0, 2)}), &why);
    REQUIRE_MESSAGE(skin, why);
    REQUIRE(skin->sections.size() == 1);
    CHECK(skin->sections[0].id == 7);
    CHECK(skin->sections[0].first_vertex == 5u);
    CHECK(skin->sections[0].first_index == (2u << 16) + 9u);
    CHECK(skin->sections[0].index_count == 3);
    REQUIRE(skin->batches.size() == 1);
    CHECK(skin->batches[0].material == 1);
    CHECK(skin->batches[0].layer == 2);
    CHECK(m2_skin_name("World\\Crates\\Crate.m2") == "World\\Crates\\Crate00.skin");
    CHECK(m2_skin_name("crate") == "crate00.skin");
}

TEST_CASE("M2: a held item's posed batches, its batches' animations, and its animated still mesh") {
    auto m = read_m2(make_m2(crate()));
    REQUIRE(m);
    m->materials.push_back({0, 4}); // 3: added with alpha
    // The quad on bone 0, the triangle above it on bone 1.
    m->bones.resize(2);
    for (std::size_t i = 0; i < m->vertices.size(); ++i) {
        m->vertices[i].bone_weights = {255, 0, 0, 0};
        m->vertices[i].bone_indices = {static_cast<std::uint8_t>(i < 4 ? 0 : 1), 0, 0, 0};
    }
    const auto skin = read_m2_skin(crate_skin({batch(0, 0, 0), batch(1, 3, 0), batch(1, 3, 1)}));
    REQUIRE(skin);
    const auto& quad = skin->batches[0];
    const auto& glow = skin->batches[1];         // on the model's own texture
    const auto& on_item_texture = skin->batches[2]; // on the replaceable one

    // Still bones: nothing is posed, nothing for an effect.
    CHECK_FALSE(m2_posed_batch(*m, *skin, quad));
    CHECK_FALSE(m2_posed_batch(*m, *skin, glow));
    CHECK_FALSE(m2_has_item_effects(*m, *skin));
    // Bone 1 a billboard: the triangle is posed; on its file texture it is the effect's, on the item's not.
    m->bones[1].flags = 0x8;
    CHECK(m2_posed_batch(*m, *skin, glow));
    CHECK_FALSE(m2_posed_batch(*m, *skin, quad));
    CHECK(m2_has_item_effects(*m, *skin));
    const auto item_only = read_m2_skin(crate_skin({batch(0, 0, 0), batch(1, 3, 1)}));
    REQUIRE(item_only);
    CHECK(m2_posed_batch(*m, *item_only, on_item_texture));
    CHECK_FALSE(m2_has_item_effects(*m, *item_only));
    // A bone whose rotation has two keys moves, and so does one under it; one key does not.
    m->bones[1].flags = 0;
    m->bones[0].rotation.sequences.resize(1);
    m->bones[0].rotation.sequences[0].time_count = 1;
    CHECK_FALSE(m2_posed_batch(*m, *skin, quad));
    m->bones[0].rotation.sequences[0].time_count = 2;
    CHECK(m2_posed_batch(*m, *skin, quad));
    CHECK_FALSE(m2_posed_batch(*m, *skin, glow));
    m->bones[1].parent = 0;
    CHECK(m2_posed_batch(*m, *skin, glow));
    m->bones[0].rotation.sequences.clear();
    m->bones[1].parent = -1;
    // Emitters are the effect's.
    auto sparking = *m;
    sparking.particle_emitters.emplace_back();
    CHECK(m2_has_item_effects(sparking, *item_only));

    // A batch's animation: none without a colour, transparency or texture transform track; with one, sampled on
    // the scene's clock (its global sequence's here: alpha 1 to 0 over half its second).
    auto shared = std::make_shared<const M2Model>(*m);
    CHECK_FALSE(m2_batch_animation(shared, glow));
    M2Color fading;
    fading.alpha.global_sequence = 0;
    fading.alpha.interpolation = M2Track<float>::kLinear;
    fading.alpha.sequences.resize(1);
    auto& keys = fading.alpha.sequences[0];
    keys.times = {0, 500};
    keys.values = {1.0f, 0.0f};
    keys.loaded = true;
    keys.time_count = keys.value_count = 2;
    m->colors = {fading};
    m->global_loops = {1000};
    shared = std::make_shared<const M2Model>(*m);
    M2Skin::Batch fading_glow = glow;
    fading_glow.color = 0;
    const auto animation = m2_batch_animation(shared, fading_glow);
    REQUIRE(animation);
    glm::vec4 color(0.0f);
    glm::mat3 uv(0.0f);
    animation->sample(1250, color, uv); // a quarter into its loop
    CHECK(color.a == doctest::Approx(0.5f));
    CHECK(color.r == doctest::Approx(1.0f));
    CHECK(uv == glm::mat3(1.0f));

    // An actor part's record takes it each frame (render/actor_surface.h).
    render::ActorSurface surface;
    render::animate_actor_surface(surface, *animation, 1250);
    CHECK(surface.tint.a == doctest::Approx(0.5f));
    CHECK(surface.uv_u == glm::vec4(1, 0, 0, 0));
    CHECK(surface.uv_v == glm::vec4(0, 1, 0, 0));

    // The animated still mesh: the layer over another is drawn too, the animated batch a material of its own, the
    // add with alpha marked so; a batch on the environment map is left out with its reason.
    m->uv_lookup = {0, -1};
    const auto layered = read_m2_skin(crate_skin({batch(0, 0, 0), batch(0, 3, 0, 1), batch(1, 0, 0)}));
    REQUIRE(layered);
    M2Skin layered_skin = *layered;
    layered_skin.batches[1].color = 0;
    layered_skin.batches[2].uv_combo = 1; // the environment map
    shared = std::make_shared<const M2Model>(*m);
    std::vector<std::string> skipped;
    std::string why;
    const auto mesh = m2_static_mesh(*m, layered_skin, &skipped, &why, {}, shared);
    REQUIRE_MESSAGE(mesh, why);
    REQUIRE(mesh->parts.size() == 2);
    REQUIRE(mesh->materials.size() == 2);
    const Material& base = mesh->materials[mesh->parts[0].material];
    const Material& layer = mesh->materials[mesh->parts[1].material];
    CHECK_FALSE(base.animation);
    CHECK(layer.animation);
    CHECK(layer.additive_by_alpha);
    CHECK(layer.blend == BlendMode::Additive);
    REQUIRE(skipped.size() == 1);
    CHECK(skipped[0].find("environment") != std::string::npos);
    // Not animated (a zone's object): the layer is left out, nothing is animated.
    skipped.clear();
    const auto plain = m2_static_mesh(*m, layered_skin, &skipped);
    REQUIRE(plain);
    CHECK(plain->parts.size() == 2); // the base and the environment-mapped one, as before
    for (const Material& mt : plain->materials) CHECK_FALSE(mt.animation);

    // A batch left out by the caller gives no reason.
    skipped.clear();
    const auto apart = m2_static_mesh(*m, *skin, &skipped, nullptr, [](std::size_t i) { return i == 1; });
    REQUIRE(apart);
    CHECK(apart->parts.size() == 1);
    CHECK(skipped.size() == 1); // the replaceable texture's batch, with its reason
}

TEST_CASE("M2: the static mesh, a part a batch, and what is left out") {
    const auto m = read_m2(make_m2(crate()));
    REQUIRE(m);
    // The quad opaque and alpha-blended two-sided (one material each), the triangle with a replaceable texture,
    // a modulated batch, a layer over another and a batch naming no section.
    const auto skin = read_m2_skin(crate_skin({batch(0, 0, 0), batch(0, 1, 0), batch(1, 0, 1), batch(0, 2, 0),
                                               batch(0, 0, 0, 1), batch(5, 0, 0), batch(0, 0, 0)}));
    REQUIRE(skin);
    std::vector<std::string> skipped;
    std::string why;
    const auto mesh = m2_static_mesh(*m, *skin, &skipped, &why);
    REQUIRE_MESSAGE(mesh, why);
    CHECK(mesh->front_ccw);
    CHECK(mesh->vertices.size() == 7);
    CHECK(mesh->vertices[4].position == glm::vec3(0, 0, 2));
    REQUIRE(mesh->parts.size() == 3); // the opaque quad twice (one material), the blended quad once
    CHECK(mesh->materials.size() == 2);
    CHECK(mesh->parts[0].material == mesh->parts[2].material);
    CHECK(mesh->parts[0].index_count == 6);
    CHECK_FALSE(mesh->parts[0].solid);
    CHECK(mesh->indices.size() == 18);
    const Material& opaque = mesh->materials[mesh->parts[0].material];
    CHECK(opaque.blend == BlendMode::Opaque);
    CHECK(opaque.frames == std::vector<std::string>{"World\\Crates\\Crate.blp"});
    CHECK_FALSE(opaque.two_sided);
    const Material& blended = mesh->materials[mesh->parts[1].material];
    CHECK(blended.blend == BlendMode::Masked);
    CHECK(blended.eqg_shader == EqgShader::Alpha);
    CHECK(blended.two_sided);
    REQUIRE(skipped.size() == 4);
    auto has = [&](std::string_view part) {
        return std::any_of(skipped.begin(), skipped.end(),
                           [&](const std::string& s) { return s.find(part) != s.npos; });
    };
    CHECK(has("replaceable texture (type 11)"));
    CHECK(has("blend mode 5"));
    CHECK(has("layer drawn over another"));
    CHECK(has("names no section"));

    // The other blends: alpha key a cut-out, the two adds additive.
    for (auto [blend, expected] : {std::pair{1, BlendMode::Masked}, std::pair{3, BlendMode::Additive},
                                   std::pair{4, BlendMode::Additive}}) {
        TestM2 t = crate();
        t.materials = {{0, static_cast<std::uint16_t>(blend)}};
        const auto tm = read_m2(make_m2(t));
        REQUIRE(tm);
        const auto tmesh = m2_static_mesh(*tm, *skin);
        REQUIRE(tmesh);
        REQUIRE_FALSE(tmesh->materials.empty());
        CHECK(tmesh->materials[0].blend == expected);
    }
}

TEST_CASE("M2: a skin that does not fit the model, and what is not read, are refused by name") {
    const auto m = read_m2(make_m2(crate()));
    REQUIRE(m);
    std::string why;
    auto bad_vertex = read_m2_skin(make_skin({9, 10}, {0, 1, 1}, {{0, 0, 0, 2, 0, 3}}, {batch(0, 0, 0)}));
    REQUIRE(bad_vertex);
    CHECK_FALSE(m2_static_mesh(*m, *bad_vertex, nullptr, &why));
    CHECK(why.find("vertex past") != std::string::npos);
    // One part's vertex past the model's (a converted ogre's skin, one geoset past its vertices): that part is left
    // out, the rest drawn, the vertex a placeholder.
    auto one_part = read_m2_skin(make_skin({0, 1, 2, 3, 4, 5, 9}, {0, 1, 2, 0, 2, 3, 4, 5, 6},
                                           {{0, 0, 0, 4, 0, 6}, {1, 0, 4, 3, 6, 3}}, {batch(0, 0, 0), batch(1, 0, 0)}));
    REQUIRE(one_part);
    std::vector<std::string> skipped;
    const auto partial = m2_static_mesh(*m, *one_part, &skipped, &why);
    REQUIRE_MESSAGE(partial, why);
    REQUIRE(partial->parts.size() == 1);
    CHECK(partial->parts[0].index_count == 6);
    CHECK(partial->vertices.size() == 7);
    CHECK(partial->vertices[6].position == glm::vec3(0.0f));
    REQUIRE(skipped.size() == 1);
    CHECK(skipped[0].find("vertex past the model's") != std::string::npos);
    auto bad_index = read_m2_skin(make_skin({0, 1}, {0, 1, 5}, {{0, 0, 0, 2, 0, 3}}, {batch(0, 0, 0)}));
    REQUIRE(bad_index);
    CHECK_FALSE(m2_static_mesh(*m, *bad_index, nullptr, &why));
    CHECK(why.find("index past") != std::string::npos);

    // An MD20 file with MD21 for its magic: its first chunk's size runs past the file.
    TestM2 mislabelled = crate();
    mislabelled.magic = "MD21";
    CHECK(error_of_m2(make_m2(mislabelled)).find("chunk") != std::string::npos);
    TestM2 old = crate();
    old.version = 263;
    CHECK(error_of_m2(make_m2(old)).find("version 263") != std::string::npos);
    TestM2 cata = crate();
    cata.version = 272;
    CHECK(read_m2(make_m2(cata)));
    auto huge = make_m2(crate());
    put32(huge, 60, 0x7fffffff);
    CHECK(error_of_m2(huge).find("count out of range") != std::string::npos);
    auto past = make_m2(crate());
    put32(past, 64, 0x7ffffff0);
    CHECK(error_of_m2(past).find("past the end") != std::string::npos);
    CHECK(error_of_m2(std::vector<std::byte>(100, std::byte{0})).find("not an M2") != std::string::npos);
    CHECK_FALSE(read_m2_skin(std::vector<std::byte>(100, std::byte{0})));
}

TEST_CASE("M2: damaged models and skins are refused or read, never past their end (run it under HAILSTONE_SANITIZE)") {
    const auto good_m2 = make_m2(crate());
    const auto good_skin = crate_skin({batch(0, 0, 0), batch(1, 1, 0)});
    std::mt19937 rng(20261202);
    for (int i = 0; i < 600; ++i) {
        auto m2 = good_m2;
        auto skin = good_skin;
        auto& target = (i % 2) ? m2 : skin;
        const std::size_t span = (rng() % 3 == 0) ? target.size() : std::min<std::size_t>(target.size(), 320);
        for (int k = 0, n = 1 + static_cast<int>(rng() % 3); k < n; ++k)
            target[rng() % span] = static_cast<std::byte>(rng() & 0xff);
        const auto model = read_m2(m2);
        const auto s = read_m2_skin(skin);
        if (model && s)
            if (const auto mesh = m2_static_mesh(*model, *s))
                for (std::uint32_t index : mesh->indices) CHECK(index < mesh->vertices.size());
    }
    for (std::size_t cut = 0; cut < good_m2.size(); cut += 11)
        (void)read_m2(std::vector<std::byte>(good_m2.begin(), good_m2.begin() + static_cast<std::ptrdiff_t>(cut)));
}

TEST_CASE("M2: .m2ref and placements.txt files") {
    std::string why;
    auto ref = parse_m2ref("# a tree\nmodel = World\\Trees\\Tree01.m2\nscale = 3.5 # bigger\nturn = -90\n", &why);
    REQUIRE_MESSAGE(ref, why);
    CHECK(ref->model == "World\\Trees\\Tree01.m2");
    CHECK(ref->scale == 3.5f);
    CHECK(ref->turn == -90.0f);
    ref = parse_m2ref("FILE = sub/tree.m2\r\n", &why);
    REQUIRE_MESSAGE(ref, why);
    CHECK(ref->file == std::filesystem::path("sub/tree.m2"));
    CHECK(ref->scale == 1.0f);
    CHECK_FALSE(parse_m2ref("scale = 2\n", &why));
    CHECK(why.find("needs one of") != std::string::npos);
    CHECK_FALSE(parse_m2ref("model = a.m2\nfile = b.m2\n", &why));
    CHECK_FALSE(parse_m2ref("model = a.m2\nscale = -1\n", &why));
    CHECK(why.find("line 2") != std::string::npos);
    CHECK_FALSE(parse_m2ref("model = a.m2\ncolour = red\n", &why));
    CHECK(why.find("unknown key colour") != std::string::npos);
    CHECK_FALSE(parse_m2ref("just words\n", &why));

    std::vector<std::string> problems;
    const auto objects = parse_placements("# file x y z turn scale\n"
                                          "tree.m2ref 10 -20.5 3\n"
                                          "\n"
                                          "lamp.m2 1 2 3 90 2 # a lamp\n"
                                          "bad.m2 1 2\n"
                                          "bad.m2 1 two 3\n"
                                          "bad.m2 1 2 3 0 0\n",
                                          &problems);
    REQUIRE(objects.size() == 2);
    CHECK(objects[0].file == "tree.m2ref");
    CHECK(objects[0].position == glm::vec3(10, -20.5f, 3));
    CHECK(objects[0].turn == 0.0f);
    CHECK(objects[0].scale == 1.0f);
    CHECK(objects[1].turn == 90.0f);
    CHECK(objects[1].scale == 2.0f);
    REQUIRE(problems.size() == 3);
    CHECK(problems[0].starts_with("line 5:"));
    CHECK(problems[1].find("'two'") != std::string::npos);
    CHECK(problems[2].find("scale") != std::string::npos);

    // A quarter turn counter-clockwise from above takes x to y; the scale applies first.
    Mesh mesh;
    Vertex v;
    v.position = {1, 0, 1};
    v.normal = {1, 0, 0};
    mesh.vertices = {v};
    scale_and_turn(mesh, 2.0f, 90.0f);
    CHECK(mesh.vertices[0].position.x == doctest::Approx(0.0f).epsilon(1e-5));
    CHECK(mesh.vertices[0].position.y == doctest::Approx(2.0f));
    CHECK(mesh.vertices[0].position.z == doctest::Approx(2.0f));
    CHECK(mesh.vertices[0].normal.y == doctest::Approx(1.0f));
}

TEST_CASE("M2: models in a zone: replacements from the pack and the archives, added objects, their textures") {
    REQUIRE(register_m2_models());
    test::ScratchDir dir("m2_zone");
    const auto models = dir.path() / "models" / "QeyToqrg"; // any case

    // A loose model beside its skin and texture, in place of TREE1; a .m2ref naming a model in an archive folder, in
    // place of HOUSE1 and added at two places; a .glb-less line, and a model with no skin, left out.
    write_bytes(models / "tree1.m2", make_m2(crate()));
    write_bytes(models / "TREE100.skin", crate_skin({batch(0, 0, 0)}));
    write_bytes(models / "crate.blp", test::mpq_bytes("BLP2 loose texture"));
    TestM2 archived = crate();
    archived.textures = {{0, 0, "World\\Archived\\Wood.blp"}};
    archived.texture_lookup = {0};
    archived.materials = {{0, 1}};
    const auto archives = dir.path() / "archives";
    write_bytes(archives / "models.MPQ",
                test::make_mpq({test::MpqTestFile{"World\\Archived\\House.m2", make_m2(archived), test::MpqPack::Zlib},
                                test::MpqTestFile{"World\\Archived\\House00.skin", crate_skin({batch(0, 0, 0)})},
                                test::MpqTestFile{"World\\Archived\\Wood.blp", test::mpq_bytes("BLP2 archived")}}));
    write_text(models / "house1.m2ref", "model = World\\Archived\\House.m2\nscale = 2\nturn = 90\n");
    write_bytes(models / "noskin.m2", make_m2(crate()));
    write_text(models / "placements.txt", "house1.m2ref 100 200 -5 0 1.5\n"
                                          "house1.m2ref 0 0 0\n"
                                          "missing.m2 1 1 1\n"
                                          "noskin.m2 2 2 2\n");

    Zone zone;
    zone.name = "qeytoqrg";
    Mesh game;
    game.vertices.resize(3);
    zone.objects["TREE1_ACTORDEF"] = game;
    zone.objects["HOUSE1_ACTORDEF"] = game;
    write_text(dir.path() / "m2" / "assets.txt", "mpq = archives\n"); // relative to the pack
    texture_overrides().set_folder(dir.path());
    CHECK(apply_model_overrides(zone) == 2);
    m2_zone_hook(zone);
    texture_overrides().set_folder({});
    close_mpq_archives(); // (both settings let go: the scratch folder is removed next)

    REQUIRE(zone.draw_objects.contains("TREE1_ACTORDEF"));
    CHECK(zone.draw_objects["TREE1_ACTORDEF"].indices.size() == 6);
    REQUIRE(zone.draw_objects.contains("HOUSE1_ACTORDEF"));
    // Scaled by 2 and turned a quarter: the quad's corner (1, 0, 0) is at (0, 2, 0).
    const Mesh& house = zone.draw_objects["HOUSE1_ACTORDEF"];
    CHECK(house.vertices[1].position.x == doctest::Approx(0.0f).epsilon(1e-5));
    CHECK(house.vertices[1].position.y == doctest::Approx(2.0f));
    CHECK(house.materials[0].blend == BlendMode::Masked);
    // The game's meshes stay for collision.
    CHECK(zone.objects["TREE1_ACTORDEF"].vertices.size() == 3);

    // Added: one mesh for house1.m2ref, drawn at both of its places, an empty mesh for collision; the others left out.
    const std::string added = "HAILSTONE_ADDED:house1.m2ref";
    REQUIRE(zone.draw_objects.contains(added));
    REQUIRE(zone.objects.contains(added));
    CHECK(zone.objects[added].vertices.empty());
    CHECK(zone.draw_objects.size() == 3);
    REQUIRE(zone.placements.size() == 2);
    CHECK(zone.placements[0].actor == added);
    CHECK(glm::vec3(zone.placements[0].transform[3]) == glm::vec3(100, 200, -5));
    CHECK(zone.placements[0].transform[0][0] == doctest::Approx(1.5f));
    CHECK(glm::vec3(zone.placements[1].transform[3]) == glm::vec3(0, 0, 0));

    // The textures: the archive's first, else the file of that name beside the models.
    REQUIRE(zone.generated_files.contains("world\\archived\\wood.blp"));
    CHECK(zone.generated_files["world\\archived\\wood.blp"] == test::mpq_bytes("BLP2 archived"));
    REQUIRE(zone.generated_files.contains("world\\crates\\crate.blp"));
    CHECK(zone.generated_files["world\\crates\\crate.blp"] == test::mpq_bytes("BLP2 loose texture"));
    CHECK(zone.read_file("World\\Crates\\Crate.blp") == test::mpq_bytes("BLP2 loose texture"));

    // Without the pack, nothing changes.
    Zone plain;
    plain.name = "qeytoqrg";
    plain.objects["TREE1_ACTORDEF"] = game;
    CHECK(apply_model_overrides(plain) == 0);
    m2_zone_hook(plain);
    CHECK(plain.draw_objects.empty());
    CHECK(plain.placements.empty());
    CHECK(plain.generated_files.empty());
}

TEST_CASE("M2: an .m2ref's texture fills the replaceable slots") {
    test::ScratchDir dir("m2_replaceable");
    write_bytes(dir.path() / "crate.m2", make_m2(crate()));
    write_bytes(dir.path() / "crate00.skin", crate_skin({batch(1, 0, 1)})); // the triangle, texture type 11
    write_text(dir.path() / "plain.m2ref", "file = crate.m2\n");
    write_text(dir.path() / "skinned.m2ref", "file = crate.m2\ntexture = Skins\\Red.blp\n");
    std::string why;
    CHECK_FALSE(load_m2ref_file(dir.path() / "plain.m2ref", &why));
    CHECK(why.find("nothing of it is drawn") != std::string::npos);
    const auto model = load_m2ref_file(dir.path() / "skinned.m2ref", &why);
    REQUIRE_MESSAGE(model, why);
    REQUIRE(model->mesh.parts.size() == 1);
    CHECK(model->mesh.materials[model->mesh.parts[0].material].frames == std::vector<std::string>{"Skins\\Red.blp"});
    CHECK(parse_m2ref("model = a.m2\ntexture = b.blp\n")->texture == "b.blp");
}

TEST_CASE("M2: an .m2ref's roll, tilt, offset and kind") {
    std::string why;
    auto ref = parse_m2ref("file = a.m2\nroll = 90\ntilt = -45.5\noffset = 1 -2 3.5\nkind = Shield\n", &why);
    REQUIRE_MESSAGE(ref, why);
    CHECK(ref->roll == 90.0f);
    CHECK(ref->tilt == -45.5f);
    CHECK(ref->offset == glm::vec3(1, -2, 3.5f));
    CHECK(ref->kind == HeldKind::Shield);
    CHECK(parse_m2ref("file = a.m2\n")->kind == HeldKind::Default);
    CHECK_FALSE(parse_m2ref("file = a.m2\noffset = 1 2\n", &why));
    CHECK(why.find("offset") != std::string::npos);
    CHECK_FALSE(parse_m2ref("file = a.m2\noffset = 1 2 3 4\n"));
    CHECK_FALSE(parse_m2ref("file = a.m2\nkind = spoon\n", &why));
    CHECK(why.find("kind") != std::string::npos);

    // Scale, then roll about x, tilt about y, turn about z, then the offset: (1, 0, 0) tilted a quarter goes to
    // (0, 0, -1); rolled a quarter, (0, 1, 0) goes to (0, 0, 1).
    Mesh mesh;
    Vertex a, b;
    a.position = {1, 0, 0};
    b.position = {0, 1, 0};
    mesh.vertices = {a, b};
    M2Ref place;
    place.scale = 2.0f;
    place.tilt = 90.0f;
    place.roll = 90.0f;
    place.offset = {10, 0, 0};
    place_by_ref(mesh, place);
    CHECK(mesh.vertices[0].position.x == doctest::Approx(10.0f));
    CHECK(mesh.vertices[0].position.z == doctest::Approx(-2.0f));
    // (0, 1, 0) rolled to (0, 0, 1), then tilted to (1, 0, 0), times 2, plus the offset.
    CHECK(mesh.vertices[1].position.x == doctest::Approx(12.0f));
    CHECK(mesh.vertices[1].position.y == doctest::Approx(0.0f).epsilon(1e-5));
    CHECK(mesh.vertices[1].position.z == doctest::Approx(0.0f).epsilon(1e-5));
}

TEST_CASE("M2: override files: [kind number] blocks of key = value lines") {
    std::vector<std::string> problems;
    const auto blocks = parse_override_blocks("# a comment\n"
                                              "stray = 1\n"
                                              "[Model 63]   # a comment after a header\n"
                                              "  M2Model = Sword.m2  \n"
                                              "\n"
                                              "no equals sign\n"
                                              "[model 0]\n"
                                              "skipped = yes\n"
                                              "[model x]\n"
                                              "[model 2147483648]\n"
                                              "[model 5\n"
                                              "[spell 2345]\n"
                                              "cast_m2model =\n"
                                              "[model 63]\n"
                                              "kind = blade\n",
                                              &problems);
    REQUIRE(blocks.size() == 2);
    CHECK(blocks[0].kind == "spell");
    CHECK(blocks[0].number == 2345);
    REQUIRE(blocks[0].keys.size() == 1);
    CHECK(blocks[0].keys[0].key == "cast_m2model");
    CHECK(blocks[0].keys[0].value.empty());
    // The header given again: the later block is kept, the earlier one's keys go with it.
    CHECK(blocks[1].kind == "model");
    CHECK(blocks[1].number == 63);
    CHECK(blocks[1].line == 14);
    REQUIRE(blocks[1].keys.size() == 1);
    CHECK(blocks[1].keys[0].key == "kind");
    CHECK(blocks[1].keys[0].line == 15);
    REQUIRE(problems.size() == 7);
    CHECK(problems[0].starts_with("line 2: a line before"));
    CHECK(problems[1].starts_with("line 6: not key = value"));
    CHECK(problems[2].starts_with("line 7: a header")); // 0
    CHECK(problems[3].starts_with("line 9: a header"));  // x
    CHECK(problems[4].starts_with("line 10: a header")); // past 32 bits
    CHECK(problems[5].starts_with("line 11: a header")); // no ]
    CHECK(problems[6].starts_with("line 14: [model 63] is given again, at line 3"));

    // Given again many times among others: the last of each kept, in the order of the ones kept, in one pass.
    std::string repeated;
    for (int i = 0; i < 20000; ++i)
        repeated += "[model " + std::to_string(1 + i % 2) + "]\nkind = " + std::to_string(i) + "\n[spell " +
                    std::to_string(i + 1) + "]\n";
    problems.clear();
    const auto last = parse_override_blocks(repeated, &problems);
    REQUIRE(last.size() == 20002);
    CHECK(last[19998].kind == "model");
    CHECK(last[19998].number == 1);
    CHECK(last[19998].keys[0].value == "19998");
    CHECK(last[19999].kind == "spell");
    CHECK(last[20000].number == 2);
    CHECK(last[20000].keys[0].value == "19999");
    CHECK(last[20001].number == 20000);
    CHECK(last[0].kind == "spell");
    CHECK(last[0].number == 1);
    REQUIRE(problems.size() == 19998);
    CHECK(problems.back() == "line 59998: [model 2] is given again, at line 59992; this one is used");

    CHECK(override_vec3(" 1 -2.5  3 ") == glm::vec3(1.0f, -2.5f, 3.0f));
    CHECK_FALSE(override_vec3("1 2"));
    CHECK_FALSE(override_vec3("1 2 3x"));
    CHECK(override_float("2.5") == 2.5f);
    CHECK_FALSE(override_float("2.5m"));
    CHECK_FALSE(override_float("nan"));
    CHECK(override_number("2147483647") == 2147483647);
    CHECK_FALSE(override_number("0"));
    CHECK_FALSE(override_number("-3"));
    CHECK(override_yes_no("Yes") == true);
    CHECK(override_yes_no("off") == false);
    CHECK_FALSE(override_yes_no("maybe"));

    // What a tool keeps of a file it writes again: the blocks from a number up, as they are written.
    const std::string file = "# the tool's header\n"
                             "[itemdbc 19019]\n"
                             "m2model = a.m2\n"
                             "[itemdbc 1000000000]  # mine\n"
                             "# my note\n"
                             "m2model = mine.m2\n"
                             "\n"
                             "[itemdbc 5]\n"
                             "kind = blade\n"
                             "[itemdbc 2000000000]\n"
                             "kind = shield";
    CHECK(override_blocks_from(file, 1000000000) == "[itemdbc 1000000000]  # mine\n"
                                                    "# my note\n"
                                                    "m2model = mine.m2\n"
                                                    "\n"
                                                    "[itemdbc 2000000000]\n"
                                                    "kind = shield");
    CHECK(override_blocks_from("[itemdbc 5]\nkind = blade\n", 1000000000).empty());
}

TEST_CASE("M2: eq_item_model_overrides.txt: every key, the glow slots, and the blocks left out") {
    std::vector<std::string> problems;
    const auto models = parse_eq_item_model_overrides("[model 1000012345]\n"
                                                      "itemdbc = 19019\n"
                                                      "m2model = Item\\Sword.m2\n"
                                                      "m2texture = Item\\Sword.blp\n"
                                                      "kind = Shield\n"
                                                      "scale = 2\n"
                                                      "turn = 90\n"
                                                      "roll = -10\n"
                                                      "tilt = 5\n"
                                                      "offset = 1 2 3\n"
                                                      "effect0_m2model = Spells\\Glow.m2\n"
                                                      "effect0_scale = 1.5\n"
                                                      "effect4_m2model = none\n"
                                                      "colour = red\n"
                                                      "[model 63]\n"
                                                      "effect1_m2model = Spells\\Spark.m2\n"
                                                      "[model 1000000000]\n" // a pack's own number needs a model
                                                      "kind = blade\n"
                                                      "[model 1000000001]\n" // ... which itemdbc may give
                                                      "itemdbc = 5\n"
                                                      "[model 64]\n"
                                                      "scale = -1\n"
                                                      "[model 65]\n"
                                                      "effect5_m2model = Spells\\Glow.m2\n"
                                                      "kind = sword\n"
                                                      "[model 66]\n"
                                                      "itemdbc = 0\n"
                                                      "[spell 2345]\n",
                                                      &problems);
    REQUIRE(models.size() == 3);
    const EqItemModelOverride& sword = models[0];
    CHECK(sword.number == 1000012345);
    CHECK(sword.itemdbc == 19019);
    CHECK(sword.look.m2model == "Item\\Sword.m2");
    CHECK(sword.look.m2texture == "Item\\Sword.blp");
    CHECK(sword.look.kind == HeldKind::Shield);
    CHECK(sword.scale == 2.0f);
    CHECK(sword.turn == 90.0f);
    CHECK(sword.roll == -10.0f);
    CHECK(sword.tilt == 5.0f);
    CHECK(sword.offset == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(sword.look.effects[0].m2model == "Spells\\Glow.m2");
    CHECK(sword.look.effects[0].scale == 1.5f);
    CHECK(sword.look.effects[4].m2model == "none");
    CHECK(sword.look.effects[1].m2model.empty());
    CHECK_FALSE(sword.look.effects[1].scale);
    // A low number without a model: the game's model is kept, with the glow.
    CHECK(models[1].number == 63);
    CHECK(models[1].itemdbc == 0);
    CHECK(models[1].look.m2model.empty());
    CHECK(models[1].look.effects[1].m2model == "Spells\\Spark.m2");
    CHECK(models[1].look.kind == HeldKind::Default);
    CHECK(models[2].number == 1000000001);
    CHECK(models[2].itemdbc == 5);

    REQUIRE(problems.size() == 7);
    CHECK(problems[0].find("unknown key colour") != std::string::npos);
    CHECK(problems[1].find("[model 1000000000]: from 1000000000 up a model needs m2model or itemdbc") !=
          std::string::npos);
    CHECK(problems[2].find("[model 64] scale") != std::string::npos);
    CHECK(problems[3].find("unknown key effect5_m2model") != std::string::npos);
    CHECK(problems[4].find("[model 65] kind") != std::string::npos);
    CHECK(problems[5].find("[model 66] itemdbc") != std::string::npos);
    CHECK(problems[6].find("[spell 2345] is not a [model <n>] block") != std::string::npos);
}

TEST_CASE("M2: item_visuals.txt: [itemdbc n] looks, and a block's own keys over its itemdbc's") {
    std::vector<std::string> problems;
    const auto blocks = parse_item_visuals("[itemdbc 19019]\n"
                                           "# a comment, as m2items writes\n"
                                           "m2model = Item\\ObjectComponents\\Weapon\\Sword.m2\n"
                                           "m2texture = Item\\ObjectComponents\\Weapon\\Sword.blp\n"
                                           "kind = blade\n"
                                           "effect0_m2model = Spells\\Glow.m2\n"
                                           "effect1_m2model = Spells\\Spark.m2\n"
                                           "[itemdbc 20]\n"
                                           "scale = 2\n" // a placement is the model block's, not the look's
                                           "[itemdbc 21]\n"
                                           "kind = axe\n"
                                           "[model 63]\n",
                                           &problems);
    REQUIRE(blocks.size() == 2);
    CHECK(blocks[0].itemdbc == 19019);
    CHECK(blocks[0].look.m2model == "Item\\ObjectComponents\\Weapon\\Sword.m2");
    CHECK(blocks[0].look.kind == HeldKind::Blade);
    CHECK(blocks[0].look.effects[1].m2model == "Spells\\Spark.m2");
    CHECK(blocks[1].itemdbc == 20);
    REQUIRE(problems.size() == 3);
    CHECK(problems[0].find("[itemdbc 20]: unknown key scale") != std::string::npos);
    CHECK(problems[1].find("[itemdbc 21] kind") != std::string::npos);
    CHECK(problems[2].find("[model 63] is not an [itemdbc <n>] block") != std::string::npos);

    // The block's own keys over its itemdbc's look: a model, a texture, a kind, a slot's model or scale apart.
    ItemLook own;
    own.m2texture = "Mine.blp";
    own.effects[0].m2model = "none";
    own.effects[1].scale = 3.0f;
    const ItemLook merged = merge_looks(blocks[0].look, own);
    CHECK(merged.m2model == blocks[0].look.m2model);
    CHECK(merged.m2texture == "Mine.blp");
    CHECK(merged.kind == HeldKind::Blade);
    CHECK(merged.effects[0].m2model == "none");
    CHECK(merged.effects[1].m2model == "Spells\\Spark.m2");
    CHECK(merged.effects[1].scale == 3.0f);
}

TEST_CASE("M2: an item_visuals.txt row whose model is held nowhere gives way to the archive folder's own row") {
    ItemLook listed;
    listed.m2model = "Item\\ObjectComponents\\Shield\\Shield_A.m2"; // a 3.3.5 path a CASC install lacks
    listed.m2texture = "Item\\ObjectComponents\\Shield\\Shield_A.blp";
    listed.kind = HeldKind::Shield;
    ItemDbcEntry row;
    row.look.m2model = "fileid\\143052.m2";
    row.look.kind = HeldKind::Shield;
    int asked = 0;
    auto tabled = [&]() -> std::optional<ItemDbcEntry> {
        ++asked;
        return row;
    };
    auto none = []() -> std::optional<ItemDbcEntry> { return std::nullopt; };
    auto held_all = [](const std::string&) { return true; };
    auto held_none = [](const std::string&) { return false; };

    bool fell_back = true;
    // Held: the listed row, and the tables are not read.
    auto look = itemdbc_base_look(&listed, tabled, held_all, &fell_back);
    REQUIRE(look);
    CHECK(look->m2model == listed.m2model);
    CHECK_FALSE(fell_back);
    CHECK(asked == 0);
    // Not held: the tables' row, its texture (none) too.
    look = itemdbc_base_look(&listed, tabled, held_none, &fell_back);
    REQUIRE(look);
    CHECK(look->m2model == "fileid\\143052.m2");
    CHECK(look->m2texture.empty());
    CHECK(fell_back);
    // Not held and not in the tables: the listed row all the same, so the missing model is still named.
    look = itemdbc_base_look(&listed, none, held_none, &fell_back);
    REQUIRE(look);
    CHECK(look->m2model == listed.m2model);
    CHECK_FALSE(fell_back);
    // No listed row: the tables', not counted as falling back; neither: none.
    look = itemdbc_base_look(nullptr, tabled, held_none, &fell_back);
    REQUIRE(look);
    CHECK(look->m2model == "fileid\\143052.m2");
    CHECK_FALSE(fell_back);
    CHECK_FALSE(itemdbc_base_look(nullptr, none, held_all, &fell_back));
    // A listed row with no model (glows only) is kept.
    ItemLook glows;
    glows.effects[0].m2model = "Spells\\Glow.m2";
    look = itemdbc_base_look(&glows, tabled, held_none, &fell_back);
    REQUIRE(look);
    CHECK(look->effects[0].m2model == "Spells\\Glow.m2");
    CHECK_FALSE(fell_back);
}

TEST_CASE("M2: item models from m2/eq_item_model_overrides.txt: the mesh, its textures and how it is held") {
    REQUIRE(register_m2_models());
    test::ScratchDir dir("m2_items");
    const auto items = dir.path() / "M2"; // any case
    write_bytes(items / "sword.m2", make_m2(crate()));
    write_bytes(items / "sword00.skin", crate_skin({batch(0, 0, 0)}));
    write_bytes(items / "Weapons" / "axe.m2", make_m2(crate()));
    write_bytes(items / "Weapons" / "axe00.skin", crate_skin({batch(0, 0, 0)}));
    write_bytes(items / "crate.blp", test::mpq_bytes("BLP2 item texture"));
    // The folder of before, with a file of before: no longer read (logged).
    write_bytes(dir.path() / "items" / "sword.m2", make_m2(crate()));
    write_bytes(dir.path() / "items" / "sword00.skin", crate_skin({batch(0, 0, 0)}));
    write_text(dir.path() / "items" / "IT63.m2ref", "file = sword.m2\nkind = shield\n");
    write_text(items / "EQ_Item_Model_Overrides.TXT", "[model 1000000000]\n"
                                                "m2model = sword.m2\n"
                                                "scale = 2\n"
                                                "kind = blade\n"
                                                "[model 1000000001]\n"
                                                "m2model = SWORD.M2\n" // a file of m2/ in any case
                                                "kind = shield\n"
                                                "[model 1000000002]\n"
                                                "m2model = Weapons/axe.m2\n" // a path under m2/
                                                "[model 1000000003]\n"
                                                "m2model = missing.m2\n"
                                                "[model 64]\n" // a glow on the game's own model only
                                                "effect0_m2model = sword.m2\n");

    texture_overrides().set_folder(dir.path());
    const auto blade = find_extra_item_model(1000000000u);
    REQUIRE(blade);
    CHECK(blade->mesh.name == "IT1000000000");
    CHECK(blade->mesh.front_ccw);
    CHECK(blade->mesh.indices.size() == 6);
    CHECK(blade->mesh.vertices[1].position.x == doctest::Approx(4.0f)); // its scale 2, times the M2 items' 2
    CHECK(find_extra_item_model(1000000001u));
    CHECK(find_extra_item_model(1000000002u));
    CHECK_FALSE(find_extra_item_model(1000000003u)); // its model is missing: logged, nothing
    CHECK_FALSE(find_extra_item_model(1000000004u));
    CHECK_FALSE(find_extra_item_model(63u));         // only an items/IT63.m2ref
    CHECK_FALSE(find_extra_item_model(64u));         // no m2model: the game's model is kept
    CHECK(has_extra_item_model(1000000000u));
    CHECK_FALSE(has_extra_item_model(1000000003u));
    CHECK_FALSE(has_extra_item_model(64u));
    // Each model is read once for the pack: gone from the folder, it is still there until the pack is set again.
    std::filesystem::remove(items / "sword.m2");
    CHECK(has_extra_item_model(1000000000u));
    CHECK(find_extra_item_model(1000000001u));
    write_bytes(items / "sword.m2", make_m2(crate()));
    // The texture the model names, from the file of that name in m2/.
    CHECK(read_extra_item_file("World\\Crates\\Crate.blp") == test::mpq_bytes("BLP2 item texture"));
    CHECK_FALSE(read_extra_item_file("World\\Crates\\Other.blp"));

    // kind steers the game's rules for the number; without one they decide as before.
    CHECK(extra_held_kind(1000000000u) == HeldKind::Blade);
    CHECK(game::held_type(1000000000u) == 2);
    CHECK(game::held_type(1000000001u) == 3);
    CHECK(game::is_shield_model(1000000001u, nullptr));
    CHECK_FALSE(game::is_shield_model(1000000000u, nullptr));
    CHECK(game::held_type(1000000002u) == 1);
    CHECK(game::held_type(5u) == 2);
    CHECK(game::is_shield_model(200u, nullptr));
    CHECK_FALSE(game::is_shield_model(63u, nullptr)); // the IT63.m2ref's kind is not read either

    // The character library holds it as an item model of that number, its texture read through the source.
    CharacterLibrary lib;
    CHECK(lib.has_item(1000000000u));
    const auto held = lib.item_mesh(1000000000u);
    REQUIRE(held);
    CHECK(held->eqg);
    CHECK(held->mesh.indices.size() == 6);
    CHECK(held->mesh.vertices[0].weights == glm::vec4(1, 0, 0, 0));
    CHECK(lib.read_file("World\\Crates\\Crate.blp") == test::mpq_bytes("BLP2 item texture"));
    CHECK_FALSE(lib.item_mesh(1000000004u));
    CHECK_FALSE(lib.has_item(1000000004u));
    // A low number is a replacement of the game's model of it.
    write_text(items / "EQ_Item_Model_Overrides.TXT", "[model 63]\nm2model = sword.m2\nkind = shield\n");
    texture_overrides().set_folder({});
    texture_overrides().set_folder(dir.path());
    CharacterLibrary replaced;
    CHECK(replaced.has_item(63u));
    REQUIRE(replaced.item_mesh(63u));
    CHECK(replaced.item_mesh(63u)->eqg);
    CHECK(game::is_shield_model(63u, nullptr));
    CHECK_FALSE(find_extra_item_model(1000000000u)); // the file was read again

    // Another pack (here none): nothing is supplied.
    texture_overrides().set_folder({});
    CHECK_FALSE(find_extra_item_model(63u));
    CHECK(extra_held_kind(63u) == HeldKind::Default);
    CHECK_FALSE(game::is_shield_model(1000000001u, nullptr));
}

TEST_CASE("M2: a look tried in game has a number of its own, read as a block's keys, and keeps it") {
    REQUIRE(register_m2_models());
    test::ScratchDir dir("m2_tried_items");
    const auto items = dir.path() / "m2";
    write_bytes(items / "sword.m2", make_m2(crate()));
    write_bytes(items / "sword00.skin", crate_skin({batch(0, 0, 0)}));
    texture_overrides().set_folder(dir.path());
    // A pack with no item blocks of its own: the tried look draws all the same.
    std::string why;
    const std::uint32_t a = try_extra_item_look("m2model = sword.m2\nscale = 2\nkind = shield\n", &why);
    REQUIRE(a >= kFirstTriedItemModel);
    const auto mesh = find_extra_item_model(a);
    REQUIRE(mesh);
    CHECK(mesh->mesh.name == "IT" + std::to_string(a));
    CHECK(mesh->mesh.vertices[1].position.x == doctest::Approx(4.0f)); // its scale times the M2 items' 2
    CHECK(extra_held_kind(a) == HeldKind::Shield);
    // Each try a number of its own: the same look tried again is not the old one's caches.
    const std::uint32_t b = try_extra_item_look("m2model = sword.m2\n", &why);
    CHECK(b > a);
    REQUIRE(find_extra_item_model(b));
    CHECK(find_extra_item_model(b)->mesh.vertices[1].position.x == doctest::Approx(2.0f));
    // Refused: a key that does not read, a look with no model, a model that is not there.
    CHECK(try_extra_item_look("m2model = sword.m2\nscale = big\n", &why) == 0);
    CHECK(why.find("scale") != std::string::npos);
    CHECK(try_extra_item_look("kind = blade\n", &why) == 0);
    CHECK(try_extra_item_look("m2model = missing.m2\n", &why) == 0);
    CHECK(why.find("did not read") != std::string::npos);
    // Kept when the pack is set again.
    texture_overrides().set_folder({});
    texture_overrides().set_folder(dir.path());
    CHECK(find_extra_item_model(a));

    // The pack's item_scale in place of the 2, times a block's own scale.
    write_text(items / "assets.txt", "item_scale = 3\n");
    write_text(items / "eq_item_model_overrides.txt", "[model 1000000020]\nm2model = sword.m2\nscale = 1.5\n");
    texture_overrides().set_folder({});
    texture_overrides().set_folder(dir.path());
    REQUIRE(find_extra_item_model(1000000020u));
    CHECK(find_extra_item_model(1000000020u)->mesh.vertices[1].position.x == doctest::Approx(4.5f));
    const std::uint32_t c = try_extra_item_look("m2model = sword.m2\n", &why);
    REQUIRE(c);
    CHECK(find_extra_item_model(c)->mesh.vertices[1].position.x == doctest::Approx(3.0f));
    texture_overrides().set_folder({});
}

TEST_CASE("M2: an item model whose archive entry is damaged is refused once for the pack, not at each lookup") {
    REQUIRE(register_m2_models());
    test::ScratchDir dir("m2_item_damaged");
    // The skin stored with a compression the reader refuses: reading it throws.
    test::MpqTestFile skin{"Item\\Broken00.skin", crate_skin({batch(0, 0, 0)}), test::MpqPack::Zlib};
    skin.mask_override = 0x01;
    write_bytes(dir.path() / "archives" / "items.MPQ",
                test::make_mpq({test::MpqTestFile{"Item\\Broken.m2", make_m2(crate())}, skin}));
    write_text(dir.path() / "m2" / "assets.txt", "mpq = archives\n");
    write_text(dir.path() / "m2" / "eq_item_model_overrides.txt", "[model 1000000006]\nm2model = Item\\Broken.m2\n"
                                                              "effect0_m2model = Spells\\Glow.mdx\n");
    texture_overrides().set_folder(dir.path());
    CHECK_FALSE(find_extra_item_model(1000000006u));
    CHECK(extra_item_glows(1000000006u).empty());
    // Logged once each; asked again, nothing more is read or logged.
    char before[4096], after[4096];
    log::copy_recent_lines(before, sizeof before);
    CHECK(std::string(before).find("Huffman") != std::string::npos);
    for (int i = 0; i < 3; ++i) {
        CHECK_FALSE(find_extra_item_model(1000000006u));
        CHECK_FALSE(has_extra_item_model(1000000006u));
        CHECK(extra_item_glows(1000000006u).empty());
    }
    log::copy_recent_lines(after, sizeof after);
    CHECK(std::string(after) == std::string(before));

    // An .m2ref naming it: refused with the reason, not by an exception.
    write_text(dir.path() / "broken.m2ref", "model = Item\\Broken.m2\n");
    std::string why;
    CHECK_FALSE(load_m2ref_file(dir.path() / "broken.m2ref", &why));
    CHECK(why.find("Huffman") != std::string::npos);
    texture_overrides().set_folder({});
}

namespace {

// A DBC table: `fields` 4-byte fields a row, the string fields as offsets str() gives.
struct TestDbc {
    std::uint32_t fields = 0;
    std::vector<std::vector<std::uint32_t>> rows;
    std::string strings = std::string(1, '\0');
    std::uint32_t str(std::string_view s) {
        const auto at = static_cast<std::uint32_t>(strings.size());
        strings += s;
        strings += '\0';
        return at;
    }
    std::vector<std::byte> bytes(std::uint32_t record_size = 0) const { return write(record_size, false, 0, 0, 0); }
    // As a Cataclysm or Mists of Pandaria .db2 (WDB2) of that build; a `max_id` other than 0 puts an index of
    // (max_id - min_id + 1) ids and string lengths before the records.
    std::vector<std::byte> wdb2(std::uint32_t build, std::uint32_t min_id = 0, std::uint32_t max_id = 0) const {
        return write(0, true, build, min_id, max_id);
    }
    std::vector<std::byte> write(std::uint32_t record_size, bool db2, std::uint32_t build, std::uint32_t min_id,
                                 std::uint32_t max_id) const {
        if (record_size == 0) record_size = fields * 4;
        ByteWriter w;
        w.bytes(std::span(reinterpret_cast<const std::byte*>(db2 ? "WDB2" : "WDBC"), 4));
        w.le(static_cast<std::uint32_t>(rows.size()));
        w.le(fields);
        w.le(record_size);
        w.le(static_cast<std::uint32_t>(strings.size()));
        if (db2) {
            w.le(0x12345678u); // the table's hash
            w.le(build);
            if (build > 12880) {
                w.le(0u); // when it was written
                w.le(min_id);
                w.le(max_id);
                w.le(0xffffffffu); // its locale
                w.le(0u);          // no copied rows
                if (max_id >= min_id && max_id != 0) w.zeros((std::size_t{max_id} - min_id + 1) * 6);
            }
        }
        // The narrow-record fixture declares more fields than fit. Keep its physical rows the
        // advertised size so the reader rejects the field count, and padding cannot wrap.
        const auto written = std::min(fields, record_size / 4);
        for (const auto& r : rows) {
            for (std::uint32_t i = 0; i < written; ++i) w.le(i < r.size() ? r[i] : 0u);
            w.zeros(record_size - written * 4);
        }
        w.bytes(std::span(reinterpret_cast<const std::byte*>(strings.data()), strings.size()));
        return w.take();
    }
};

// Adds attachments (id, bone, place) and their id lookup to a model made by make_m2.
void add_attachments(std::vector<std::byte>& b, const std::vector<M2Attachment>& attachments,
                     const std::vector<std::uint16_t>& lookup) {
    ByteWriter aw;
    for (const M2Attachment& a : attachments) {
        aw.le(a.id);
        aw.le(a.bone);
        aw.zeros(2);
        for (float f : {a.position.x, a.position.y, a.position.z}) aw.f32(f);
        aw.zeros(20); // its on / off track, not read
    }
    put_array(b, 240, static_cast<std::uint32_t>(attachments.size()), aw.take());
    ByteWriter lw;
    for (auto x : lookup) lw.le(x);
    put_array(b, 248, static_cast<std::uint32_t>(lookup.size()), lw.take());
}

} // namespace

TEST_CASE("DBC: a table's fields, strings and rows by id; damaged files refused, never read past") {
    TestDbc t;
    t.fields = 3;
    t.rows = {{7, t.str("Spells\\Glow.mdx"), 0x3fc00000u}, {9, t.str("Other"), 0}, {7, 0, 0}};
    std::string why;
    const auto table = read_dbc(t.bytes(), &why);
    REQUIRE(table);
    CHECK(table->rows() == 3);
    CHECK(table->fields() == 3);
    CHECK(table->i32(0, 0) == 7);
    CHECK(table->string(0, 1) == "Spells\\Glow.mdx");
    CHECK(table->f32(0, 2) == 1.5f);
    CHECK(table->string(1, 1) == "Other");
    CHECK(table->string(2, 1).empty()); // offset 0: the block's first, empty string
    CHECK(table->row_of(9) == 1u);
    CHECK(table->row_of(7) == 2u); // an id given twice: the last row
    CHECK_FALSE(table->row_of(8));
    CHECK(table->u32(3, 0) == 0u); // past the rows
    CHECK(table->u32(0, 3) == 0u); // past the fields
    // A record wider than its fields: the rest is skipped.
    const auto wide = read_dbc(t.bytes(16));
    REQUIRE(wide);
    CHECK(wide->string(1, 1) == "Other");
    // A string offset past the block, or a string with no NUL before the block's end.
    TestDbc odd;
    odd.fields = 2;
    odd.strings = "ab";
    odd.rows = {{1, 99}, {2, 1}};
    const auto odd_table = read_dbc(odd.bytes());
    REQUIRE(odd_table);
    CHECK(odd_table->string(0, 1).empty());
    CHECK(odd_table->string(1, 1) == "b");

    auto bytes = t.bytes();
    CHECK_FALSE(read_dbc(std::span(bytes).first(10), &why));
    CHECK(why.find("cut short") != std::string::npos);
    auto bad_magic = bytes;
    bad_magic[0] = std::byte{'X'};
    CHECK_FALSE(read_dbc(bad_magic, &why));
    const auto narrow = t.bytes(8);
    REQUIRE(narrow.size() == 20 + t.rows.size() * 8 + t.strings.size());
    CHECK_FALSE(read_dbc(narrow, &why));
    CHECK(why == "DBC records smaller than their fields");
    // Every cut and every byte changed: refused or read, never past its end (run it under HAILSTONE_SANITIZE).
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        (void)read_dbc(std::span(bytes).first(n));
        auto changed = bytes;
        changed[n] = static_cast<std::byte>(static_cast<unsigned>(changed[n]) ^ 0xffu);
        if (const auto d = read_dbc(changed))
            for (std::uint32_t r = 0; r < d->rows(); ++r)
                for (std::uint32_t f = 0; f < d->fields(); ++f) (void)d->string(r, f);
    }
}

TEST_CASE("DBC: a Cataclysm or Mists of Pandaria .db2 (WDB2) reads as a DBC table, its id index skipped") {
    TestDbc t;
    t.fields = 2;
    t.rows = {{5, t.str("Sword")}, {7, 0}};
    for (const auto& bytes : {t.wdb2(15890), t.wdb2(15890, 5, 7), t.wdb2(12340)}) {
        std::string why;
        const auto table = read_dbc(bytes, &why);
        REQUIRE_MESSAGE(table, why);
        CHECK(table->rows() == 2);
        CHECK(table->string(0, 1) == "Sword");
        CHECK(table->row_of(7) == 1u);
    }
    std::string why;
    auto bytes = t.wdb2(15890, 5, 7);
    CHECK_FALSE(read_dbc(std::span(bytes).first(bytes.size() - 1), &why)); // the sizes count the index
    CHECK(why.find("do not match") != std::string::npos);
    CHECK_FALSE(read_dbc(std::span(bytes).first(30), &why));
    CHECK(why.find("cut short") != std::string::npos);
    CHECK_FALSE(read_dbc(t.wdb2(15890, 7, 5), &why)); // ids out of order
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        (void)read_dbc(std::span(bytes).first(n));
        auto changed = bytes;
        changed[n] = static_cast<std::byte>(static_cast<unsigned>(changed[n]) ^ 0xffu);
        if (const auto d = read_dbc(changed))
            for (std::uint32_t r = 0; r < d->rows(); ++r)
                for (std::uint32_t f = 0; f < d->fields(); ++f) (void)d->string(r, f);
    }
}

TEST_CASE("M2: itemdbc from Mists of Pandaria's archives: Item.db2 for Item.dbc, ItemDisplayInfo's item visual "
          "at its 26 fields' 24") {
    test::ScratchDir dir("m2_itemdbc_mop");
    TestDbc items;
    items.fields = 8;
    items.rows = {{100, 2, 7, 0, 0, 500, 13, 0}};
    TestDbc displays;
    displays.fields = 26;
    std::vector<std::uint32_t> display(26, 0);
    display[0] = 500;
    display[1] = displays.str("Sword_Test.mdx");
    display[3] = displays.str("Sword_Test");
    display[24] = 156;
    display[25] = 9; // its particle colour
    displays.rows = {display};
    TestDbc visuals;
    visuals.fields = 6;
    visuals.rows = {{156, 11, 0, 0, 0, 0}};
    TestDbc effects;
    effects.fields = 2;
    effects.rows = {{11, effects.str("Spells\\Glow.mdx")}};
    const auto archives = dir.path() / "archives";
    write_bytes(archives / "items.MPQ",
                test::make_mpq({test::MpqTestFile{"DBFilesClient\\Item.db2", items.wdb2(15890, 100, 100)},
                                test::MpqTestFile{"DBFilesClient\\ItemDisplayInfo.dbc", displays.bytes()},
                                test::MpqTestFile{"DBFilesClient\\ItemVisuals.dbc", visuals.bytes()},
                                test::MpqTestFile{"DBFilesClient\\ItemVisualEffects.dbc", effects.bytes()}}));
    set_mpq_folder(archives);
    const auto set = mpq_archives();
    REQUIRE(set);
    std::vector<std::string> problems;
    const auto tables = ItemDbcTables::read(*set, &problems);
    CHECK(problems.empty());
    const auto held = tables.held_entries();
    REQUIRE(held.size() == 1);
    CHECK(held[0].look.m2model == "Item\\ObjectComponents\\Weapon\\Sword_Test.m2");
    CHECK(held[0].item_visual == 156);
    CHECK(held[0].look.effects[0].m2model == "Spells\\Glow.m2");
    close_mpq_archives(); // (both settings let go: the scratch folder is removed next)
}

TEST_CASE("M2: attachments and their id lookup; a table's .mdx name as the .m2") {
    auto bytes = make_m2(crate());
    add_attachments(bytes, {{0, 0, {1, 0, 0}}, {4, 0, {0, 0, 2}}}, {0, 0xffff, 0xffff, 0xffff, 1});
    std::string why;
    const auto model = read_m2(bytes, &why);
    REQUIRE(model);
    CHECK(model->attachment_error.empty());
    REQUIRE(model->attachments.size() == 2);
    REQUIRE(m2_attachment(*model, 0));
    CHECK(m2_attachment(*model, 0)->position == glm::vec3(1, 0, 0));
    REQUIRE(m2_attachment(*model, 4));
    CHECK(m2_attachment(*model, 4)->id == 4u);
    CHECK_FALSE(m2_attachment(*model, 1)); // 0xffff: none
    CHECK_FALSE(m2_attachment(*model, 5)); // past the lookup
    // A model without them has none.
    CHECK(read_m2(make_m2(crate()))->attachments.empty());
    // Damaged ones leave the rest of the model.
    auto broken = make_m2(crate());
    put32(broken, 240, 5);
    put32(broken, 244, 0xfffffff0u);
    const auto kept = read_m2(broken, &why);
    REQUIRE(kept);
    CHECK(kept->attachments.empty());
    CHECK_FALSE(kept->attachment_error.empty());

    CHECK(m2_file_name("Spells\\Glow.mdx") == "Spells\\Glow.m2");
    CHECK(m2_file_name("Spells\\Glow.MDL") == "Spells\\Glow.m2");
    CHECK(m2_file_name("Spells\\Glow.m2") == "Spells\\Glow.m2");
    CHECK(m2_file_name("Spells.d\\Glow") == "Spells.d\\Glow");
}

TEST_CASE("M2: itemdbc: the archive folder's Item, ItemDisplayInfo and item visual tables, item_visuals.txt over "
          "them, and the glows on the model's attachments") {
    REQUIRE(register_m2_models());
    test::ScratchDir dir("m2_itemdbc");

    // Item.dbc: id, class, subclass, sound, material, display, inventory type, sheathe type.
    TestDbc items;
    items.fields = 8;
    items.rows = {{100, 2, 7, 0, 0, 500, 13, 0},  // a one-handed sword
                  {101, 4, 6, 0, 0, 501, 14, 0},  // a shield
                  {102, 4, 1, 0, 0, 500, 5, 0},   // a chest: not held
                  {103, 2, 4, 0, 0, 999, 21, 0}}; // a mace whose display is missing
    // ItemDisplayInfo.dbc: 25 fields; the first model name 1, its texture 3, the item visual 23.
    TestDbc displays;
    displays.fields = 25;
    std::vector<std::uint32_t> sword_display(25, 0), shield_display(25, 0);
    sword_display[0] = 500;
    sword_display[1] = displays.str("Sword_Test.mdx");
    sword_display[3] = displays.str("Sword_Test");
    sword_display[23] = 156;
    shield_display[0] = 501;
    shield_display[1] = displays.str("Shield_Test.mdx");
    displays.rows = {sword_display, shield_display};
    TestDbc visuals;
    visuals.fields = 6;
    visuals.rows = {{156, 11, 0, 0, 0, 12}};
    TestDbc effects;
    effects.fields = 2;
    effects.rows = {{11, effects.str("Spells\\Glow.mdx")}, {12, effects.str("Spells\\Spark.mdl")}};
    auto sword = make_m2(crate());
    add_attachments(sword, {{0, 0, {1, 0, 0}}, {4, 0, {0, 0, 2}}}, {0, 0xffff, 0xffff, 0xffff, 1});
    const auto archives = dir.path() / "archives";
    write_bytes(archives / "items.MPQ",
                test::make_mpq({test::MpqTestFile{"DBFilesClient\\Item.dbc", items.bytes()},
                                test::MpqTestFile{"DBFilesClient\\ItemDisplayInfo.dbc", displays.bytes()},
                                test::MpqTestFile{"DBFilesClient\\ItemVisuals.dbc", visuals.bytes()},
                                test::MpqTestFile{"DBFilesClient\\ItemVisualEffects.dbc", effects.bytes()},
                                test::MpqTestFile{"Item\\ObjectComponents\\Weapon\\Sword_Test.m2", sword},
                                test::MpqTestFile{"Item\\ObjectComponents\\Weapon\\Sword_Test00.skin",
                                                  crate_skin({batch(0, 0, 0)})}}));
    set_mpq_folder(archives);

    // The tables as m2items reads them.
    {
        const auto set = mpq_archives();
        REQUIRE(set);
        std::vector<std::string> problems;
        const auto tables = ItemDbcTables::read(*set, &problems);
        CHECK(problems.empty());
        auto held = tables.held_entries();
        REQUIRE(held.size() == 2); // the chest is not held; the mace has no display
        CHECK(held[0].itemdbc == 100);
        CHECK(held[0].look.m2model == "Item\\ObjectComponents\\Weapon\\Sword_Test.m2");
        CHECK(held[0].look.m2texture == "Item\\ObjectComponents\\Weapon\\Sword_Test.blp");
        CHECK(held[0].look.kind == HeldKind::Blade);
        CHECK(held[0].item_visual == 156);
        CHECK(held[0].look.effects[0].m2model == "Spells\\Glow.m2");
        CHECK(held[0].look.effects[4].m2model == "Spells\\Spark.m2");
        CHECK(held[1].look.m2model == "Item\\ObjectComponents\\Shield\\Shield_Test.m2");
        CHECK(held[1].look.m2texture.empty());
        CHECK(held[1].look.kind == HeldKind::Shield);
        CHECK_FALSE(tables.entry(102));
        // item_visuals.txt as m2items writes it reads back as the same looks.
        CHECK_FALSE(held[0].attachment_points);
        read_attachment_points(*set, held);
        REQUIRE(held[0].attachment_points);
        CHECK(*held[0].attachment_points == std::vector<std::uint32_t>{0, 4});
        CHECK_FALSE(held[1].attachment_points); // the shield's model is not in the archives
        CHECK(held[1].model_missing);
        const std::string text = write_item_visuals(held);
        CHECK(text.find("[itemdbc 100]\n# Sword_Test (display 500, class 2 subclass 7, inventory type 13, item visual "
                        "156)\n# attachment points: 0, 4\n") != std::string::npos);
        CHECK(text.find("# attachment points: unknown, the model is not in the archive folder\n") != std::string::npos);
        std::vector<std::string> read_problems;
        const auto back = parse_item_visuals(text, &read_problems);
        CHECK(read_problems.empty());
        REQUIRE(back.size() == 2);
        CHECK(back[0].look.m2model == held[0].look.m2model);
        CHECK(back[0].look.effects[4].m2model == held[0].look.effects[4].m2model);
        CHECK(back[1].look.kind == HeldKind::Shield);
    }

    const auto m2 = dir.path() / "m2";
    write_text(m2 / "eq_item_model_overrides.txt", "[model 1000000000]\n"
                                                   "itemdbc = 100\n"
                                                   "scale = 2\n"
                                                   "effect4_scale = 3\n"
                                                   "[model 1000000001]\n"
                                                   "itemdbc = 100\n"
                                                   "effect0_m2model = none\n"
                                                   "effect1_m2model = Spells\\Other.m2\n" // no attachment 1
                                                   "[model 1000000002]\n"
                                                   "itemdbc = 200\n" // item_visuals.txt's
                                                   "[model 63]\n"     // the game's own model: at its origin
                                                   "effect0_m2model = Spells\\Glow.mdx\n"
                                                   "offset = 0 0 1\n"
                                                   "[model 1000000003]\n"
                                                   "itemdbc = 999\n");
    write_text(m2 / "item_visuals.txt", "[itemdbc 200]\n"
                                        "m2model = Item\\ObjectComponents\\Weapon\\Sword_Test.m2\n"
                                        "kind = whip\n"
                                        "effect0_m2model = Spells\\Whip.m2\n");
    write_text(m2 / "assets.txt", "mpq = " + path_utf8(archives) + "\n");
    texture_overrides().set_folder(dir.path());

    const auto blade = find_extra_item_model(1000000000u);
    REQUIRE(blade);
    CHECK(blade->mesh.vertices[1].position.x == doctest::Approx(4.0f)); // its scale 2, times the M2 items' 2
    CHECK(extra_held_kind(1000000000u) == HeldKind::Blade);
    const auto glows = extra_item_glows(1000000000u);
    REQUIRE(glows.size() == 2);
    CHECK(glows[0].model == "Spells\\Glow.m2");
    CHECK(glows[0].position == glm::vec3(4, 0, 0)); // attachment 0, scaled with the model
    CHECK(glows[0].scale == 4.0f);
    CHECK(glows[1].model == "Spells\\Spark.m2");
    CHECK(glows[1].position == glm::vec3(0, 0, 8));
    CHECK(glows[1].scale == 12.0f);
    // Slot 0 dropped; slot 1's model has no attachment 1 to go on: only slot 4's.
    const auto some = extra_item_glows(1000000001u);
    REQUIRE(some.size() == 1);
    CHECK(some[0].model == "Spells\\Spark.m2");
    // item_visuals.txt's block, which the archive folder's tables do not have.
    CHECK(find_extra_item_model(1000000002u));
    CHECK(extra_held_kind(1000000002u) == HeldKind::Whip);
    REQUIRE(extra_item_glows(1000000002u).size() == 1);
    CHECK(extra_item_glows(1000000002u)[0].model == "Spells\\Whip.m2");
    // The game's model keeps its mesh (none here) and gains the glow at its origin, moved by the offset.
    CHECK_FALSE(find_extra_item_model(63u));
    const auto own = extra_item_glows(63u);
    REQUIRE(own.size() == 1);
    CHECK(own[0].model == "Spells\\Glow.m2");
    CHECK(own[0].position == glm::vec3(0, 0, 1));
    // An itemdbc neither has: no model (logged).
    CHECK_FALSE(find_extra_item_model(1000000003u));
    CHECK(extra_item_glows(1000000003u).empty());
    for (const ItemGlow& g : extra_item_glows(1000000000u)) CHECK_FALSE(g.own); // the sword has no posed parts

    // A library's item mesh carries its glows.
    CharacterLibrary lib;
    const auto item = lib.item_mesh(1000000000u);
    REQUIRE(item);
    CHECK(item->glows.size() == 2);

    texture_overrides().set_folder({});
    close_mpq_archives(); // (both settings let go: the scratch folder is removed next)
    CHECK(extra_item_glows(1000000000u).empty());
}

namespace {

// ---- animation ----

// Appends `data` to `b` (aligned to 16) and gives its offset.
std::uint32_t place(std::vector<std::byte>& b, const std::vector<std::byte>& data) {
    while (b.size() % 16) b.push_back(std::byte{0});
    const auto at = static_cast<std::uint32_t>(b.size());
    b.insert(b.end(), data.begin(), data.end());
    return at;
}

std::array<std::uint16_t, 4> comp_quat(glm::quat q) {
    std::array<std::uint16_t, 4> out{};
    const float c[4] = {q.x, q.y, q.z, q.w};
    for (int i = 0; i < 4; ++i)
        out[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(std::lround((c[i] + 1.0f) * 32767.5f));
    return out;
}

// One sequence's keys of a test track: times and the stored values' bytes (a value, or value, in and out tangents
// a key), in the model or in the .anim file.
struct TestKeys {
    std::vector<std::uint32_t> times;
    std::vector<std::byte> values;
    std::uint32_t value_count = 0;
    bool in_anim = false;
};
struct TestTrack {
    std::uint16_t interpolation = 0;
    std::int16_t global_sequence = -1;
    std::vector<TestKeys> sequences;
};

std::vector<std::byte> vec3_bytes(std::initializer_list<glm::vec3> vs) {
    ByteWriter w;
    for (const glm::vec3& v : vs)
        for (float f : {v.x, v.y, v.z}) w.f32(f);
    return w.take();
}
std::vector<std::byte> quat_bytes(std::initializer_list<glm::quat> qs) {
    ByteWriter w;
    for (const glm::quat& q : qs)
        for (auto c : comp_quat(q)) w.le(c);
    return w.take();
}

// Writes a track's 20 bytes into `rec` at `field`, its arrays into the model `b` and the keys kept in an .anim file
// into `anim`.
void put_track(std::vector<std::byte>& b, std::vector<std::byte>& anim, std::vector<std::byte>& rec, std::size_t field,
               const TestTrack& t) {
    ByteWriter times_outer, values_outer;
    for (const TestKeys& k : t.sequences) {
        ByteWriter tw;
        for (auto x : k.times) tw.le(x);
        auto& dest = k.in_anim ? anim : b;
        const std::uint32_t to = k.times.empty() ? 0 : place(dest, tw.take());
        const std::uint32_t vo = k.values.empty() ? 0 : place(dest, k.values);
        times_outer.le(static_cast<std::uint32_t>(k.times.size()));
        times_outer.le(to);
        values_outer.le(k.value_count);
        values_outer.le(vo);
    }
    const auto n = static_cast<std::uint32_t>(t.sequences.size());
    const std::uint32_t to = n ? place(b, times_outer.take()) : 0;
    const std::uint32_t vo = n ? place(b, values_outer.take()) : 0;
    ByteWriter w;
    w.le(t.interpolation);
    w.le(t.global_sequence);
    w.le(n);
    w.le(to);
    w.le(n);
    w.le(vo);
    const auto bytes = w.take();
    std::copy(bytes.begin(), bytes.end(), rec.begin() + static_cast<std::ptrdiff_t>(field));
}

struct TestBone {
    std::int16_t parent = -1;
    glm::vec3 pivot{0.0f};
    TestTrack translation, rotation, scale;
};

// Adds global loops, sequences and bones to a model made by make_m2; the .anim file's bytes go to `anim`.
void add_animation(std::vector<std::byte>& b, std::vector<std::byte>& anim, const std::vector<std::uint32_t>& loops,
                   const std::vector<M2Sequence>& sequences, const std::vector<TestBone>& bones) {
    ByteWriter lw;
    for (auto x : loops) lw.le(x);
    put_array(b, 20, static_cast<std::uint32_t>(loops.size()), lw.take());
    ByteWriter sw;
    for (const M2Sequence& s : sequences) {
        sw.le(s.id);
        sw.le(s.variation);
        sw.le(s.duration);
        sw.f32(s.move_speed);
        sw.le(s.flags);
        sw.le(s.frequency);
        sw.zeros(2);
        sw.le(s.replay_min);
        sw.le(s.replay_max);
        sw.le(s.blend_time);
        for (float f : {s.bounds_min.x, s.bounds_min.y, s.bounds_min.z, s.bounds_max.x, s.bounds_max.y, s.bounds_max.z,
                        s.bounds_radius})
            sw.f32(f);
        sw.le(s.next_variation);
        sw.le(s.alias_next);
    }
    put_array(b, 28, static_cast<std::uint32_t>(sequences.size()), sw.take());
    std::vector<std::vector<std::byte>> records;
    for (const TestBone& x : bones) {
        std::vector<std::byte> rec(88);
        ByteWriter head;
        head.le(std::int32_t{-1});
        head.le(std::uint32_t{0});
        head.le(x.parent);
        head.le(std::uint16_t{0});
        head.zeros(4);
        const auto h = head.take();
        std::copy(h.begin(), h.end(), rec.begin());
        put_track(b, anim, rec, 16, x.translation);
        put_track(b, anim, rec, 36, x.rotation);
        put_track(b, anim, rec, 56, x.scale);
        const auto p = vec3_bytes({x.pivot});
        std::copy(p.begin(), p.end(), rec.begin() + 76);
        records.push_back(std::move(rec));
    }
    std::vector<std::byte> all;
    for (const auto& r : records) all.insert(all.end(), r.begin(), r.end());
    put_array(b, 44, static_cast<std::uint32_t>(bones.size()), all);
}

glm::quat about_z(float degrees) { return glm::angleAxis(glm::radians(degrees), glm::vec3(0, 0, 1)); }

M2Sequence test_sequence(std::uint16_t id, std::uint32_t duration, std::uint32_t flags, std::uint16_t alias = 0) {
    M2Sequence s;
    s.id = id;
    s.duration = duration;
    s.flags = flags;
    s.alias_next = alias;
    return s;
}

} // namespace

TEST_CASE("M2: animation: sequences, bones, tracks in the model and in an .anim file, and poses") {
    // Sequences: 0 in the model (stand, 1 s); 1 in Crate0004-00.anim (walk); 2 an alias of 0.
    const std::vector<M2Sequence> seqs = {test_sequence(0, 1000, 0x20), test_sequence(4, 1000, 0),
                                          test_sequence(5, 500, 0x40, 0)};
    TestBone root;
    // Turns a quarter about z over sequence 0; half a turn in sequence 1 (in the .anim file).
    root.rotation.interpolation = 1;
    root.rotation.sequences = {{{0, 1000}, quat_bytes({about_z(0), about_z(90)}), 2},
                               {{0}, quat_bytes({about_z(180)}), 1, true},
                               {}};
    // Rises 2 over the 500 ms global sequence 0, whatever sequence plays.
    root.translation.interpolation = 1;
    root.translation.global_sequence = 0;
    root.translation.sequences = {{{0, 500}, vec3_bytes({{0, 0, 0}, {0, 0, 2}}), 2}};
    TestBone child;
    child.parent = 0;
    child.pivot = {1, 0, 0};
    // Hermite with flat tangents: from 1 to 3, 2 halfway. Its times start with one out of order, which is dropped.
    child.scale.interpolation = 3;
    child.scale.sequences = {{{900, 0, 1000},
                              vec3_bytes({{9, 9, 9}, {0, 0, 0}, {0, 0, 0}, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, {3, 3, 3},
                                          {0, 0, 0}, {0, 0, 0}}),
                              3}};
    auto bytes = make_m2(crate());
    std::vector<std::byte> anim;
    add_animation(bytes, anim, {500}, seqs, {root, child});

    std::string why;
    auto m = read_m2(bytes, &why);
    REQUIRE_MESSAGE(m, why);
    REQUIRE_MESSAGE(m->animation_error.empty(), m->animation_error);
    REQUIRE(m->sequences.size() == 3);
    CHECK(m->sequences[0].in_model());
    CHECK_FALSE(m->sequences[1].in_model());
    CHECK(m->sequences[2].alias());
    CHECK(m->global_loops == std::vector<std::uint32_t>{500});
    REQUIRE(m->bones.size() == 2);
    CHECK(m->bones[1].parent == 0);
    CHECK(m->bones[1].pivot == glm::vec3(1, 0, 0));
    CHECK(m->bones[0].rotation.animated());
    CHECK_FALSE(m->bones[1].rotation.animated());
    CHECK(m->trimmed_tracks == 1);
    CHECK(m->bones[1].scale.sequences[0].times == std::vector<std::uint32_t>{0, 1000});
    CHECK(m2_anim_name("Creature\\Crate\\Crate.m2", m->sequences[1]) == "Creature\\Crate\\Crate0004-00.anim");
    CHECK(m2_keyed_sequence(*m, 2) == 0);

    // Linear rotation: an eighth of a turn halfway (the client's nlerp; the same as a slerp here at the midpoint).
    const glm::quat half = m2_sample(m->bones[0].rotation, *m, 0, 500, 0, glm::quat(1, 0, 0, 0));
    CHECK(glm::angle(half) == doctest::Approx(glm::radians(45.0f)).epsilon(1e-3));
    // Before the first key, the first; after the last, the last; the alias plays sequence 0.
    CHECK(glm::angle(m2_sample(m->bones[0].rotation, *m, 0, 5000, 0, glm::quat(1, 0, 0, 0))) ==
          doctest::Approx(glm::radians(90.0f)).epsilon(1e-3));
    CHECK(glm::angle(m2_sample(m->bones[0].rotation, *m, 2, 500, 0, glm::quat(1, 0, 0, 0))) ==
          doctest::Approx(glm::radians(45.0f)).epsilon(1e-3));
    // The global sequence keeps its own clock: 250 ms in, and 750 ms (once round) the same.
    CHECK(m2_sample(m->bones[0].translation, *m, 1, 0, 250, glm::vec3(0)).z == doctest::Approx(1.0f));
    CHECK(m2_sample(m->bones[0].translation, *m, 0, 900, 750, glm::vec3(0)).z == doctest::Approx(1.0f));
    // Hermite with flat tangents.
    CHECK(m2_sample(m->bones[1].scale, *m, 0, 500, 0, glm::vec3(1)).x == doctest::Approx(2.0f));
    // A sequence past a track's list plays its first.
    CHECK(m2_sample(m->bones[1].scale, *m, 1, 500, 0, glm::vec3(1)).x == doctest::Approx(2.0f));

    // Sequence 1's keys are not read until its file is: the rest value until then.
    CHECK(glm::angle(m2_sample(m->bones[0].rotation, *m, 1, 0, 0, glm::quat(1, 0, 0, 0))) == doctest::Approx(0.0f));
    std::vector<std::byte> short_anim(anim.begin(), anim.begin() + 4);
    CHECK_FALSE(read_m2_anim(*m, 1, short_anim, &why));
    CHECK(why.find("past the end") != std::string::npos);
    REQUIRE_MESSAGE(read_m2_anim(*m, 1, anim, &why), why);
    CHECK(glm::angle(m2_sample(m->bones[0].rotation, *m, 1, 0, 0, glm::quat(1, 0, 0, 0))) ==
          doctest::Approx(glm::radians(180.0f)).epsilon(1e-3));
    CHECK(read_m2_anim(*m, 0, {}, &why)); // in the model: nothing to read
    CHECK_FALSE(read_m2_anim(*m, 7, anim, &why));

    // An .anim made for another model: its keys fit the file but read as nonsense (1e30, NaN), refused, the sequence
    // at rest; a part moved far off (1e12, as a reference model's own keys do) reads.
    for (const auto& [bad, reads] : {std::pair{1e30f, false}, std::pair{std::numeric_limits<float>::quiet_NaN(), false},
                                     std::pair{1e12f, true}}) {
        TestBone far;
        far.translation.interpolation = 1;
        far.translation.sequences = {{}, {{0}, vec3_bytes({{0, 0, bad}}), 1, true}, {}};
        auto far_bytes = make_m2(crate());
        std::vector<std::byte> far_anim;
        add_animation(far_bytes, far_anim, {500}, seqs, {far});
        auto fm = read_m2(far_bytes, &why);
        REQUIRE_MESSAGE(fm, why);
        CHECK(read_m2_anim(*fm, 1, far_anim, &why) == reads);
        if (!reads) CHECK(why.find("out of range") != std::string::npos);
        CHECK(m2_sample(fm->bones[0].translation, *fm, 1, 0, 0, glm::vec3(0)).z == (reads ? bad : 0.0f));
    }

    // The pose: the child turns with its parent about the parent's pivot (the origin) and scales about its own.
    // Sequence 0 at its end, global time 0: the root a quarter turn about z; the child scaled 3 about (1, 0, 0).
    const auto pose = m2_pose(*m, 0, 1000, 0);
    REQUIRE(pose.size() == 2);
    const glm::vec3 p = glm::vec3(pose[1] * glm::vec4(2, 0, 0, 1)); // 1 past the child's pivot: 3 past, then turned
    CHECK(std::abs(p.x) < 1e-3f); // to the 16-bit keys' precision
    CHECK(p.y == doctest::Approx(4.0f).epsilon(1e-3));
    M2Vertex v;
    v.position = {2, 0, 0};
    v.bone_indices = {1, 0, 0, 0};
    v.bone_weights = {255, 0, 0, 0};
    CHECK(m2_skin_vertex(v, pose).position.y == doctest::Approx(4.0f).epsilon(1e-3));
    v.bone_weights = {0, 0, 0, 0}; // no weight: left where it is
    CHECK(m2_skin_vertex(v, pose).position == glm::vec3(2, 0, 0));
}

namespace {

template <class T>
void keyed(M2Track<T>& track, std::vector<std::uint32_t> times, std::vector<T> values) {
    track.interpolation = M2Track<T>::kLinear;
    typename M2Track<T>::Keys k;
    k.time_count = static_cast<std::uint32_t>(times.size());
    k.value_count = static_cast<std::uint32_t>(values.size());
    k.times = std::move(times);
    k.values = std::move(values);
    k.loaded = true;
    track.sequences = {std::move(k)};
}

} // namespace

TEST_CASE("M2: a pose made into a buffer, with its bones in any order; a still model; a position skinned alone") {
    // A root turning a quarter about z, and its child growing to 3 about (1, 0, 0): first in order, then the child
    // first, its parent after it.
    M2Bone root, child;
    keyed(root.rotation, {0, 1000}, {about_z(0), about_z(90)});
    child.pivot = {1, 0, 0};
    keyed(child.scale, {0, 1000}, {glm::vec3(1), glm::vec3(3)});
    M2Model in_order, reversed;
    in_order.sequences = reversed.sequences = {test_sequence(0, 1000, 0x20)};
    child.parent = 0;
    in_order.bones = {root, child};
    child.parent = 1;
    reversed.bones = {child, root};

    const auto pose = m2_pose(in_order, 0, 500);
    REQUIRE(pose.size() == 2);
    std::vector<glm::mat4> buffer(5, glm::mat4(2.0f)); // the wrong size, and stale
    m2_pose(in_order, 0, 500, 0, nullptr, buffer);
    CHECK(buffer == pose);
    m2_pose(reversed, 0, 500, 0, nullptr, buffer);
    REQUIRE(buffer.size() == 2);
    CHECK(buffer[0] == pose[1]);
    CHECK(buffer[1] == pose[0]);
    // A bone its own parent is taken as a root.
    M2Model looped = in_order;
    looped.bones[1].parent = 1;
    looped.bones.resize(2);
    M2Model alone = looped;
    alone.bones[1].parent = -1;
    CHECK(m2_pose(looped, 0, 500)[1] == m2_pose(alone, 0, 500)[1]);

    // A position skinned alone is m2_skin_vertex's.
    M2Vertex v;
    v.position = {2, 0.5f, 1};
    v.normal = {0, 1, 0};
    v.bone_indices = {0, 1, 0, 0};
    v.bone_weights = {128, 127, 0, 0};
    CHECK(m2_skin_position(v, pose) == m2_skin_vertex(v, pose).position);
    v.bone_weights = {0, 0, 0, 0};
    CHECK(m2_skin_position(v, pose) == v.position);
    v.bone_indices = {7, 0, 0, 0}; // a bone past the list
    v.bone_weights = {255, 0, 0, 0};
    CHECK(m2_skin_position(v, pose) == v.position);

    // Still: no bone a billboard, and no track of more than one key.
    CHECK_FALSE(m2_still(in_order));
    CHECK(m2_still(M2Model{}));
    M2Model still;
    still.bones.resize(1);
    keyed(still.bones[0].translation, {0}, {glm::vec3(0, 0, 1)});
    CHECK(m2_still(still));
    still.bones[0].flags = 0x8;
    CHECK_FALSE(m2_still(still));
}

TEST_CASE("M2: a crafted file's long parent chain and parent loops pose and test without running the stack out") {
    // 30000 bones, each the child of the next, the last a turning root: each bone's parent after it, the slow way.
    constexpr std::size_t count = 30000;
    M2Model chain;
    chain.sequences = {test_sequence(0, 1000, 0x20)};
    chain.bones.resize(count);
    for (std::size_t i = 0; i + 1 < count; ++i) chain.bones[i].parent = static_cast<std::int16_t>(i + 1);
    keyed(chain.bones[count - 1].rotation, {0, 1000}, {about_z(0), about_z(90)});
    const auto pose = m2_pose(chain, 0, 500);
    REQUIRE(pose.size() == count);
    CHECK(pose[0] == pose[count - 1]); // the bones between are still: the root's turn carried down
    CHECK(pose[0] != glm::mat4(1.0f));

    // Its first bone's batch moves for the root's sake; still, it does not.
    M2Model skinned = chain;
    skinned.vertices.resize(3);
    for (auto& v : skinned.vertices) v.bone_weights = {255, 0, 0, 0};
    M2Skin skin;
    skin.vertices = {0, 1, 2};
    skin.indices = {0, 1, 2};
    skin.sections.push_back({0, 0, 3, 0, 3});
    skin.batches.emplace_back();
    CHECK(m2_posed_batch(skinned, skin, skin.batches[0]));
    skinned.bones[count - 1].rotation.sequences.clear();
    CHECK_FALSE(m2_posed_batch(skinned, skin, skin.batches[0]));

    // A loop of three bones: each taken as a root where the loop closes, the same as before; a still loop is still,
    // and a turning bone in it moves the rest.
    M2Model loop;
    loop.sequences = chain.sequences;
    loop.bones.resize(3);
    loop.bones[0].parent = 1;
    loop.bones[1].parent = 2;
    loop.bones[2].parent = 0;
    keyed(loop.bones[1].rotation, {0, 1000}, {about_z(0), about_z(90)});
    const auto looped = m2_pose(loop, 0, 500);
    REQUIRE(looped.size() == 3);
    // Bone 0 is made first: up through 1 and 2 to 0 again, where the loop is cut, so 2's parent is taken as none.
    CHECK(looped[2] == glm::mat4(1.0f));
    CHECK(looped[1] != glm::mat4(1.0f));
    CHECK(looped[0] == looped[1]);
    M2Model still_loop = loop;
    still_loop.bones[1].rotation.sequences.clear();
    still_loop.vertices = skinned.vertices;
    CHECK_FALSE(m2_posed_batch(still_loop, skin, skin.batches[0]));
    loop.vertices = skinned.vertices;
    CHECK(m2_posed_batch(loop, skin, skin.batches[0]));
    // A parent past the list is none.
    loop.bones[2].parent = 7;
    CHECK(m2_pose(loop, 0, 500)[2] == glm::mat4(1.0f));
}

namespace {

// A model of `bones` bones whose three tracks all point at the same `sequences` entries, each at the same `keys`
// keys: kept in the model, or (`anim` given) in sequence 0's .anim file. Small, but each track decoded apart.
std::vector<std::byte> shared_keys_model(std::size_t bones, std::uint32_t sequences, std::uint32_t keys,
                                         std::vector<std::byte>* anim = nullptr) {
    auto b = make_m2(crate());
    std::vector<std::byte> anim_bytes;
    auto& dest = anim ? anim_bytes : b;
    // The keys' times, then 12 bytes a value: enough for a vec3 or a packed rotation.
    ByteWriter tw, vw;
    for (std::uint32_t i = 0; i < keys; ++i) tw.le(i);
    vw.zeros(std::size_t{keys} * 12);
    const std::uint32_t times = place(dest, tw.take());
    const std::uint32_t values = place(dest, vw.take());
    ByteWriter to, vo;
    for (std::uint32_t i = 0; i < sequences; ++i) {
        to.le(keys);
        to.le(times);
        vo.le(keys);
        vo.le(values);
    }
    const std::uint32_t outer_times = place(b, to.take());
    const std::uint32_t outer_values = place(b, vo.take());
    if (anim) {
        ByteWriter sw;
        sw.zeros(64); // one sequence, its keys in the .anim file (flags 0)
        put_array(b, 28, 1, sw.take());
        *anim = std::move(anim_bytes);
    }
    std::vector<std::byte> all;
    for (std::size_t i = 0; i < bones; ++i) {
        ByteWriter rec;
        rec.le(std::int32_t{-1});
        rec.le(std::uint32_t{0});
        rec.le(std::int16_t{-1});
        rec.le(std::uint16_t{0});
        rec.zeros(4);
        for (int t = 0; t < 3; ++t) {
            rec.le(std::uint16_t{1}); // linear
            rec.le(std::int16_t{-1});
            rec.le(sequences);
            rec.le(outer_times);
            rec.le(sequences);
            rec.le(outer_values);
        }
        rec.zeros(12); // the pivot
        const auto r = rec.take();
        all.insert(all.end(), r.begin(), r.end());
    }
    put_array(b, 44, static_cast<std::uint32_t>(bones), all);
    return b;
}

} // namespace

TEST_CASE("M2: a small file whose tracks share their keys cannot decode to more than its size allows") {
    // 600 bones, each track 64 sequences of the same 1000 keys: about 70 KiB that would decode to some 2 GB.
    const auto huge = shared_keys_model(600, 64, 1000);
    CHECK(huge.size() < 100'000);
    std::string why;
    CHECK_FALSE(read_m2(huge, &why));
    CHECK(why.find("decodes to more than its size allows") != std::string::npos);
    // A few such bones are within it, and read.
    const auto few = shared_keys_model(4, 64, 1000);
    const auto m = read_m2(few, &why);
    REQUIRE_MESSAGE(m, why);
    REQUIRE(m->bones.size() == 4);
    CHECK(m->bones[3].rotation.sequences[63].times.size() == 1000);

    // The same with the keys in an .anim file: the sequence is refused, and the model keeps its rest.
    std::vector<std::byte> anim;
    const auto lean = shared_keys_model(200, 1, 20000, &anim);
    auto am = read_m2(lean, &why);
    REQUIRE_MESSAGE(am, why);
    CHECK_FALSE(read_m2_anim(*am, 0, anim, &why));
    CHECK(why.find("decodes to more than its size allows") != std::string::npos);
    CHECK_FALSE(am->bones[0].translation.sequences[0].loaded);
    std::vector<std::byte> small_anim;
    auto sm = read_m2(shared_keys_model(2, 1, 20000, &small_anim), &why);
    REQUIRE_MESSAGE(sm, why);
    REQUIRE_MESSAGE(read_m2_anim(*sm, 0, small_anim, &why), why);
    CHECK(sm->bones[1].scale.sequences[0].times.size() == 20000);
}

TEST_CASE("M2: a model whose animation does not read keeps its mesh") {
    auto bytes = make_m2(crate());
    put32(bytes, 44, 3);              // three bones
    put32(bytes, 48, static_cast<std::uint32_t>(bytes.size() - 8)); // ... past the end
    std::string why;
    const auto m = read_m2(bytes, &why);
    REQUIRE_MESSAGE(m, why);
    CHECK(m->bones.empty());
    CHECK(m->animation_error.find("bones") != std::string::npos);
    CHECK(m->vertices.size() == 7);
}

// HAILSTONE_MPQ_DIR: a real archive folder. Every model it lists (HAILSTONE_M2_SAMPLE=<n>: n of them, spread over the
// list) reads with its skin and gives a static mesh, or none when every batch is left out. What is refused, by why and
// version, and why batches are left out are counted; a refused model fails the test, naming the first of each kind.
namespace {

// The models a real folder lists: the names ending in .m2, and the files named by number that are models (a chunked
// model's files, docs/formats/m2.md "Chunked").
std::vector<std::string> real_model_names(const MpqArchiveSet& set) {
    std::vector<std::string> names;
    for (const std::string& n : set.listed_names()) {
        std::string ext = n.size() >= 3 ? n.substr(n.size() - 3) : n;
        for (char& c : ext) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        if (ext == ".m2") {
            names.push_back(n);
        } else if (file_name_number(n)) {
            try {
                const auto bytes = set.read(n);
                const auto magic = [&](const char* m) {
                    return bytes && bytes->size() >= 4 && !std::memcmp(bytes->data(), m, 4);
                };
                if (magic("MD21") || magic("MD20")) names.push_back(n);
            } catch (const std::exception&) {
            }
        }
    }
    return names;
}

} // namespace

TEST_CASE("M2: a real archive folder's models give static meshes") {
    const char* env = std::getenv("HAILSTONE_MPQ_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_MPQ_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open(env);
    REQUIRE(set);
    const std::vector<std::string> names = real_model_names(*set);
    std::size_t sample = names.size();
    if (const char* s = std::getenv("HAILSTONE_M2_SAMPLE"); s && *s)
        sample = std::max<std::size_t>(1, std::strtoul(s, nullptr, 10));
    std::size_t meshes = 0, empty = 0, no_skin = 0;
    std::map<std::uint32_t, std::size_t> versions;
    std::map<std::string, std::pair<std::size_t, std::string>> refused, reasons; // count, first model
    const std::size_t step = std::max<std::size_t>(1, names.size() / sample);
    for (std::size_t i = 0; i < names.size(); i += step) {
        const auto m2 = set->read(names[i]);
        if (!m2) continue;
        // A chunked model's version is inside its MD21 chunk.
        const std::size_t at = m2->size() >= 16 && !std::memcmp(m2->data(), "MD21", 4) ? 12 : 4;
        if (m2->size() >= at + 4)
            ++versions[std::to_integer<std::uint32_t>((*m2)[at]) |
                       (std::to_integer<std::uint32_t>((*m2)[at + 1]) << 8)];
        auto refuse = [&](const std::string& why) {
            auto& [n, first] = refused[why];
            if (n++ == 0) first = names[i];
        };
        std::string why;
        const auto model = read_m2(*m2, &why);
        if (!model) {
            refuse(why);
            continue;
        }
        std::optional<std::vector<std::byte>> skin_bytes;
        for (const std::string& skin_name : m2_skin_names(names[i], *m2))
            if ((skin_bytes = set->read(skin_name))) break;
        if (!skin_bytes) {
            ++no_skin;
            continue;
        }
        const auto skin = read_m2_skin(*skin_bytes, &why);
        if (!skin) {
            refuse("skin: " + why);
            continue;
        }
        std::vector<std::string> skipped;
        const auto mesh = m2_static_mesh(*model, *skin, &skipped, &why);
        if (!mesh) {
            refuse("mesh: " + why);
            continue;
        }
        for (std::string s : skipped) {
            if (const auto paren = s.find(" ("); paren != std::string::npos) s.resize(paren);
            auto& [n, first] = reasons[s];
            if (n++ == 0) first = names[i];
        }
        ++(mesh->indices.empty() ? empty : meshes);
    }
    MESSAGE(meshes << " meshes, " << empty << " with every batch left out, " << no_skin << " without a skin file");
    for (const auto& [v, n] : versions) MESSAGE("version " << v << ": " << n);
    for (const auto& [why, seen] : reasons)
        MESSAGE("left out in " << seen.first << " models: " << why << " (" << seen.second << ")");
    for (const auto& [why, seen] : refused)
        FAIL_CHECK("refused " << seen.first << ": " << why << " (" << seen.second << ")");
    CHECK(meshes > 0);
}

// HAILSTONE_MPQ_DIR: every model's animation reads, its sequences kept in .anim files included, and each sequence
// posed at its start, a third, two thirds and its end keeps the model's vertices in the box the file gives that
// sequence (a little over it allowed). What does not read fails the test; poses out of their box are counted, naming
// the first of them, and fail it past 5%. HAILSTONE_M2_SAMPLE=<n>: n models, spread over the list.
TEST_CASE("M2: a real archive folder's animation reads and poses in each sequence's bounds") {
    const char* env = std::getenv("HAILSTONE_MPQ_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_MPQ_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open(env);
    REQUIRE(set);
    const std::vector<std::string> names = real_model_names(*set);
    std::size_t sample = names.size();
    if (const char* s = std::getenv("HAILSTONE_M2_SAMPLE"); s && *s)
        sample = std::max<std::size_t>(1, std::strtoul(s, nullptr, 10));
    const std::size_t step = std::max<std::size_t>(1, names.size() / sample);
    std::size_t models = 0, animated = 0, sequences = 0, external = 0, no_anim = 0, aliases = 0, poses = 0, outside = 0;
    std::size_t global_tracks = 0, spline_tracks = 0, trimmed = 0;
    std::string first_outside;
    std::map<std::string, std::pair<std::size_t, std::string>> refused;
    auto refuse = [&](const std::string& why, const std::string& name) {
        auto& [n, first] = refused[why];
        if (n++ == 0) first = name;
    };
    for (std::size_t i = 0; i < names.size(); i += step) {
        const auto bytes = set->read(names[i]);
        if (!bytes) continue;
        auto model = read_m2(*bytes, nullptr, [&](std::uint32_t id) { return set->read(file_id_name(id, "skel")); });
        if (!model) continue; // the static test counts these
        ++models;
        if (!model->animation_error.empty()) {
            refuse(model->animation_error, names[i]);
            continue;
        }
        if (model->bones.empty() || model->sequences.empty()) continue;
        ++animated;
        for (const M2Bone& b : model->bones)
            for (const auto* t : {&b.translation.global_sequence, &b.scale.global_sequence}) global_tracks += *t >= 0;
        for (const M2Bone& b : model->bones)
            spline_tracks += (b.translation.interpolation >= 2) + (b.scale.interpolation >= 2) +
                             (b.rotation.interpolation >= 2);
        for (std::size_t s = 0; s < model->sequences.size(); ++s) {
            const M2Sequence& q = model->sequences[s];
            if (q.alias()) {
                ++aliases;
                continue;
            }
            ++sequences;
            if (!q.in_model()) {
                ++external;
                const auto anim = set->read(m2_anim_name(names[i], model->anim_files, q));
                if (!anim) {
                    ++no_anim; // a sequence the folder has no file for: posed at rest
                    continue;
                }
                std::string why;
                if (!read_m2_anim(*model, s, *anim, &why)) {
                    refuse("anim: " + why, m2_anim_name(names[i], model->anim_files, q));
                    continue;
                }
            }
            const glm::vec3 size = q.bounds_max - q.bounds_min;
            const float pad = 0.1f * glm::length(size) + 0.05f;
            for (std::uint32_t t : {0u, q.duration / 3, 2 * q.duration / 3, q.duration}) {
                const auto pose = m2_pose(*model, s, t, t);
                ++poses;
                bool in = true;
                for (const M2Vertex& v : model->vertices) {
                    const glm::vec3 p = m2_skin_vertex(v, pose).position;
                    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                        glm::any(glm::lessThan(p, q.bounds_min - pad)) ||
                        glm::any(glm::greaterThan(p, q.bounds_max + pad))) {
                        in = false;
                        break;
                    }
                }
                if (!in && outside++ == 0)
                    first_outside = names[i] + " sequence " + std::to_string(s) + " (id " + std::to_string(q.id) +
                                    ") at " + std::to_string(t) + " ms";
            }
        }
        trimmed += model->trimmed_tracks;
    }
    MESSAGE(models << " models, " << animated << " with bones and sequences; " << sequences << " sequences ("
                   << external << " in .anim files, " << no_anim << " of them with no file), " << aliases
                   << " aliases; " << global_tracks << " global-sequence tracks, " << spline_tracks
                   << " spline tracks, " << trimmed << " tracks with times out of order (trimmed)");
    MESSAGE(poses << " poses, " << outside << " outside their sequence's bounds"
                  << (first_outside.empty() ? "" : ", the first " + first_outside));
    for (const auto& [why, seen] : refused)
        FAIL_CHECK("refused " << seen.first << ": " << why << " (" << seen.second << ")");
    CHECK(poses > 0);
    // 2.3% are out in a reference data folder: props and geosets a sequence keeps hidden, which the box leaves out
    // (docs/unknowns.md). Rotations taken the other way round put three times as many out. Archives made with MPQ
    // tools put more out (6.6% in one of 59), and fail here as they do on what they refuse.
    CHECK(outside * 20 < poses);
}

// HAILSTONE_MPQ_DIR: every model's particle emitters and ribbons read, and each emitter runs for three seconds of its
// first sequence (its .anim read when it has one), 30 frames a second, every particle's look finite; an emitter's
// particle model (its .mdx name as the .m2) is read and posed for each particle, its look finite too. What does not
// read fails the test. HAILSTONE_M2_SAMPLE=<n>: n models, spread over the list.
TEST_CASE("M2: a real archive folder's particle emitters and ribbons read and run") {
    const char* env = std::getenv("HAILSTONE_MPQ_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_MPQ_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open(env);
    REQUIRE(set);
    const std::vector<std::string> names = real_model_names(*set);
    std::size_t sample = names.size();
    if (const char* s = std::getenv("HAILSTONE_M2_SAMPLE"); s && *s)
        sample = std::max<std::size_t>(1, std::strtoul(s, nullptr, 10));
    const std::size_t step = std::max<std::size_t>(1, names.size() / sample);
    std::size_t models = 0, with = 0, emitters = 0, ribbons = 0, ran = 0, live = 0, looks = 0, bad = 0;
    std::size_t peak = 0, burst = 0, model_particles = 0, children = 0, ribbon_edges = 0, ribbons_live = 0;
    std::size_t particle_models_read = 0, particle_models_posed = 0;
    std::map<std::string, std::string> particle_models_missing; // its name: the emitter's model
    std::map<int, std::size_t> types, blends;
    std::string first_bad;
    std::map<std::string, std::pair<std::size_t, std::string>> refused;
    for (std::size_t i = 0; i < names.size(); i += step) {
        const auto bytes = set->read(names[i]);
        if (!bytes) continue;
        auto model = read_m2(*bytes, nullptr, [&](std::uint32_t id) { return set->read(file_id_name(id, "skel")); });
        if (!model) continue;
        ++models;
        if (!model->particle_error.empty()) {
            auto& [n, first] = refused[model->particle_error];
            if (n++ == 0) first = names[i];
            continue;
        }
        if (model->particle_emitters.empty() && model->ribbons.empty()) continue;
        ++with;
        emitters += model->particle_emitters.size();
        ribbons += model->ribbons.size();
        if (model->sequences.empty()) continue;
        if (!model->sequences[0].in_model())
            if (const auto anim = set->read(m2_anim_name(names[i], model->anim_files, model->sequences[0])))
                read_m2_anim(*model, 0, *anim);
        const std::uint32_t duration = std::max<std::uint32_t>(1, model->sequences[0].duration);
        for (std::size_t e = 0; e < model->particle_emitters.size(); ++e) {
            const M2ParticleEmitter& em = model->particle_emitters[e];
            ++types[em.emitter_type];
            ++blends[em.blend];
            burst += (em.flags & M2ParticleFlags::kBurst) != 0;
            model_particles += !em.geometry_model.empty();
            children += !em.recursion_model.empty();
            M2EmitterRun run(*model, e, static_cast<std::uint32_t>(i * 31 + e + 1));
            ++ran;
            for (int f = 0; f < 90; ++f) {
                const auto t = static_cast<std::uint32_t>(f * 1000 / 30);
                const auto pose = m2_pose(*model, 0, t % duration, t);
                run.update(1.0f / 30.0f, 0, t % duration, t, m2_emitter_matrix(em, pose));
            }
            live += run.particles().size();
            peak = std::max(peak, run.particles().size());
            if (!em.geometry_model.empty()) {
                const std::string pm_name = m2_file_name(em.geometry_model);
                const auto pm_bytes = set->read(pm_name);
                const auto pm = pm_bytes ? read_m2(*pm_bytes) : std::nullopt;
                if (!pm) {
                    particle_models_missing.emplace(pm_name, names[i]);
                } else {
                    ++particle_models_read;
                    const std::uint32_t pm_length = pm->sequences.empty() ? 0 : pm->sequences[0].duration;
                    for (const M2Particle& p : run.particles()) {
                        const auto look = run.model_look(p);
                        if (!look) continue;
                        ++particle_models_posed;
                        const auto age = static_cast<std::uint32_t>(p.age * 1000.0f);
                        const auto pose = m2_pose(*pm, 0, pm_length ? age % pm_length : 0, age);
                        for (const M2Vertex& v : pm->vertices) {
                            const glm::vec3 at = glm::vec3(look->transform *
                                                           glm::vec4(m2_skin_vertex(v, pose).position, 1.0f));
                            if (!(std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z)) && bad++ == 0)
                                first_bad = names[i] + " emitter " + std::to_string(e) + "'s model";
                        }
                    }
                }
            }
            for (const M2Particle& p : run.particles()) {
                const auto look = run.look(p);
                if (!look) continue;
                ++looks;
                const bool finite = std::isfinite(look->position.x) && std::isfinite(look->position.y) &&
                                    std::isfinite(look->position.z) && std::isfinite(look->half_size.x) &&
                                    std::isfinite(look->half_size.y) && std::isfinite(look->color.a);
                if (!finite && bad++ == 0) first_bad = names[i] + " emitter " + std::to_string(e);
            }
        }
        for (std::size_t r = 0; r < model->ribbons.size(); ++r) {
            M2RibbonRun run(*model, r);
            for (int f = 0; f < 90; ++f) {
                const auto t = static_cast<std::uint32_t>(f * 1000 / 30);
                const auto pose = m2_pose(*model, 0, t % duration, t);
                // Moving, as a swung weapon's point would.
                const glm::mat4 moved = glm::translate(glm::mat4(1.0f), glm::vec3(0.1f * static_cast<float>(f), 0, 0));
                run.update(1.0f / 30.0f, 0, t % duration, t, moved * m2_ribbon_matrix(model->ribbons[r], pose));
            }
            const auto strip = run.strip();
            ribbon_edges += strip.size();
            ribbons_live += !strip.empty();
            for (const M2RibbonEdge& e : strip) {
                const bool finite = std::isfinite(e.below.x) && std::isfinite(e.below.y) && std::isfinite(e.below.z) &&
                                    std::isfinite(e.above.x) && std::isfinite(e.above.y) &&
                                    std::isfinite(e.above.z) && std::isfinite(e.color.a);
                if (!finite && bad++ == 0) first_bad = names[i] + " ribbon " + std::to_string(r);
            }
        }
    }
    MESSAGE(models << " models, " << with << " with emitters or ribbons: " << emitters << " emitters, " << ribbons
                   << " ribbons; " << burst << " bursts, " << model_particles << " drawing models, " << children
                   << " with child emitters");
    MESSAGE(particle_models_read << " particle models read, " << particle_models_posed << " particles posed as one");
    for (const auto& [name, by] : particle_models_missing)
        FAIL_CHECK("particle model " << name << " (of " << by << ") does not read");
    for (const auto& [t, n] : types) MESSAGE("emitter type " << t << ": " << n);
    for (const auto& [b, n] : blends) MESSAGE("blend " << b << ": " << n);
    MESSAGE(ran << " run 3 s: " << live << " particles live at the end (" << peak << " at most), " << looks
                << " shown; " << ribbons_live << " ribbons with " << ribbon_edges << " edges at the end; " << bad
                << " not finite" << (first_bad.empty() ? "" : ", the first " + first_bad));
    for (const auto& [why, seen] : refused)
        FAIL_CHECK("refused " << seen.first << ": " << why << " (" << seen.second << ")");
    CHECK(bad == 0);
    CHECK(live > 0);
}

namespace {

// ---- particles ----

std::vector<std::byte> float_bytes(std::initializer_list<float> fs) {
    ByteWriter w;
    for (float f : fs) w.f32(f);
    return w.take();
}

// A track with one key at 0 in sequence 0, holding `value` (`bytes` as stored).
TestTrack constant_track(std::vector<std::byte> bytes) {
    TestTrack t;
    t.sequences = {{{0}, std::move(bytes), 1}};
    return t;
}

void put_bytes(std::vector<std::byte>& rec, std::size_t at, const std::vector<std::byte>& bytes) {
    std::copy(bytes.begin(), bytes.end(), rec.begin() + static_cast<std::ptrdiff_t>(at));
}

// A life track's two arrays into `rec` at `field`: times as fractions of 32767, values as stored.
void put_life(std::vector<std::byte>& b, std::vector<std::byte>& rec, std::size_t field,
              const std::vector<float>& times, const std::vector<std::byte>& values, std::uint32_t count) {
    ByteWriter tw;
    for (float t : times) tw.le(static_cast<std::int16_t>(std::lround(t * 32767.0f)));
    const std::uint32_t to = times.empty() ? 0 : place(b, tw.take());
    const std::uint32_t vo = values.empty() ? 0 : place(b, values);
    ByteWriter w;
    w.le(static_cast<std::uint32_t>(times.size()));
    w.le(to);
    w.le(count);
    w.le(vo);
    put_bytes(rec, field, w.take());
}

struct TestEmitter {
    std::uint32_t flags = 0;
    std::uint16_t texture = 0;
    std::optional<std::vector<std::byte>> gravity_bytes; // in place of `gravity` as a float
    std::uint8_t type = 1, blend = 4;
    float rate = 10.0f, speed = 2.0f, life = 1.0f, width = 0.0f, length = 0.0f, latitude = 0.0f;
    float twinkle_on_off = 1.0f;
    std::uint8_t visible = 1;
    float gravity = 0.0f;
    float rate_variation = 0.0f, twinkle_fps = 10.0f;
};

std::vector<std::byte> emitter_record(std::vector<std::byte>& b, std::vector<std::byte>& anim, const TestEmitter& t) {
    std::vector<std::byte> rec(476);
    ByteWriter head;
    head.le(std::uint32_t{7});  // id
    head.le(t.flags);
    for (float f : {0.5f, 0.0f, 0.25f}) head.f32(f);
    head.le(std::uint16_t{0}); // bone
    head.le(t.texture);
    put_bytes(rec, 0, head.take());
    rec[0x28] = std::byte{t.blend};
    rec[0x29] = std::byte{t.type};
    put32(rec, 0x30, 2 | (2u << 16)); // rows 2, cols 2
    put_track(b, anim, rec, 0x34, constant_track(float_bytes({t.speed})));
    put_track(b, anim, rec, 0x5c, constant_track(float_bytes({t.latitude})));
    put_track(b, anim, rec, 0x84, constant_track(t.gravity_bytes ? *t.gravity_bytes : float_bytes({t.gravity})));
    put_track(b, anim, rec, 0x98, constant_track(float_bytes({t.life})));
    put_track(b, anim, rec, 0xb0, constant_track(float_bytes({t.rate})));
    put_bytes(rec, 0xc4, float_bytes({t.rate_variation}));
    put_track(b, anim, rec, 0xc8, constant_track(float_bytes({t.width})));
    put_track(b, anim, rec, 0xdc, constant_track(float_bytes({t.length})));
    // Colour: red to green at a quarter of the life, then blue; alpha 1 to 0; scale 1 x 2 throughout.
    put_life(b, rec, 0x104, {0.0f, 0.25f, 1.0f}, vec3_bytes({{255, 0, 0}, {0, 255, 0}, {0, 0, 255}}), 3);
    ByteWriter alpha;
    alpha.le(std::int16_t{32767});
    alpha.le(std::int16_t{0});
    put_life(b, rec, 0x114, {0.0f, 1.0f}, alpha.take(), 2);
    put_life(b, rec, 0x124, {0.0f}, float_bytes({1.0f, 2.0f}), 1);
    ByteWriter tail;
    tail.f32(0.3f);           // tail length
    tail.f32(t.twinkle_fps);
    tail.f32(t.twinkle_on_off);
    tail.f32(1.0f);           // twinkle scale min
    tail.f32(1.0f);           // and max
    put_bytes(rec, 0x15c, tail.take());
    put_bytes(rec, 0x178, float_bytes({0.0f, 0.0f, 0.75f, 3.0f})); // initial spin and its variation; at 0x180, 0x184
    TestTrack vis;
    ByteWriter v;
    v.le(t.visible);
    vis.sequences = {{{0}, v.take(), 1}};
    put_track(b, anim, rec, 0x1c8, vis);
    return rec;
}

std::optional<M2Model> model_with_emitter(const TestEmitter& t, bool ribbon = false) {
    auto b = make_m2(crate());
    std::vector<std::byte> anim;
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
    const auto rec = emitter_record(b, anim, t);
    put_array(b, 296, 1, rec);
    if (ribbon) {
        std::vector<std::byte> r(176);
        put32(r, 0, 9);
        ByteWriter textures;
        textures.le(std::uint16_t{0});
        textures.le(std::uint16_t{0});
        const std::uint32_t to = place(b, textures.take());
        put32(r, 0x14, 2);
        put32(r, 0x18, to);
        put_bytes(r, 0x74, float_bytes({30.0f, 0.5f, 1.0f}));
        put_array(b, 288, 1, r);
    }
    std::string why;
    auto m = read_m2(b, &why);
    REQUIRE_MESSAGE(m, why);
    REQUIRE_MESSAGE(m->particle_error.empty(), m->particle_error);
    return m;
}

} // namespace

TEST_CASE("M2: particle emitters and ribbons read back") {
    const auto m = model_with_emitter({}, true);
    REQUIRE(m->particle_emitters.size() == 1);
    const M2ParticleEmitter& e = m->particle_emitters[0];
    CHECK(e.id == 7);
    CHECK(e.position == glm::vec3(0.5f, 0.0f, 0.25f));
    CHECK(e.blend == 4);
    CHECK(e.emitter_type == 1);
    CHECK(e.rows == 2);
    CHECK(e.cols == 2);
    CHECK(m2_first_value(e.emission_rate, 0.0f) == 10.0f);
    CHECK(m2_first_value(e.life, 0.0f) == 1.0f);
    CHECK(e.tail_length == doctest::Approx(0.3f));
    // The field after the initial spin's variation is the spin's variation, the next its rate.
    CHECK(e.spin_variation == 0.75f);
    CHECK(e.spin == 3.0f);
    CHECK(e.visibility.stored == M2Stored::UInt8);
    CHECK(m2_first_value(e.visibility, 0.0f) == 1.0f);
    REQUIRE(e.color.times.size() == 3);
    CHECK(e.color.times[1] == doctest::Approx(0.25f).epsilon(1e-4));
    // Three keys: through the middle one at its time.
    CHECK(m2_life_sample(e.color, 0.125f, glm::vec3(0)).x == doctest::Approx(127.5f).epsilon(1e-3));
    CHECK(m2_life_sample(e.color, 0.625f, glm::vec3(0)).z == doctest::Approx(127.5f).epsilon(1e-3));
    CHECK(m2_life_sample(e.alpha, 0.5f, 0.0f) == doctest::Approx(0.5f).epsilon(1e-3));
    CHECK(m2_life_sample(e.scale, 0.9f, glm::vec2(0)) == glm::vec2(1, 2));
    REQUIRE(m->ribbons.size() == 1);
    CHECK(m->ribbons[0].id == 9);
    CHECK(m->ribbons[0].textures.size() == 2);
    CHECK(m->ribbons[0].edges_per_second == 30.0f);
    CHECK(m->ribbons[0].edge_lifetime == 0.5f);
}

TEST_CASE("M2: a particle emitter emits at its rate, its particles fly, age and die") {
    const auto m = model_with_emitter({});
    M2EmitterRun run(*m, 0, 5);
    const glm::mat4 at = glm::translate(glm::mat4(1.0f), glm::vec3(10, 20, 30));
    // 10 a second at 0.1 s a frame: one a frame.
    for (int f = 0; f < 5; ++f) run.update(0.1f, 0, static_cast<std::uint32_t>(f * 100), 0, at);
    REQUIRE(run.particles().size() == 5);
    for (const M2Particle& p : run.particles()) {
        // A plane of no width, latitude 0: from the emitter's place, straight up at the speed.
        CHECK(p.position.x == doctest::Approx(10.0f));
        CHECK(p.velocity.z == doctest::Approx(2.0f));
        CHECK(p.position.z > 30.0f);
        const auto look = run.look(p);
        REQUIRE(look);
        CHECK(look->half_size == glm::vec2(1, 2)); // no variation, no twinkle
        CHECK(look->color.a > 0.0f);
        CHECK(look->color.a <= 1.0f);
    }
    // A life of 1 s: after 2 s more, those from the start are gone, about ten live.
    for (int f = 5; f < 25; ++f) run.update(0.1f, 0, static_cast<std::uint32_t>(f * 100 % 1000), 0, at);
    CHECK(run.particles().size() >= 9);
    CHECK(run.particles().size() <= 11);
    for (const M2Particle& p : run.particles()) CHECK(p.age < 1.0f);
}

TEST_CASE("M2: particle bursts, visibility, the emitter's frame and twinkling") {
    TestEmitter burst;
    burst.flags = M2ParticleFlags::kBurst;
    burst.rate = 5.0f;
    const auto bm = model_with_emitter(burst);
    M2EmitterRun b(*bm, 0);
    b.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    CHECK(b.particles().size() == 5);
    b.update(0.1f, 0, 100, 0, glm::mat4(1.0f));
    CHECK(b.particles().size() == 5); // not again while it stays on

    TestEmitter hidden;
    hidden.visible = 0;
    const auto hm = model_with_emitter(hidden);
    M2EmitterRun h(*hm, 0);
    for (int f = 0; f < 10; ++f) h.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    CHECK(h.particles().empty());

    // In the emitter's frame: a particle moves with the emitter.
    TestEmitter local;
    local.flags = M2ParticleFlags::kInEmitterFrame;
    local.speed = 0.0f;
    const auto lm = model_with_emitter(local);
    M2EmitterRun l(*lm, 0);
    l.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    REQUIRE(l.particles().size() == 1);
    l.update(0.01f, 0, 0, 0, glm::translate(glm::mat4(1.0f), glm::vec3(5, 0, 0)));
    REQUIRE_FALSE(l.particles().empty());
    CHECK(l.look(l.particles()[0])->position.x == doctest::Approx(5.0f));

    // A gravity track of NaN (as some converted models store): taken as none, every particle stays finite.
    TestEmitter nan_gravity;
    nan_gravity.gravity = std::numeric_limits<float>::quiet_NaN();
    const auto nm = model_with_emitter(nan_gravity);
    M2EmitterRun n(*nm, 0);
    for (int f = 0; f < 5; ++f) n.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    REQUIRE_FALSE(n.particles().empty());
    for (const M2Particle& p : n.particles()) CHECK(std::isfinite(p.position.z));

    // Never on: every particle twinkles off.
    TestEmitter off;
    off.twinkle_on_off = 0.0f;
    const auto om = model_with_emitter(off);
    M2EmitterRun o(*om, 0);
    o.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    REQUIRE_FALSE(o.particles().empty());
    CHECK_FALSE(o.look(o.particles()[0]));

    // The emitter's place: its bone's, then its offset, turned a quarter about z.
    const glm::mat4 em = m2_emitter_matrix(bm->particle_emitters[0], {glm::mat4(1.0f)});
    CHECK(glm::vec3(em[3]) == glm::vec3(0.5f, 0.0f, 0.25f));
    const glm::vec3 x = glm::mat3(em) * glm::vec3(1, 0, 0);
    CHECK(x.y == doctest::Approx(1.0f));
}

TEST_CASE("M2: an emitter's rates that are not finite or too large emit no more than it keeps (run it under "
          "HAILSTONE_SANITIZE)") {
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float inf = std::numeric_limits<float>::infinity();
    // Read from the file: a variation or a twinkle rate not a finite number is none.
    TestEmitter bad;
    bad.rate_variation = nan;
    bad.twinkle_fps = inf;
    bad.twinkle_on_off = 0.5f;
    const auto bm = model_with_emitter(bad);
    CHECK(bm->particle_emitters[0].emission_rate_variation == 0.0f);
    CHECK(bm->particle_emitters[0].twinkle_fps == 0.0f);
    M2EmitterRun b(*bm, 0, 5);
    for (int f = 0; f < 5; ++f) b.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    CHECK(b.particles().size() == 5); // the rate of 10 as it was

    // A huge rate, or variation, or twinkle rate set past the reader: no more than the emitter keeps, each frame.
    for (const float rate : {1e30f, -1e30f, 3e38f}) {
        TestEmitter huge;
        huge.rate = rate;
        huge.twinkle_on_off = 0.5f;
        auto hm = model_with_emitter(huge);
        hm->particle_emitters[0].twinkle_fps = 1e30f;
        M2EmitterRun h(*hm, 0, 5);
        for (int f = 0; f < 3; ++f) h.update(0.5f, 0, 0, 0, glm::mat4(1.0f));
        CHECK(h.particles().size() <= M2EmitterRun::kMaxParticles);
        CHECK((rate > 0.0f) == !h.particles().empty());
        for (const M2Particle& p : h.particles()) (void)h.look(p);
    }
    TestEmitter varied;
    auto vm = model_with_emitter(varied);
    vm->particle_emitters[0].emission_rate_variation = 3e38f;
    M2EmitterRun v(*vm, 0, 5);
    for (int f = 0; f < 20; ++f) v.update(1e30f, 0, 0, 0, glm::mat4(1.0f));
    CHECK(v.particles().size() <= M2EmitterRun::kMaxParticles);

    // A burst of a huge rate: as many as the emitter keeps, at once.
    TestEmitter burst;
    burst.flags = M2ParticleFlags::kBurst;
    burst.rate = 1e30f;
    const auto um = model_with_emitter(burst);
    M2EmitterRun u(*um, 0);
    u.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    CHECK(u.particles().size() == M2EmitterRun::kMaxParticles);
}

TEST_CASE("M2: a particle drawn as a model is turned as its emitter, tumbles, and is sized and tinted by its tracks") {
    auto m = model_with_emitter({});
    m->particle_emitters[0].geometry_model = "Spells\\Shard.mdx";
    // Turned a quarter about z, at (10, 20, 30): its particles start so turned.
    const glm::mat4 at = glm::rotate(glm::translate(glm::mat4(1.0f), glm::vec3(10, 20, 30)), glm::radians(90.0f),
                                     glm::vec3(0, 0, 1));
    M2EmitterRun run(*m, 0, 5);
    run.update(0.1f, 0, 0, 0, at);
    REQUIRE(run.particles().size() == 1);
    const M2Particle& p = run.particles()[0];
    CHECK(p.tumble == glm::vec3(0.0f)); // no tumble: it keeps its turn
    const glm::vec3 x = p.orientation * glm::vec3(1, 0, 0);
    CHECK(x.y == doctest::Approx(1.0f).epsilon(1e-4));
    const auto look = run.model_look(p);
    REQUIRE(look);
    CHECK(glm::vec3(look->transform[3]) == p.position);
    // Its size track's 1 x 2, and z their mean, along its turned axes.
    CHECK(glm::length(glm::vec3(look->transform[0])) == doctest::Approx(1.0f));
    CHECK(glm::length(glm::vec3(look->transform[1])) == doctest::Approx(2.0f));
    CHECK(glm::length(glm::vec3(look->transform[2])) == doctest::Approx(1.5f));
    CHECK(look->transform[0].y == doctest::Approx(1.0f).epsilon(1e-4));
    // Young: red (the colour track's first key), nearly opaque.
    CHECK(look->color.r > 0.5f);
    CHECK(look->color.b == doctest::Approx(0.0f));
    CHECK(look->color.a > 0.8f);

    // A tumble of 1 radian a second about x: turned by its age since it was born (born within its first frame).
    m->particle_emitters[0].tumble_min = m->particle_emitters[0].tumble_max = glm::vec3(1, 0, 0);
    M2EmitterRun tumbling(*m, 0, 5);
    for (int f = 0; f < 5; ++f) tumbling.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    const M2Particle& first = tumbling.particles()[0];
    CHECK(first.tumble == glm::vec3(1, 0, 0));
    CHECK(glm::angle(first.orientation) <= first.age + 1e-4f);
    CHECK(glm::angle(first.orientation) >= first.age - 0.1f - 1e-4f);
    CHECK(glm::length(glm::axis(first.orientation) - glm::vec3(1, 0, 0)) < 1e-3f);
    // With the random sign: each axis either way.
    m->particle_emitters[0].flags = M2ParticleFlags::kTumbleSign;
    M2EmitterRun signs(*m, 0, 5);
    for (int f = 0; f < 20; ++f) signs.update(0.1f, 0, 0, 0, glm::mat4(1.0f));
    bool plus = false, minus = false;
    for (const M2Particle& q : signs.particles()) {
        CHECK(std::fabs(q.tumble.x) == doctest::Approx(1.0f));
        (q.tumble.x > 0.0f ? plus : minus) = true;
    }
    CHECK(plus);
    CHECK(minus);

    // In the emitter's frame: unturned there, and placed, turned and sized with the frame.
    m->particle_emitters[0].flags = M2ParticleFlags::kInEmitterFrame;
    m->particle_emitters[0].tumble_min = m->particle_emitters[0].tumble_max = glm::vec3(0.0f);
    M2EmitterRun local(*m, 0, 5);
    const glm::mat4 big = at * glm::scale(glm::mat4(1.0f), glm::vec3(3.0f));
    local.update(0.1f, 0, 0, 0, big);
    REQUIRE(local.particles().size() == 1);
    const auto local_look = local.model_look(local.particles()[0]);
    REQUIRE(local_look);
    CHECK(glm::vec3(local_look->transform[3]) == glm::vec3(big * glm::vec4(local.particles()[0].position, 1.0f)));
    CHECK(glm::length(glm::vec3(local_look->transform[0])) == doctest::Approx(3.0f));
    CHECK(local_look->transform[0].y == doctest::Approx(3.0f).epsilon(1e-4));
}

TEST_CASE("M2: a model whose particle emitters do not read keeps the rest") {
    auto bytes = make_m2(crate());
    put32(bytes, 296, 2);
    put32(bytes, 300, static_cast<std::uint32_t>(bytes.size() - 8));
    std::string why;
    const auto m = read_m2(bytes, &why);
    REQUIRE_MESSAGE(m, why);
    CHECK(m->particle_emitters.empty());
    CHECK(m->particle_error.find("particle emitters") != std::string::npos);
    CHECK(m->vertices.size() == 7);
}

TEST_CASE("M2 spell effects: a model's emitters run as an effect's layers, and the pack's eqspell_overrides.txt "
          "plays them") {
    TestEmitter head;
    head.flags = M2ParticleFlags::kHead | M2ParticleFlags::kTail;
    auto b = make_m2(crate()); // its texture 0 is World\Crates\Crate.blp
    std::vector<std::byte> anim;
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
    put_array(b, 296, 1, emitter_record(b, anim, head));
    std::string why;
    auto model = read_m2(b, &why);
    REQUIRE_MESSAGE(model, why);
    auto shared = std::make_shared<const M2Model>(std::move(*model));

    auto run = game::make_m2_effect(shared, nullptr, 2.0f, 0.5f);
    REQUIRE(run);
    const glm::mat4 at = glm::translate(glm::mat4(1.0f), glm::vec3(100, 0, 0));
    for (int f = 0; f < 3; ++f) CHECK(run->update(0.1f, at));
    std::vector<game::EffectLayer> layers;
    run->layers(layers);
    REQUIRE(layers.size() == 2);
    const auto& quads = layers[0].streak ? layers[1] : layers[0];
    const auto& streaks = layers[0].streak ? layers[0] : layers[1];
    CHECK(quads.texture == "world\\crates\\crate.blp");
    CHECK(quads.grid == glm::uvec2(2, 2));
    CHECK(quads.additive); // blend 4
    REQUIRE(quads.quads.size() == 3);
    CHECK(quads.quads[0].size == glm::vec2(4, 8)); // half sizes 1 x 2, doubled, at scale 2
    CHECK(quads.quads[0].position.x == doctest::Approx(100.0f + 0.5f * 2.0f).epsilon(1e-4)); // its offset, scaled
    REQUIRE(streaks.quads.size() == 3);
    // Back down its velocity (up at 2 x scale 2 a second) for its tail length (0.3 s), or its age if less.
    CHECK(streaks.quads[0].along.z < 0.0f);
    CHECK(streaks.quads[0].along.z >= -1.2f - 1e-3f);
    // It stops emitting at 0.5 s (the last born in the frame before, up to a frame old) and ends once its last
    // particle (1 s) is gone, near 1.3 s.
    int frames = 0;
    while (run->update(0.1f, at) && frames < 100) ++frames;
    CHECK(frames >= 7);
    CHECK(frames <= 12);
    CHECK_FALSE(game::make_m2_effect(std::make_shared<const M2Model>(read_m2(make_m2(crate())).value()), nullptr, 1, 1));

    // The pack: eqspell_overrides.txt gives effect 40's impact a loose model, whose texture is beside it.
    test::ScratchDir dir("m2_effects");
    const auto effects = dir.path() / "M2"; // any case
    write_bytes(effects / "glow.m2", b);
    write_bytes(effects / "crate.blp", test::mpq_bytes("BLP2 effect texture"));
    write_text(effects / "EQSPELL_OVERRIDES.TXT", "[effect 40]\n"
                                                  "landing_m2model = Spells\\Glow.m2\n"
                                                  "landing_keepeq = yes\n"
                                                  "[effect 41]\n"
                                                  "casting_m2model = missing.m2\n");
    REQUIRE(game::register_m2_effects());
    texture_overrides().set_folder(dir.path());
    bool replaces = true;
    std::vector<game::StageEffect> runs;
    CHECK(game::m2_spell_effect({0, 40, game::EffectStage::Impact}, runs, replaces));
    REQUIRE(runs.size() == 1);
    CHECK_FALSE(runs[0].on_caster);
    CHECK_FALSE(replaces); // keepeq
    runs.clear();
    CHECK_FALSE(game::m2_spell_effect({0, 40, game::EffectStage::Cast}, runs, replaces));
    // Its model is missing: logged.
    CHECK_FALSE(game::m2_spell_effect({0, 41, game::EffectStage::Cast}, runs, replaces));
    CHECK(runs.empty());
    CHECK(game::read_extra_effect_texture("World\\Crates\\Crate.blp") == test::mpq_bytes("BLP2 effect texture"));
    CHECK_FALSE(game::m2_effect_texture("World\\Crates\\Other.blp"));
    CHECK_FALSE(game::m2_effect_texture("crate.dds"));
    texture_overrides().set_folder({});
    CHECK_FALSE(game::m2_spell_effect({0, 40, game::EffectStage::Impact}, runs, replaces));
}

TEST_CASE("M2 spell effects: an emitter that names a model draws each particle as that model, from the pack") {
    auto m = model_with_emitter({});
    m->particle_emitters[0].flags = M2ParticleFlags::kHead; // a quad, were it not a model
    m->particle_emitters[0].geometry_model = "Spells\\Shard.mdx"; // read as Shard.m2
    const auto shared = std::make_shared<const M2Model>(std::move(*m));
    test::ScratchDir dir("m2_model_particles");
    write_bytes(dir.path() / "m2" / "Shard.m2", make_m2(crate()));
    write_bytes(dir.path() / "m2" / "Shard00.skin", crate_skin({batch(0, 0, 0)}));
    texture_overrides().set_folder(dir.path());
    auto run = game::make_m2_effect(shared, nullptr, 1.0f, 0.5f);
    REQUIRE(run);
    for (int f = 0; f < 3; ++f) run->update(0.1f, glm::mat4(1.0f));
    std::vector<game::EffectLayer> layers;
    run->layers(layers);
    REQUIRE(layers.size() == 1); // no quads
    CHECK(layers[0].texture == "world\\crates\\crate.blp");
    CHECK(layers[0].quads.empty());
    CHECK(layers[0].triangles.size() == 3 * 6); // three particles, the crate's quad each
    // Tinted by the particle's colour (red, then green at a quarter of its life, then blue): the youngest (the last
    // drawn) redder than the oldest, and not yet blue.
    CHECK(layers[0].triangles.back().color.r > layers[0].triangles.front().color.r);
    CHECK(layers[0].triangles.back().color.b == doctest::Approx(0.0f));

    // Its model missing: nothing drawn for the emitter (not quads).
    texture_overrides().set_folder({});
    auto missing = game::make_m2_effect(shared, nullptr, 1.0f, 0.5f);
    REQUIRE(missing);
    for (int f = 0; f < 3; ++f) missing->update(0.1f, glm::mat4(1.0f));
    layers.clear();
    missing->layers(layers);
    CHECK(layers.empty());
}

TEST_CASE("M2 spell effects: a particle model whose bones never move is posed once, drawn the same") {
    // The crate on one bone raised 1: by a single key (still), or by two keys both 1 (moving, so posed per particle).
    auto shard = [](bool moving) {
        TestM2 t = crate();
        for (M2Vertex& v : t.vertices) v.bone_weights = {255, 0, 0, 0};
        auto bytes = make_m2(t);
        TestBone bone;
        bone.translation.interpolation = 1;
        bone.translation.sequences = {moving ? TestKeys{{0, 1000}, vec3_bytes({{0, 0, 1}, {0, 0, 1}}), 2}
                                             : TestKeys{{0}, vec3_bytes({{0, 0, 1}}), 1}};
        std::vector<std::byte> anim;
        add_animation(bytes, anim, {}, {test_sequence(0, 1000, 0x20)}, {bone});
        return bytes;
    };
    test::ScratchDir dir("m2_still_particles");
    for (const bool moving : {false, true}) {
        const std::string name = moving ? "Moving.m2" : "Still.m2";
        write_bytes(dir.path() / "m2" / name, shard(moving));
        write_bytes(dir.path() / "m2" / (moving ? "Moving00.skin" : "Still00.skin"), crate_skin({batch(0, 0, 0)}));
        const auto read = read_m2(shard(moving));
        REQUIRE(read);
        CHECK(m2_still(*read) == !moving);
    }
    texture_overrides().set_folder(dir.path());
    auto run_with = [](const char* model) {
        auto m = model_with_emitter({});
        m->particle_emitters[0].flags = M2ParticleFlags::kHead;
        m->particle_emitters[0].geometry_model = model;
        auto run = game::make_m2_effect(std::make_shared<const M2Model>(std::move(*m)), nullptr, 1.0f, 0.5f);
        REQUIRE(run);
        run->set_view(glm::lookAtRH(glm::vec3(0, 10, 0), glm::vec3(0), glm::vec3(0, 0, 1)));
        for (int f = 0; f < 3; ++f) run->update(0.1f, glm::mat4(1.0f));
        std::vector<game::EffectLayer> layers;
        run->layers(layers);
        return layers;
    };
    const auto still = run_with("Spells\\Still.mdx");
    const auto moving = run_with("Spells\\Moving.mdx");
    texture_overrides().set_folder({});
    REQUIRE(still.size() == 1);
    REQUIRE(moving.size() == 1);
    REQUIRE(still[0].triangles.size() == 3 * 6);
    REQUIRE(moving[0].triangles.size() == still[0].triangles.size());
    for (std::size_t i = 0; i < still[0].triangles.size(); ++i) {
        CHECK(glm::length(still[0].triangles[i].position - moving[0].triangles[i].position) < 1e-5f);
        CHECK(still[0].triangles[i].uv == moving[0].triangles[i].uv);
        CHECK(still[0].triangles[i].color == moving[0].triangles[i].color);
    }
}

TEST_CASE("M2 spell looks: m2/spell_visuals.txt and m2/eqspell_overrides.txt") {
    std::vector<std::string> problems;
    const auto looks = parse_spell_visuals("[spell_visual 67]\n"
                                           "# Spell.dbc: Fireball (133)\n"
                                           "PRECAST_RIGHTHAND_M2MODEL = Spells\\Hand.m2\n"
                                           "precast_righthand_scale = 2\n"
                                           "precast_righthand_pitch = 90\n"
                                           "precast_lefthand_m2model = Spells\\Hand.m2\n"
                                           "precast_attach0_m2model = Spells\\Ring.m2\n"
                                           "precast_attach0_point = chest\n"
                                           "precast_attach0_offset = 1 2 3\n"
                                           "precast_attach0_turn = 90\n"
                                           "precast_attach0_pitch = -45\n"
                                           "precast_sound = Sound\\a.wav 30, Sound\\b c.wav 70\n"
                                           "impact_world_m2model = Spells\\Nova.m2\n"
                                           "missile_m2model = Spells\\Bolt.m2\n"
                                           "missile_sound = Sound\\bolt.wav\n"
                                           "cast_head_scale = 2\n"           // no model: skipped
                                           "precast_knee_m2model = x.m2\n"   // no such point
                                           "[spell_visual 68]\n"
                                           "impact_chest_scale = -1\n"       // left out
                                           "[spell 5]\n"                     // not here
                                           "[spell_visual 1000000001]\n"
                                           "state_base_m2model = Spells\\Aura.m2\n",
                                           &problems);
    REQUIRE(looks.size() == 2);
    const SpellVisualLook& fire = looks.at(67);
    const auto& pre = fire.kit(SpellKit::Precast);
    REQUIRE(pre.models.size() == 3);
    CHECK(pre.models[0].point == SpellPoint::LeftHand); // in point order, then the extra ones
    CHECK(pre.models[1].point == SpellPoint::RightHand);
    CHECK(pre.models[1].scale == 2.0f);
    CHECK(pre.models[1].pitch == 90.0f);
    CHECK(pre.models[2].attach == 0);
    CHECK(pre.models[2].m2model == "Spells\\Ring.m2");
    CHECK(pre.models[2].point == SpellPoint::Chest);
    CHECK(pre.models[2].offset == glm::vec3(1, 2, 3));
    CHECK(pre.models[2].turn == 90.0f);
    CHECK(pre.models[2].pitch == -45.0f);
    REQUIRE(pre.sound.size() == 2);
    CHECK(pre.sound[0].file == "Sound\\a.wav");
    CHECK(pre.sound[0].weight == 30);
    CHECK(pre.sound[1].file == "Sound\\b c.wav");
    CHECK(fire.kit(SpellKit::Impact).models.at(0).point == SpellPoint::World);
    CHECK(fire.kit(SpellKit::Missile).models.at(0).m2model == "Spells\\Bolt.m2");
    CHECK(fire.kit(SpellKit::Missile).sound.at(0).file == "Sound\\bolt.wav");
    CHECK(fire.kit(SpellKit::Cast).empty());
    CHECK(looks.at(1000000001).kit(SpellKit::State).models.size() == 1);
    REQUIRE(problems.size() == 4);
    CHECK(problems[0].find("precast_knee_m2model") != std::string::npos);
    CHECK(problems[1].find("cast head: its keys name no m2model") != std::string::npos);
    CHECK(problems[2].find("impact_chest_scale") != std::string::npos);
    CHECK(problems[3].find("[spell 5] is not a [spell_visual <n>] block") != std::string::npos);
    CHECK_FALSE(parse_spell_sound("a.wav 0"));
    // A file by weight: of 30 and 70, rolls 0-29 the first, 30-99 the second, then round again.
    const std::vector<SpellSoundFile> files = {{"a.wav", 30}, {"b.wav", 70}};
    CHECK(pick_spell_sound(files, 0)->file == "a.wav");
    CHECK(pick_spell_sound(files, 29)->file == "a.wav");
    CHECK(pick_spell_sound(files, 30)->file == "b.wav");
    CHECK(pick_spell_sound(files, 99)->file == "b.wav");
    CHECK(pick_spell_sound(files, 100)->file == "a.wav");
    CHECK_FALSE(pick_spell_sound({}, 5));

    problems.clear();
    const auto o = parse_eqspell_overrides("[spell 2345]\n"
                                           "spelldbc = 133\n"
                                           "landing_m2model = Spells\\Holy.m2\n" // in place of the whole spell's
                                           "landing_scale = 2\n"
                                           "landing_seconds = 3\n"
                                           "landing_keepeq = yes\n"
                                           "landing_sequence = 2\n"
                                           "landing_offset = 0 0 1\n"
                                           "landing_turn = 45\n"
                                           "landing_pitch = -90\n"
                                           "flight_m2model = Spells\\Bolt.m2\n"
                                           "flight_keepeq = yes\n"
                                           "lasting_m2model = Spells\\Aura.m2\n"
                                           "[effect 13]\n"
                                           "casting_spell_visual = 67\n"
                                           "landing_m2model = none\n"
                                           "[spell 2346]\n"
                                           "casting_m2model = a.m2\n"
                                           "casting_spelldbc = 1\n"                // two: left out
                                           "[spell 2347]\n"
                                           "spell_visual = 1\n"
                                           "spelldbc = 2\n"                     // both: left out
                                           "[effect 14]\n"
                                           "casting_scale = 2\n"                   // nothing to play: warned
                                           "channel_m2model = a.m2\n"           // unknown
                                           "[visual 1]\n",
                                           &problems);
    REQUIRE(o.spells.size() == 1);
    const auto& s = o.spells.at(2345).stages;
    CHECK(s[0].source == SpellStageSource::SpellDbc);
    CHECK(s[0].number == 133);
    CHECK(s[1].source == SpellStageSource::M2Model);
    CHECK(s[1].m2model == "Spells\\Holy.m2");
    CHECK(s[1].scale == 2.0f);
    CHECK(s[1].seconds == 3.0f);
    CHECK(s[1].keepeq);
    CHECK(s[1].sequence == 2);
    CHECK(s[1].offset == glm::vec3(0, 0, 1));
    CHECK(s[1].turn == 45.0f);
    CHECK(s[1].pitch == -90.0f);
    CHECK(s[2].source == SpellStageSource::M2Model);
    CHECK(s[2].m2model == "Spells\\Bolt.m2");
    CHECK(s[2].keepeq);
    CHECK(s[3].source == SpellStageSource::M2Model);
    CHECK(s[3].m2model == "Spells\\Aura.m2");
    REQUIRE(o.effects.size() == 2);
    CHECK(o.effects.at(13).stages[0].source == SpellStageSource::SpellVisual);
    CHECK(o.effects.at(13).stages[0].number == 67);
    CHECK(o.effects.at(13).stages[1].source == SpellStageSource::None);
    CHECK(o.effects.at(14).stages[0].source == SpellStageSource::NotGiven);
    REQUIRE(problems.size() == 5);
    CHECK(problems[0].find("casting_spelldbc") != std::string::npos);
    CHECK(problems[1].find("not both") != std::string::npos);
    CHECK(problems[2].find("unknown key channel_m2model") != std::string::npos);
    CHECK(problems[3].find("[effect 14] casting: its keys name nothing to play") != std::string::npos);
    CHECK(problems[4].find("[visual 1]") != std::string::npos);

    // The starting files' examples are comments only.
    problems.clear();
    CHECK(parse_eqspell_overrides(eqspell_overrides_template(), &problems).spells.empty());
    CHECK(problems.empty());
}

namespace {

std::uint32_t float_bits(float f) {
    std::uint32_t u = 0;
    std::memcpy(&u, &f, sizeof u);
    return u;
}

// A model whose one emitter, 0.5 forward of its origin, gives a particle a frame: its quads show where it is.
std::vector<std::byte> emitting_m2() {
    TestEmitter head;
    head.flags = M2ParticleFlags::kHead;
    auto b = make_m2(crate());
    std::vector<std::byte> anim;
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
    put_array(b, 296, 1, emitter_record(b, anim, head));
    return b;
}

// The quads' positions of a run's layers this frame.
std::vector<glm::vec3> quad_positions(const game::EffectRun& run) {
    std::vector<game::EffectLayer> layers;
    run.layers(layers);
    std::vector<glm::vec3> out;
    for (const auto& l : layers)
        for (const auto& q : l.quads) out.push_back(q.position);
    return out;
}

bool any_near(const std::vector<glm::vec3>& points, glm::vec2 xy) {
    return std::any_of(points.begin(), points.end(),
                       [&](const glm::vec3& p) { return glm::length(glm::vec2(p) - xy) < 0.01f; });
}

} // namespace

TEST_CASE("M2 spell looks: the spells a player learns, by their skill line's category, and those they trigger") {
    // Spell.dbc: 234 fields; m_effectTriggerSpell at 116-118. Blizzard (10) triggers its ticks (42208); a boss's
    // spell (5000) is in no player's line; a racial (20549) in a secondary line.
    TestDbc spells;
    spells.fields = 234;
    auto row = [&](std::uint32_t id, std::uint32_t trigger = 0) {
        std::vector<std::uint32_t> r(234, 0);
        r[0] = id;
        r[117] = trigger;
        return r;
    };
    spells.rows = {row(10, 42208), row(42208), row(5000, 5001), row(5001), row(20549)};
    TestDbc visuals; // SpellVisual.dbc, empty: the archive folder's tables are read
    visuals.fields = 32;
    TestDbc lines; // SkillLine.dbc: id, category
    lines.fields = 3;
    lines.rows = {{6, 7, 0}, {126, 9, 0}, {43, 6, 0}};
    TestDbc abilities; // SkillLineAbility.dbc: id, skill line, spell
    abilities.fields = 3;
    abilities.rows = {{1, 6, 10}, {2, 126, 20549}, {3, 43, 5000}};

    test::ScratchDir dir("m2_player_spells");
    const auto archives = dir.path() / "archives";
    write_bytes(archives / "spells.MPQ",
                test::make_mpq({test::MpqTestFile{"DBFilesClient\\Spell.dbc", spells.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SpellVisual.dbc", visuals.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SkillLine.dbc", lines.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SkillLineAbility.dbc", abilities.bytes()}}));
    const auto set = MpqArchiveSet::open(archives);
    std::vector<std::string> problems;
    const auto tables = SpellDbcTables::read(*set, true, &problems);
    std::vector<std::string> player_problems;
    CHECK(tables.player_spells(*set, {7}, &player_problems) == std::set<std::int32_t>{10, 42208});
    CHECK(player_problems.empty());
    CHECK(tables.player_spells(*set, {7, 9}) == std::set<std::int32_t>{10, 20549, 42208});

    // Without the skill tables: none, and why. A folder of its own: Windows cannot replace the archive `set` holds.
    const auto bare_archives = dir.path() / "bare";
    write_bytes(bare_archives / "spells.MPQ",
                test::make_mpq({test::MpqTestFile{"DBFilesClient\\Spell.dbc", spells.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SpellVisual.dbc", visuals.bytes()}}));
    const auto bare = MpqArchiveSet::open(bare_archives);
    const auto bare_tables = SpellDbcTables::read(*bare, true);
    player_problems.clear();
    CHECK(bare_tables.player_spells(*bare, {7}, &player_problems).empty());
    REQUIRE_FALSE(player_problems.empty());
    CHECK(player_problems.front().find("SkillLine.dbc") != std::string::npos);
}

TEST_CASE("M2 spell looks: the archive folder's spell tables, spell_visuals.txt over them, and a look's kits played "
          "on the spawn's points") {
    // Spell.dbc: 234 fields; m_spellVisualID at 131, the name's first locale at 136.
    TestDbc spells;
    spells.fields = 234;
    std::vector<std::uint32_t> fireball(234, 0);
    fireball[0] = 133;
    fireball[131] = 67;
    fireball[136] = spells.str("Fireball");
    std::vector<std::uint32_t> rank2 = fireball;
    rank2[0] = 143;
    spells.rows = {fireball, rank2};
    // SpellVisual.dbc: the precast kit 1, impact 3, casterImpact 14.
    TestDbc visuals;
    visuals.fields = 32;
    std::vector<std::uint32_t> v67(32, 0);
    v67[0] = 67;
    v67[1] = 30;
    v67[3] = 31;
    v67[11] = 702; // the missile's sound
    v67[14] = 32;
    visuals.rows = {v67};
    // SpellVisualKit.dbc: effects head .. world at 3-14, the sound at 15.
    TestDbc kits;
    kits.fields = 38;
    std::vector<std::uint32_t> k30(38, 0), k31(38, 0), k32(38, 0);
    k30[0] = 30, k30[6] = 287, k30[7] = 287, k30[15] = 702;
    k31[0] = 31, k31[4] = 321, k31[15] = 702;
    k32[0] = 32, k32[5] = 288;
    kits.rows = {k30, k31, k32};
    TestDbc names;
    names.fields = 7;
    names.rows = {{287, names.str("Hand"), names.str("Spells\\Glow.mdx"), 0, float_bits(2.0f), 0, 0},
                  {288, names.str("Base"), names.str("Spells\\Glow.mdx"), 0, float_bits(1.0f), 0, 0},
                  {321, names.str("Chest"), names.str("Spells\\Glow.mdx"), 0, float_bits(1.0f), 0, 0}};
    TestDbc attaches;
    attaches.fields = 10;
    attaches.rows = {{1, 31, 288, 99, 0, 0, float_bits(1.0f), float_bits(glm::half_pi<float>()), 0, 0}};
    TestDbc sounds;
    sounds.fields = 30;
    std::vector<std::uint32_t> s702(30, 0);
    s702[0] = 702;
    s702[2] = sounds.str("Precast Test");
    s702[3] = sounds.str("a.wav");
    s702[4] = sounds.str("b.wav");
    s702[13] = 30;
    s702[14] = 70;
    s702[23] = sounds.str("Sound\\Spells");
    sounds.rows = {s702};

    test::ScratchDir dir("m2_spell_looks");
    const auto archives = dir.path() / "archives";
    write_bytes(archives / "spells.MPQ",
                test::make_mpq({test::MpqTestFile{"DBFilesClient\\Spell.dbc", spells.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SpellVisual.dbc", visuals.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SpellVisualKit.dbc", kits.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SpellVisualEffectName.dbc", names.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SpellVisualKitModelAttach.dbc", attaches.bytes()},
                                test::MpqTestFile{"DBFilesClient\\SoundEntries.dbc", sounds.bytes()},
                                test::MpqTestFile{"Spells\\Glow.m2", emitting_m2()},
                                test::MpqTestFile{"Sound\\Spells\\a.wav", test::mpq_bytes("RIFF sound a")},
                                test::MpqTestFile{"Sound\\Spells\\b.wav", test::mpq_bytes("RIFF sound b")}}));

    // The tables as m2spells reads them.
    {
        const auto set = MpqArchiveSet::open(archives);
        std::vector<std::string> problems;
        const auto tables = SpellDbcTables::read(*set, true, &problems);
        CHECK(problems.empty());
        CHECK(tables.visual_of_spell(133) == 67);
        CHECK(tables.visual_of_spell(999) == 0);
        const auto rows = tables.spells();
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].name == "Fireball");
        const auto look = tables.visual(67);
        REQUIRE(look);
        const auto& pre = look->kit(SpellKit::Precast);
        REQUIRE(pre.models.size() == 2);
        CHECK(pre.models[0].point == SpellPoint::LeftHand);
        CHECK(pre.models[0].m2model == "Spells\\Glow.m2");
        CHECK(pre.models[0].scale == 2.0f);
        CHECK(pre.models[1].point == SpellPoint::RightHand);
        REQUIRE(pre.sound.size() == 2);
        CHECK(pre.sound[0].file == "Sound\\Spells\\a.wav");
        CHECK(pre.sound[1].weight == 70);
        const auto& impact = look->kit(SpellKit::Impact);
        REQUIRE(impact.models.size() == 2);
        CHECK(impact.models[0].point == SpellPoint::Chest);
        CHECK(impact.models[1].attach == 0);
        CHECK(impact.models[1].point == SpellPoint::Base); // attachment 99: no EQ point
        CHECK(impact.models[1].note.find("attachment 99") != std::string::npos);
        CHECK(impact.models[1].offset == glm::vec3(0, 0, 1));
        CHECK(impact.models[1].turn == doctest::Approx(90.0f));
        CHECK(look->kit(SpellKit::CasterImpact).models.size() == 1);
        CHECK_FALSE(tables.visual(68));
        // spell_visuals.txt as m2spells writes it reads back as the same look.
        const std::string text = write_spell_visuals(tables);
        CHECK(text.find("[spell_visual 67]\n# Spell.dbc: Fireball (133, 143)\n") != std::string::npos);
        CHECK(text.find("precast_sound = Sound\\Spells\\a.wav 30, Sound\\Spells\\b.wav 70\n") != std::string::npos);
        CHECK(text.find("# attachment 99: no EQ point, at the feet\nimpact_attach0_m2model") != std::string::npos);
        std::vector<std::string> read_problems;
        const auto back = parse_spell_visuals(text, &read_problems);
        CHECK(read_problems.empty());
        REQUIRE(back.size() == 1);
        for (std::size_t k = 0; k < kSpellKitCount; ++k) {
            const auto& a = look->kits[k];
            const auto& b = back.at(67).kits[k];
            REQUIRE(a.models.size() == b.models.size());
            for (std::size_t i = 0; i < a.models.size(); ++i) {
                CHECK(a.models[i].m2model == b.models[i].m2model);
                CHECK(a.models[i].point == b.models[i].point);
                CHECK(a.models[i].scale == b.models[i].scale);
                CHECK(a.models[i].offset == b.models[i].offset);
                CHECK(a.models[i].turn == doctest::Approx(b.models[i].turn).epsilon(1e-3));
            }
            CHECK(a.sound.size() == b.sound.size());
        }
    }

    // The pack: spells by Spell.dbc row, by a look of its own, and an effect's stage hidden.
    const auto m2 = dir.path() / "m2";
    // The looks at their models' own size (spell_scale 1), for the places checked below; the pack's default after.
    write_text(m2 / "assets.txt", "mpq = archives\nspell_scale = 1\n");
    write_text(m2 / "spells.txt", "13 cast a.m2\n"); // no longer read: logged
    write_text(m2 / "spell_visuals.txt", "[spell_visual 1000000001]\n"
                                         "precast_head_m2model = Spells\\Glow.m2\n"
                                         "missile_m2model = Spells\\Glow.m2\n"
                                         "state_head_m2model = Spells\\Glow.m2\n"
                                         "[spell_visual 1000000002]\n"
                                         "precast_world_m2model = Spells\\Glow.m2\n");
    write_text(m2 / "eqspell_overrides.txt", "[spell 2345]\n"
                                             "spelldbc = 133\n"
                                             "[spell 2346]\n"
                                             "casting_spell_visual = 1000000001\n"
                                             "flight_spell_visual = 1000000001\n"
                                             "lasting_spell_visual = 1000000001\n"
                                             "landing_m2model = none\n"
                                             "[spell 2347]\n"
                                             "casting_spell_visual = 1000000002\n"
                                             "[spell 2348]\n"
                                             "casting_spell_visual = 1000000099\n" // no such look: the game's play
                                             "[spell 2349]\n"
                                             "casting_spell_visual = 1000000001\n"
                                             "casting_pitch = 90\n"
                                             "[spell 2350]\n"
                                             "casting_spell_visual = 1000000001\n"
                                             "precast_head_pitch = 90\n"         // the look's head model alone
                                             "[spell 2351]\n"
                                             "casting_spell_visual = 1000000001\n"
                                             "precast_head_m2model = none\n"     // its only model dropped
                                             "[effect 13]\n"
                                             "landing_spell_visual = 67\n"
                                             "landing_keepeq = yes\n");
    REQUIRE(game::register_m2_effects());
    texture_overrides().set_folder(dir.path());
    using game::EffectStage;
    bool replaces = false;
    std::vector<game::StageEffect> runs;
    // Spell.dbc 133's look: at cast its precast kit on the caster; at impact its impact kit on the target and its
    // casterimpact kit on the caster.
    REQUIRE(game::m2_spell_effect({2345, 13, EffectStage::Cast}, runs, replaces));
    CHECK(replaces);
    REQUIRE(runs.size() == 1);
    CHECK(runs[0].on_caster);
    runs.clear();
    REQUIRE(game::m2_spell_effect({2345, 13, EffectStage::Impact}, runs, replaces));
    REQUIRE(runs.size() == 2);
    CHECK_FALSE(runs[0].on_caster);
    CHECK(runs[1].on_caster);
    runs.clear();
    // The spell's block first, then the effect's: spell 2346 hides its impact; another spell of effect 13 keeps the
    // game's emitters beside the look.
    REQUIRE(game::m2_spell_effect({2346, 13, EffectStage::Impact}, runs, replaces));
    CHECK(runs.empty());
    CHECK(replaces);
    REQUIRE(game::m2_spell_effect({9, 13, EffectStage::Impact}, runs, replaces));
    CHECK_FALSE(replaces);
    CHECK(runs.size() == 2);
    runs.clear();
    CHECK_FALSE(game::m2_spell_effect({9, 13, EffectStage::Cast}, runs, replaces));
    // The missile: its look's missile model, on the projectile, playing until finished; a look with none (Spell.dbc
    // 133's here) leaves the game's own.
    REQUIRE(game::m2_spell_effect({2346, 0, EffectStage::Missile}, runs, replaces));
    CHECK(replaces);
    REQUIRE(runs.size() == 1);
    CHECK_FALSE(runs[0].on_caster);
    for (int f = 0; f < 40; ++f) CHECK(runs[0].run->update(0.1f, glm::mat4(1.0f))); // past its 1 s sequence
    runs[0].run->finish();
    int frames = 0;
    while (runs[0].run->update(0.1f, glm::mat4(1.0f)) && frames < 100) ++frames;
    CHECK(frames < 30); // its last particles gone
    runs.clear();
    CHECK_FALSE(game::m2_spell_effect({2345, 13, EffectStage::Missile}, runs, replaces));
    CHECK(runs.empty());
    // The state: its look's state kit on the spawn with the buff, playing until finished (its buff gone); a look
    // with no state kit (Spell.dbc 133's here) has none.
    REQUIRE(game::m2_spell_effect({2346, 0, EffectStage::State}, runs, replaces));
    REQUIRE(runs.size() == 1);
    CHECK_FALSE(runs[0].on_caster);
    for (int f = 0; f < 40; ++f) CHECK(runs[0].run->update(0.1f, glm::mat4(1.0f)));
    runs[0].run->finish();
    int state_frames = 0;
    while (runs[0].run->update(0.1f, glm::mat4(1.0f)) && state_frames < 100) ++state_frames;
    CHECK(state_frames < 30);
    runs.clear();
    CHECK_FALSE(game::m2_spell_effect({2345, 13, EffectStage::State}, runs, replaces));
    CHECK_FALSE(game::m2_spell_effect({2348, 0, EffectStage::Cast}, runs, replaces));
    CHECK(runs.empty());

    // The kits' sounds: at cast the precast kit's on the caster, one of its two files; at impact the impact kit's on
    // the target (its caster's kits have none). A file is read once for the pack, from the archive folder.
    std::vector<game::StageSound> played;
    REQUIRE(game::m2_spell_sound({2345, 13, EffectStage::Cast}, played, replaces));
    CHECK(replaces);
    REQUIRE(played.size() == 1);
    CHECK(played[0].on_caster);
    CHECK((played[0].name == "Sound\\Spells\\a.wav" || played[0].name == "Sound\\Spells\\b.wav"));
    REQUIRE(played[0].data);
    CHECK((*played[0].data == test::mpq_bytes("RIFF sound a") || *played[0].data == test::mpq_bytes("RIFF sound b")));
    played.clear();
    REQUIRE(game::m2_spell_sound({2345, 13, EffectStage::Impact}, played, replaces));
    REQUIRE(played.size() == 1);
    CHECK_FALSE(played[0].on_caster);
    played.clear();
    // keepeq: the game's sound too; none: silence; a look with no sound, one model, or the missile: the game's alone.
    REQUIRE(game::m2_spell_sound({9, 13, EffectStage::Impact}, played, replaces));
    CHECK_FALSE(replaces);
    played.clear();
    REQUIRE(game::m2_spell_sound({2346, 0, EffectStage::Impact}, played, replaces));
    CHECK(replaces);
    CHECK(played.empty());
    CHECK_FALSE(game::m2_spell_sound({2346, 0, EffectStage::Cast}, played, replaces));
    // The missile's sound: its loop, on the missile.
    REQUIRE(game::m2_spell_sound({2345, 13, EffectStage::Missile}, played, replaces));
    REQUIRE(played.size() == 1);
    CHECK_FALSE(played[0].on_caster);
    played.clear();
    CHECK_FALSE(game::m2_spell_sound({9, 13, EffectStage::Cast}, played, replaces));
    CHECK(played.empty());

    // A head part stands at the spawn's head point, else at its feet; a world part stays where it started.
    const glm::mat4 feet = glm::translate(glm::mat4(1.0f), glm::vec3(100, 0, 0));
    REQUIRE(game::m2_spell_effect({2346, 0, EffectStage::Cast}, runs, replaces));
    REQUIRE(runs.size() == 1);
    game::EffectPoints points{};
    points[2] = glm::vec3(10, 20, 5); // SPELLPOINT_HEAD
    runs[0].run->set_points(points);
    REQUIRE(runs[0].run->update(0.1f, feet));
    CHECK(any_near(quad_positions(*runs[0].run), {10.5f, 20.0f}));
    runs.clear();
    // Its front tipped up a quarter turn: its emitter's offset (0.5 forward, 0.25 up) is 0.5 up and 0.25 back, and
    // its particles, flying up, fly back.
    REQUIRE(game::m2_spell_effect({2349, 0, EffectStage::Cast}, runs, replaces));
    runs[0].run->set_points(points);
    REQUIRE(runs[0].run->update(0.1f, feet));
    const auto tipped = quad_positions(*runs[0].run);
    REQUIRE_FALSE(tipped.empty());
    for (const glm::vec3& p : tipped) {
        CHECK(p.z == doctest::Approx(5.5f).epsilon(1e-4));
        CHECK(p.y == doctest::Approx(20.0f).epsilon(1e-4));
        CHECK(p.x < 10.0f - 0.25f + 1e-4f);
    }
    runs.clear();
    // The same, by the block's change to the look's head model.
    REQUIRE(game::m2_spell_effect({2350, 0, EffectStage::Cast}, runs, replaces));
    runs[0].run->set_points(points);
    REQUIRE(runs[0].run->update(0.1f, feet));
    const auto tipped_model = quad_positions(*runs[0].run);
    REQUIRE_FALSE(tipped_model.empty());
    for (const glm::vec3& p : tipped_model) CHECK(p.z == doctest::Approx(5.5f).epsilon(1e-4));
    runs.clear();
    // Its only model dropped: nothing to play, so the game's own emitters do; spell 2346 still has it.
    CHECK_FALSE(game::m2_spell_effect({2351, 0, EffectStage::Cast}, runs, replaces));
    CHECK(runs.empty());
    REQUIRE(game::m2_spell_effect({2346, 0, EffectStage::Cast}, runs, replaces));
    runs.clear();
    REQUIRE(game::m2_spell_effect({2346, 0, EffectStage::Cast}, runs, replaces));
    REQUIRE(runs[0].run->update(0.1f, feet)); // no points given
    CHECK(any_near(quad_positions(*runs[0].run), {100.5f, 0.0f}));
    runs.clear();
    REQUIRE(game::m2_spell_effect({2347, 0, EffectStage::Cast}, runs, replaces));
    REQUIRE(runs[0].run->update(0.1f, feet));
    const glm::mat4 moved = glm::translate(glm::mat4(1.0f), glm::vec3(200, 0, 0));
    for (int f = 0; f < 3; ++f) REQUIRE(runs[0].run->update(0.1f, moved));
    const auto stayed = quad_positions(*runs[0].run);
    CHECK(stayed.size() >= 3);
    CHECK(std::all_of(stayed.begin(), stayed.end(), [](const glm::vec3& p) { return std::abs(p.x - 100.5f) < 0.01f; }));
    runs.clear();

    // Without spell_scale, a look's models are 10 times their size (kM2SpellToEqScale), their places from their
    // points too: the head model's emitter, 0.5 ahead of the head, is 5 ahead.
    write_text(m2 / "assets.txt", "mpq = archives\n");
    texture_overrides().set_folder({});
    texture_overrides().set_folder(dir.path());
    CHECK(pack_spell_scale() == kM2SpellToEqScale);
    REQUIRE(game::m2_spell_effect({2346, 0, EffectStage::Cast}, runs, replaces));
    runs[0].run->set_points(points);
    REQUIRE(runs[0].run->update(0.1f, feet));
    CHECK(any_near(quad_positions(*runs[0].run), {15.0f, 20.0f}));
    CHECK_FALSE(any_near(quad_positions(*runs[0].run), {10.5f, 20.0f}));
    texture_overrides().set_folder({});
}

TEST_CASE("M2 spell looks: an eqspell_overrides.txt block changes its look's models, for that spell alone") {
    std::vector<std::string> problems;
    const auto o = parse_eqspell_overrides("[spell 5345]\n"
                                           "spell_visual = 1007\n"
                                           "cast_attach0_pitch = 90\n"               // the look's own keys
                                           "impact_chest_m2model = none\n"
                                           "PRECAST_RIGHTHAND_M2MODEL = Spells\\Fire.m2\n"
                                           "precast_righthand_scale = 2\n"
                                           "precast_head_scale = 3\n"                 // a model the look lacks
                                           "cast_sound = Sound\\cone.wav\n"
                                           "cast_scale = 10\n"                        // a stage key of before
                                           "missile_keepeq = no\n"
                                           "[spell 5346]\n"
                                           "casting_m2model = a.m2\n"
                                           "cast_head_m2model = b.m2\n"               // no look to change
                                           "[spell 5347]\n"
                                           "spell_visual = 1\n"
                                           "cast_attach0_pitch = up\n",              // does not read: left out
                                           &problems);
    REQUIRE(o.spells.size() == 2);
    const auto& keys = o.spells.at(5345).look_keys;
    REQUIRE(keys.size() == 6);
    CHECK(keys[0].key == "cast_attach0_pitch");
    CHECK(keys[0].value == "90");
    CHECK(keys[2].key == "precast_righthand_m2model");
    CHECK(o.spells.at(5345).stages[0].source == SpellStageSource::SpellVisual); // the stages are the look's
    REQUIRE(problems.size() == 4);
    CHECK(problems[0].find("cast_scale is a key of before; the casting stage's keys are casting_ now "
                           "(casting_scale)") != std::string::npos);
    CHECK(problems[1].find("missile_keepeq is a key of before; the flight stage's keys are flight_ now") !=
          std::string::npos);
    CHECK(problems[2].find("[spell 5346]: its look's keys apply to no look") != std::string::npos);
    CHECK(problems[3].find("[spell 5347] cast_attach0_pitch: not a number") != std::string::npos);

    // Over the look: the cone tipped, the chest model dropped, a hand model added, the cast kit's sound replaced; the
    // head's size, for a model the look lacks, does nothing (named).
    SpellVisualLook look;
    SpellModel cone;
    cone.m2model = "Spells\\ConeofCold_Hand.m2";
    cone.attach = 0;
    cone.point = SpellPoint::LeftHand;
    look.kit(SpellKit::Cast).models.push_back(cone);
    SpellModel chest;
    chest.m2model = "Spells\\Ice_Impact_Chest.m2";
    chest.point = SpellPoint::Chest;
    look.kit(SpellKit::Impact).models.push_back(chest);
    look.kit(SpellKit::Cast).sound = {{"Sound\\old.wav", 1}};
    problems.clear();
    const SpellVisualLook changed = apply_spell_look_keys(look, keys, &problems);
    REQUIRE(changed.kit(SpellKit::Cast).models.size() == 1);
    CHECK(changed.kit(SpellKit::Cast).models[0].pitch == 90.0f);
    CHECK(changed.kit(SpellKit::Cast).models[0].point == SpellPoint::LeftHand); // the rest as it was
    CHECK(changed.kit(SpellKit::Impact).models.empty());
    REQUIRE(changed.kit(SpellKit::Precast).models.size() == 1);
    CHECK(changed.kit(SpellKit::Precast).models[0].m2model == "Spells\\Fire.m2");
    CHECK(changed.kit(SpellKit::Precast).models[0].scale == 2.0f);
    REQUIRE(changed.kit(SpellKit::Cast).sound.size() == 1);
    CHECK(changed.kit(SpellKit::Cast).sound[0].file == "Sound\\cone.wav");
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].find("precast head: the look has no such model") != std::string::npos);
    // The look itself is not changed.
    CHECK(look.kit(SpellKit::Cast).models[0].pitch == 0.0f);

    // In spell_visuals.txt, a model named none is left out.
    problems.clear();
    const auto looks = parse_spell_visuals("[spell_visual 5]\nprecast_head_m2model = none\n"
                                           "cast_head_m2model = a.m2\n",
                                           &problems);
    CHECK(problems.empty());
    CHECK(looks.at(5).kit(SpellKit::Precast).models.empty());
    CHECK(looks.at(5).kit(SpellKit::Cast).models.size() == 1);
}

TEST_CASE("M2 spell looks: a block tried in game takes the file's place, says what each stage plays, and goes") {
    test::ScratchDir dir("m2_tried_spells");
    write_bytes(dir.path() / "m2" / "Glow.m2", make_m2(crate()));
    write_bytes(dir.path() / "m2" / "Glow00.skin", crate_skin({batch(0, 0, 0)}));
    write_text(dir.path() / "m2" / "eqspell_overrides.txt", "[spell 100]\n"
                                                            "casting_m2model = Spells\\Glow.m2\n"
                                                            "[effect 7]\n"
                                                            "landing_m2model = Spells\\Missing.m2\n"
                                                            "landing_scale = 2\n");
    write_text(dir.path() / "m2" / "spell_visuals.txt", "[spell_visual 1000000001]\n"
                                                        "precast_head_m2model = Spells\\Glow.m2\n"
                                                        "precast_sound = Sound\\NotThere.wav\n");
    REQUIRE(game::register_m2_effects());
    texture_overrides().set_folder(dir.path());
    const game::SpellStageRequest spell{100, 7, game::EffectStage::Cast};

    // The file's blocks: the spell's for its cast, the effect's for its landing.
    auto lines = game::describe_extra_spell(spell);
    REQUIRE(lines.size() == 4);
    CHECK(lines[0] == "casting: m2model Spells\\Glow.m2, from m2/eqspell_overrides.txt [spell 100]");
    CHECK(lines[1] == "landing: m2model Spells\\Missing.m2, scale 2, from m2/eqspell_overrides.txt [effect 7] "
                      "(does not read: the log says why; EQ's own plays)");
    CHECK(lines[2] == "flight: no block gives it: EQ's own plays");
    CHECK(lines[3] == "lasting: no block gives it: EQ's own plays");

    // Tried: the whole [spell 100] block in place of the file's, its look for every stage it does not give.
    std::string why;
    REQUIRE(game::try_extra_spell_block(false, 100, "spell_visual = 1000000001\nlanding_m2model = none\n", &why));
    lines = game::describe_extra_spell(spell);
    REQUIRE(lines.size() >= 8);
    CHECK(lines[0] == "casting: spell_visual 1000000001, from /debug_m2_spell_change [spell 100]");
    CHECK(lines[1] == "  precast on the caster: head Spells\\Glow.m2; sound Sound\\NotThere.wav (not found)");
    CHECK(lines[2] == "landing: none, from /debug_m2_spell_change [spell 100]: nothing plays, and no sound");
    CHECK(lines[3] == "flight: spell_visual 1000000001, from /debug_m2_spell_change [spell 100]");
    CHECK(lines[4] == "  missile in flight: nothing");
    CHECK(lines[5] == "  no model at this stage: EQ's own effect plays");
    // It plays: the landing is silenced and drawn as nothing.
    bool replaces = false;
    std::vector<game::StageEffect> runs;
    CHECK(game::m2_spell_effect({100, 7, game::EffectStage::Impact}, runs, replaces));
    CHECK(runs.empty());
    CHECK(replaces);

    // A look that is nowhere: said so, and why.
    REQUIRE(game::try_extra_spell_block(false, 100, "spell_visual = 1000000002\n", &why));
    lines = game::describe_extra_spell(spell);
    REQUIRE(lines.size() >= 2);
    CHECK(lines[0] == "casting: its look is not found: EQ's own plays");
    CHECK(lines[1].find("spell_visual 1000000002 is neither in m2/spell_visuals.txt") != std::string::npos);

    // What is refused: a value that does not read, an unknown key, and a block giving no stage.
    CHECK_FALSE(game::try_extra_spell_block(false, 100, "landing_scale = big\n", &why));
    CHECK(why.find("landing_scale") != std::string::npos);
    CHECK_FALSE(game::try_extra_spell_block(false, 100, "landing_colour = red\n", &why));
    CHECK(why.find("landing_colour") != std::string::npos);
    CHECK_FALSE(game::try_extra_spell_block(true, 7, "landing_scale = 2\n", &why));
    CHECK(why.find("its keys name nothing to play") != std::string::npos);
    CHECK_FALSE(game::try_extra_spell_block(true, 7, "# nothing\n", &why));
    CHECK(why.find("gives no stage") != std::string::npos);

    // Put back: the file's block again; once only.
    CHECK(game::untry_extra_spell_blocks(false, 100));
    CHECK_FALSE(game::untry_extra_spell_blocks(false, 100));
    lines = game::describe_extra_spell(spell);
    REQUIRE_FALSE(lines.empty());
    CHECK(lines[0] == "casting: m2model Spells\\Glow.m2, from m2/eqspell_overrides.txt [spell 100]");
    // An effect's block, and every one at once.
    REQUIRE(game::try_extra_spell_block(true, 7, "landing_m2model = Spells\\Glow.m2\n", &why));
    CHECK(game::describe_extra_spell(spell)[1] == "landing: m2model Spells\\Glow.m2, from /debug_m2_spell_change "
                                                 "[effect 7]");
    CHECK(game::untry_extra_spell_blocks(false, 0));
    CHECK_FALSE(game::untry_extra_spell_blocks(true, 7));
    texture_overrides().set_folder({});
}

// HAILSTONE_MPQ_DIR: a real archive folder's spell tables read whole, and spell_visuals.txt as m2spells writes it
// reads back as the same looks, without a problem.
TEST_CASE("M2 spell looks: a real archive folder's spell tables, written and read back") {
    const char* env = std::getenv("HAILSTONE_MPQ_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_MPQ_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open(std::filesystem::path(std::u8string(env, env + std::strlen(env))));
    std::vector<std::string> problems;
    const auto tables = SpellDbcTables::read(*set, true, &problems);
    CHECK(problems.empty());
    const std::string text = write_spell_visuals(tables);
    std::vector<std::string> read_problems;
    const auto back = parse_spell_visuals(text, &read_problems);
    CHECK(read_problems.empty());
    CHECK(back.size() > 1000);
    std::size_t models = 0;
    for (const auto& [id, look] : back) {
        const auto from = tables.visual(id);
        REQUIRE(from);
        for (std::size_t k = 0; k < kSpellKitCount; ++k) {
            REQUIRE(from->kits[k].models.size() == look.kits[k].models.size());
            for (std::size_t i = 0; i < look.kits[k].models.size(); ++i) {
                CHECK(from->kits[k].models[i].m2model == look.kits[k].models[i].m2model);
                CHECK(from->kits[k].models[i].point == look.kits[k].models[i].point);
            }
            CHECK(from->kits[k].sound.size() == look.kits[k].sound.size());
            models += look.kits[k].models.size();
        }
    }
    MESSAGE(back.size() << " looks, " << models << " models");
    CHECK(tables.visual_of_spell(133) > 0);
}

TEST_CASE("M2 spell effects: the model's mesh, posed, with its batches' colour, transparency and texture motion") {
    // One batch, the crate's quad, coloured (0.5, 0.25, 1) at alpha 0.5, its transparency 0.5, its texture moved a
    // quarter across.
    auto b = make_m2(crate());
    std::vector<std::byte> anim;
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
    auto fixed = [](float f) {
        ByteWriter w;
        w.le(static_cast<std::int16_t>(std::lround(f * 32767.0f)));
        return w.take();
    };
    std::vector<std::byte> color(40);
    put_track(b, anim, color, 0, constant_track(vec3_bytes({{0.5f, 0.25f, 1.0f}})));
    put_track(b, anim, color, 20, constant_track(fixed(0.5f)));
    put_array(b, 72, 1, color);
    std::vector<std::byte> weight(20);
    put_track(b, anim, weight, 0, constant_track(fixed(0.5f)));
    put_array(b, 88, 1, weight);
    std::vector<std::byte> transform(60);
    put_track(b, anim, transform, 0, constant_track(vec3_bytes({{0.25f, 0.0f, 0.0f}})));
    put_array(b, 96, 1, transform);
    ByteWriter zero;
    zero.le(std::uint16_t{0});
    const auto zero_bytes = zero.take();
    put_array(b, 144, 1, zero_bytes);
    put_array(b, 152, 1, zero_bytes);
    std::string why;
    auto model = read_m2(b, &why);
    REQUIRE_MESSAGE(model, why);
    REQUIRE_MESSAGE(model->animation_error.empty(), model->animation_error);
    REQUIRE(model->colors.size() == 1);
    REQUIRE(model->texture_weights.size() == 1);
    REQUIRE(model->texture_transforms.size() == 1);
    M2Skin::Batch batch_ = batch(0, 0, 0);
    batch_.color = 0;
    batch_.transparency_combo = 0;
    batch_.transform_combo = 0;
    const glm::vec4 c = m2_batch_color(*model, batch_, 0, 0, 0);
    CHECK(c.r == doctest::Approx(0.5f));
    CHECK(c.g == doctest::Approx(0.25f));
    CHECK(c.a == doctest::Approx(0.25f).epsilon(1e-3));
    CHECK(glm::vec2(m2_batch_uv_transform(*model, batch_, 0, 0, 0) * glm::vec3(0.5f, 0.5f, 1.0f)).x ==
          doctest::Approx(0.75f));

    auto skin = read_m2_skin(crate_skin({batch_}), &why);
    REQUIRE_MESSAGE(skin, why);
    auto run = game::make_m2_effect(std::make_shared<const M2Model>(std::move(*model)),
                                    std::make_shared<const M2Skin>(std::move(*skin)), 2.0f, 1.0f);
    REQUIRE(run); // a mesh and no emitters: drawn all the same
    REQUIRE(run->update(0.1f, glm::translate(glm::mat4(1.0f), glm::vec3(10, 0, 0))));
    std::vector<game::EffectLayer> layers;
    run->layers(layers);
    REQUIRE(layers.size() == 1);
    const auto& mesh = layers[0];
    CHECK(mesh.texture == "world\\crates\\crate.blp");
    CHECK_FALSE(mesh.additive); // blend 0
    CHECK(mesh.quads.empty());
    REQUIRE(mesh.triangles.size() == 6); // the quad's two triangles
    CHECK(mesh.triangles[1].position == glm::vec3(12, 0, 0)); // (1, 0, 0) at scale 2, moved to x 10
    CHECK(mesh.triangles[1].uv.x == doctest::Approx(1.25f));  // u 1, a quarter on
    CHECK(mesh.triangles[0].color.a == doctest::Approx(0.25f).epsilon(1e-3));
}

TEST_CASE("M2 spell effects: a mesh layer's texture repeats as its M2 texture's flags say") {
    auto model = read_m2(make_m2(crate()));
    REQUIRE(model);
    model->textures[0].flags = 0x2; // wraps up and down only
    const auto skin = read_m2_skin(crate_skin({batch(0, 0, 0)}));
    REQUIRE(skin);
    auto run = game::make_m2_effect(std::make_shared<const M2Model>(*model), std::make_shared<const M2Skin>(*skin),
                                    1.0f, -1.0f);
    REQUIRE(run);
    run->update(0.1f, glm::mat4(1.0f));
    std::vector<game::EffectLayer> layers;
    run->layers(layers);
    REQUIRE(layers.size() == 1);
    CHECK(layers[0].wrap == 2);
    // Its still emitter's definition carries it to the renderer (render/particle_renderer.cpp wrap_bits); a clamped
    // layer of the same texture is another definition.
    game::ParticleSystem particles;
    game::EffectStills stills;
    stills.show(particles, 1, layers, 0, 4);
    auto clamped = layers;
    clamped[0].wrap = 0;
    stills.show(particles, 10, clamped, 0, 4);
    REQUIRE(particles.definitions().size() == 2);
    CHECK(particles.definitions()[0].wrap == 2);
    CHECK(particles.definitions()[1].wrap == 0);
}

TEST_CASE("M2: billboard bones turn to the camera, keeping their size and their pivot's place") {
    M2Model m;
    m.bones.resize(2);
    m.bones[0].flags = 0x8; // spherical
    m.bones[0].pivot = glm::vec3(1, 2, 3);
    m.bones[1].flags = 0x40; // about its z
    m.bones[1].pivot = glm::vec3(1, 2, 3);
    auto near = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) < 1e-4f; };

    // Not given a camera: as they are.
    CHECK(m2_pose(m, 0, 0)[0] == glm::mat4(1.0f));

    // Seen from +y, level: x towards the eye, y to its right (-x), z up.
    const glm::mat4 level = glm::lookAtRH(glm::vec3(0, 10, 0), glm::vec3(0), glm::vec3(0, 0, 1));
    glm::mat3 frame = m2_camera_frame(level, glm::mat4(1.0f));
    auto pose = m2_pose(m, 0, 0, 0, &frame);
    CHECK(near(glm::vec3(pose[0][0]), glm::vec3(0, 1, 0)));
    CHECK(near(glm::vec3(pose[0][1]), glm::vec3(-1, 0, 0)));
    CHECK(near(glm::vec3(pose[0][2]), glm::vec3(0, 0, 1)));
    CHECK(near(glm::vec3(pose[0] * glm::vec4(1, 2, 3, 1)), glm::vec3(1, 2, 3)));

    // From above at 45 degrees: the spherical one tips back to face it; the one about z keeps z up and turns its x
    // level towards the eye.
    const glm::mat4 above = glm::lookAtRH(glm::vec3(0, 10, 10), glm::vec3(0), glm::vec3(0, 0, 1));
    frame = m2_camera_frame(above, glm::mat4(1.0f));
    pose = m2_pose(m, 0, 0, 0, &frame);
    const float h = std::sqrt(0.5f);
    CHECK(near(glm::vec3(pose[0][0]), glm::vec3(0, h, h)));
    CHECK(near(glm::vec3(pose[0][2]), glm::vec3(0, -h, h)));
    CHECK(near(glm::vec3(pose[1][0]), glm::vec3(0, 1, 0)));
    CHECK(near(glm::vec3(pose[1][1]), glm::vec3(-1, 0, 0)));
    CHECK(near(glm::vec3(pose[1][2]), glm::vec3(0, 0, 1)));

    // Its size is kept; the model's placement (a turn, a scale) is taken into the camera's frame.
    m.bones[0].scale.sequences.resize(1);
    auto& k = m.bones[0].scale.sequences[0];
    k.times = {0};
    k.values = {glm::vec3(2.0f)};
    k.loaded = true;
    k.time_count = k.value_count = 1;
    const glm::mat4 placed = glm::scale(glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0, 0, 1)),
                                        glm::vec3(3.0f));
    frame = m2_camera_frame(level, placed);
    pose = m2_pose(m, 0, 0, 0, &frame);
    CHECK(glm::length(glm::vec3(pose[0][0])) == doctest::Approx(2.0f));
    // The model is turned a quarter: its x, placed in the world, still points at the eye (+y).
    const glm::vec3 eye_way = glm::vec3(placed * glm::vec4(glm::normalize(glm::vec3(pose[0][0])), 0.0f));
    CHECK(near(glm::normalize(eye_way), glm::vec3(0, 1, 0)));
}

TEST_CASE("M2: a batch's texture transform moves, then scales, then turns about the middle") {
    M2Model m;
    M2TextureTransform x;
    auto keys = [](auto value) {
        using T = decltype(value);
        typename M2Track<T>::Keys k;
        k.times = {0};
        k.values = {value};
        k.loaded = true;
        k.time_count = k.value_count = 1;
        return k;
    };
    x.translation.sequences = {keys(glm::vec3(0.1f, 0.0f, 0.0f))};
    x.scaling.sequences = {keys(glm::vec3(2.0f, 2.0f, 1.0f))};
    x.rotation.sequences = {keys(glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 0, 1)))};
    m.texture_transforms = {x};
    m.transform_lookup = {0};
    M2Skin::Batch b;
    b.transform_combo = 0;
    // (0.5, 0.5) moves to (0.6, 0.5); scaled about the middle to (0.7, 0.5); a quarter turn about it to (0.5, 0.7).
    const glm::vec2 uv(m2_batch_uv_transform(m, b, 0, 0, 0) * glm::vec3(0.5f, 0.5f, 1.0f));
    CHECK(uv.x == doctest::Approx(0.5f).epsilon(1e-5));
    CHECK(uv.y == doctest::Approx(0.7f));
    b.transform_combo = 3; // no such transform: unchanged
    CHECK(glm::vec2(m2_batch_uv_transform(m, b, 0, 0, 0) * glm::vec3(0.3f, 0.4f, 1.0f)) == glm::vec2(0.3f, 0.4f));
}

TEST_CASE("M2: an .anim file whose bone keys fit but another track's do not: the bones read, that track rests") {
    auto b = make_m2(crate());
    std::vector<std::byte> anim;
    TestBone root;
    root.rotation.interpolation = 1;
    root.rotation.sequences = {{}, {{0}, quat_bytes({about_z(180)}), 1, true}};
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20), test_sequence(4, 1000, 0)}, {root});
    const std::size_t bones_end = anim.size(); // the bone's keys end here; the emitter's come after
    TestEmitter t;
    auto rec = emitter_record(b, anim, t);
    TestTrack speed;
    speed.sequences = {{{0}, float_bytes({2.0f}), 1}, {{0}, float_bytes({5.0f}), 1, true}};
    put_track(b, anim, rec, 0x34, speed);
    put_array(b, 296, 1, rec);
    std::string why;
    auto m = read_m2(b, &why);
    REQUIRE_MESSAGE(m, why);
    REQUIRE(m->particle_emitters.size() == 1);
    std::vector<std::byte> cut(anim.begin(), anim.begin() + static_cast<std::ptrdiff_t>(bones_end));
    REQUIRE_MESSAGE(read_m2_anim(*m, 1, cut, &why), why);
    CHECK(m->unfit_anim_tracks == 1);
    CHECK(glm::angle(m2_sample(m->bones[0].rotation, *m, 1, 0, 0, glm::quat(1, 0, 0, 0))) ==
          doctest::Approx(glm::radians(180.0f)).epsilon(1e-3));
    CHECK(m2_sample(m->particle_emitters[0].speed, *m, 1, 0, 0, -1.0f) == -1.0f); // at rest
}

TEST_CASE("M2 spell effects: a tail too short to see is drawn as a quad facing the camera") {
    TestEmitter still;
    still.flags = M2ParticleFlags::kTail;
    still.speed = 0.0f; // its particles do not move: their tails have no length
    auto b = make_m2(crate());
    std::vector<std::byte> anim;
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
    put_array(b, 296, 1, emitter_record(b, anim, still));
    std::string why;
    auto model = read_m2(b, &why);
    REQUIRE_MESSAGE(model, why);
    auto run = game::make_m2_effect(std::make_shared<const M2Model>(std::move(*model)), nullptr, 1.0f, 1.0f);
    REQUIRE(run);
    for (int f = 0; f < 3; ++f) run->update(0.1f, glm::mat4(1.0f));
    std::vector<game::EffectLayer> layers;
    run->layers(layers);
    REQUIRE(layers.size() == 1);
    CHECK_FALSE(layers[0].streak);
    REQUIRE(layers[0].quads.size() == 3);
    CHECK(layers[0].quads[0].size == glm::vec2(2, 4));
}

TEST_CASE("M2 items: an item's emitters play as its own effect, placed and turned as it; its still mesh draws and "
          "animates the rest") {
    REQUIRE(register_m2_models());
    test::ScratchDir dir("m2_item_parts");
    // A weapon with a spark emitter, its quad opaque and its triangle added with alpha (blend 4), both on still bones.
    TestM2 sparking = crate();
    sparking.materials.push_back({0, 4});
    auto b = make_m2(sparking);
    std::vector<std::byte> anim;
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
    TestEmitter spark;
    spark.flags = M2ParticleFlags::kHead;
    put_array(b, 296, 1, emitter_record(b, anim, spark));
    const auto archives = dir.path() / "archives";
    write_bytes(archives / "items.MPQ",
                test::make_mpq({test::MpqTestFile{"Item\\ObjectComponents\\Weapon\\Spark_Test.m2", b},
                                test::MpqTestFile{"Item\\ObjectComponents\\Weapon\\Spark_Test00.skin",
                                                  crate_skin({batch(0, 0, 0), batch(1, 3, 0)})}}));
    write_text(dir.path() / "m2" / "assets.txt", "mpq = archives\n");
    write_text(dir.path() / "m2" / "eq_item_model_overrides.txt",
               "[model 1000000004]\n"
               "m2model = Item\\ObjectComponents\\Weapon\\Spark_Test.m2\n"
               "scale = 2\n"
               "turn = 90\n"
               "offset = 0 0 1\n"
               "[model 1000000005]\n"
               "m2model = Item\\ObjectComponents\\Weapon\\Spark_Test.m2\n"
               "own_effects = no\n");
    texture_overrides().set_folder(dir.path());

    const auto moving = extra_item_glows(1000000004u);
    REQUIRE(moving.size() == 1);
    CHECK(moving[0].own);
    CHECK(moving[0].model == "Item\\ObjectComponents\\Weapon\\Spark_Test.m2");
    CHECK(moving[0].position == glm::vec3(0, 0, 1));
    CHECK(moving[0].scale == 4.0f);
    const glm::vec3 turned = moving[0].turn * glm::vec3(1, 0, 0);
    CHECK(turned.x == doctest::Approx(0.0f).epsilon(1e-5));
    CHECK(turned.y == doctest::Approx(1.0f));
    // Both batches are on still bones: the still mesh draws them, the add marked to be scaled by its alpha.
    const auto item = find_extra_item_model(1000000004u);
    REQUIRE(item);
    REQUIRE(item->mesh.parts.size() == 2);
    CHECK(item->mesh.materials[item->mesh.parts[1].material].additive_by_alpha);
    // own_effects = no: no effect, and the still mesh is drawn as a zone's object is.
    CHECK(extra_item_glows(1000000005u).empty());
    const auto whole = find_extra_item_model(1000000005u);
    REQUIRE(whole);
    CHECK(whole->mesh.parts.size() == 2);
    CHECK_FALSE(whole->mesh.materials[whole->mesh.parts[1].material].additive_by_alpha);

    texture_overrides().set_folder({});
    close_mpq_archives(); // (both settings let go: the scratch folder is removed next)
}

TEST_CASE("M2 items: an item whose parts move is held with its own bones to pose; one whose every part moves draws") {
    REQUIRE(register_m2_models());
    test::ScratchDir dir("m2_item_bones");
    // Every vertex on bone 1, which turns half about z over its first sequence's second; bone 0 holds still. Before,
    // its still mesh left out every batch, and it was not drawn at all.
    TestM2 spinning = crate();
    for (M2Vertex& v : spinning.vertices) {
        v.bone_indices = {1, 0, 0, 0};
        v.bone_weights = {255, 0, 0, 0};
    }
    auto b = make_m2(spinning);
    std::vector<std::byte> anim;
    TestBone spinner;
    spinner.parent = 0;
    spinner.rotation.interpolation = 1;
    spinner.rotation.sequences = {{{0, 1000}, quat_bytes({about_z(0), about_z(180)}), 2}};
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}, spinner});
    const auto archives = dir.path() / "archives";
    write_bytes(archives / "items.MPQ",
                test::make_mpq({test::MpqTestFile{"Item\\ObjectComponents\\Weapon\\Spin_Test.m2", b},
                                test::MpqTestFile{"Item\\ObjectComponents\\Weapon\\Spin_Test00.skin",
                                                  crate_skin({batch(0, 0, 0), batch(1, 0, 0)})}}));
    write_text(dir.path() / "m2" / "assets.txt", "mpq = archives\n");
    write_text(dir.path() / "m2" / "eq_item_model_overrides.txt",
               "[model 1000000016]\n"
               "m2model = Item\\ObjectComponents\\Weapon\\Spin_Test.m2\n"
               "turn = 90\n"
               "[model 1000000017]\n"
               "m2model = Item\\ObjectComponents\\Weapon\\Spin_Test.m2\n"
               "own_effects = no\n");
    texture_overrides().set_folder(dir.path());

    const auto item = find_extra_item_model(1000000016u);
    REQUIRE(item);
    CHECK(item->mesh.parts.size() == 2);
    REQUIRE(item->bones);
    REQUIRE(item->bones->poser);
    CHECK(item->bones->poser->bone_count() == 2);
    REQUIRE(item->bones->bones.size() == item->mesh.vertices.size());
    REQUIRE(item->bones->weights.size() == item->mesh.vertices.size());
    CHECK(item->bones->bones[0][0] == 1);
    CHECK(item->bones->weights[0].x == doctest::Approx(1.0f));
    // Its placement takes the model's space to the mesh's: (1, 0, 0) made twice its size (the items' 2) and turned a
    // quarter is the mesh's vertex 1.
    const glm::vec3 placed = glm::vec3(item->bones->place * glm::vec4(1, 0, 0, 1));
    CHECK(placed.x == doctest::Approx(item->mesh.vertices[1].position.x).epsilon(1e-5));
    CHECK(placed.y == doctest::Approx(item->mesh.vertices[1].position.y));
    CHECK(placed.y == doctest::Approx(2.0f));
    // Posed on the scene clock: halfway through the sequence bone 1 has turned a quarter, and the sequence loops.
    std::vector<glm::mat4> pose;
    for (const std::uint64_t t : {500u, 1500u}) {
        item->bones->poser->pose(t, nullptr, glm::mat4(1.0f), pose);
        REQUIRE(pose.size() == 2);
        CHECK(pose[0] == glm::mat4(1.0f));
        const glm::vec3 turned = glm::vec3(pose[1] * glm::vec4(1, 0, 0, 1));
        CHECK(turned.x == doctest::Approx(0.0f).epsilon(1e-3));
        CHECK(turned.y == doctest::Approx(1.0f).epsilon(1e-3));
    }
    // No emitters or ribbons: nothing for its own effect to play.
    CHECK(extra_item_glows(1000000016u).empty());
    // own_effects = no: held still, as a zone's object is.
    const auto still = find_extra_item_model(1000000017u);
    REQUIRE(still);
    CHECK_FALSE(still->bones);
    CHECK(still->mesh.parts.size() == 2);

    texture_overrides().set_folder({});
    close_mpq_archives(); // (both settings let go: the scratch folder is removed next)
}

TEST_CASE("M2: the texture pack's m2/assets.txt names the archive folder") {
    const std::filesystem::path pack = std::filesystem::path("packs") / "mine";
    std::vector<std::string> problems;
    const PackAssets a = parse_pack_assets("# the archives\n"
                                           "mpq = other/Data   # relative to the pack\n"
                                           "MPQ_Locale = deDE\n"
                                           "texture = x\n"
                                           "no key here\n"
                                           "mpq =\n",
                                           pack, &problems);
    CHECK(a.mpq == pack / "other/Data");
    CHECK(a.mpq_locale == "deDE");
    REQUIRE(problems.size() == 3);
    CHECK(problems[0].starts_with("line 4: "));
    CHECK(problems[1].starts_with("line 5: "));
    CHECK(problems[2].starts_with("line 6: "));
    const auto absolute = std::filesystem::absolute("elsewhere");
    CHECK(parse_pack_assets("mpq = " + path_utf8(absolute), pack).mpq == absolute);
    CHECK(parse_pack_assets("", pack).mpq.empty());
    // item_scale: the built-in 2 when not given; a number above 0.
    CHECK(a.item_scale == kM2ItemToEqScale);
    CHECK(kM2ItemToEqScale == 2.0f);
    CHECK(parse_pack_assets("item_scale = 1", pack).item_scale == 1.0f);
    problems.clear();
    CHECK(parse_pack_assets("item_scale = 0\nitem_scale = big", pack, &problems).item_scale == kM2ItemToEqScale);
    CHECK(problems.size() == 2);
    // spell_scale: the built-in 10 when not given; a number above 0.
    CHECK(a.spell_scale == kM2SpellToEqScale);
    CHECK(kM2SpellToEqScale == 10.0f);
    CHECK(parse_pack_assets("spell_scale = 1", pack).spell_scale == 1.0f);
    problems.clear();
    CHECK(parse_pack_assets("spell_scale = -2\nspell_scale = big", pack, &problems).spell_scale == kM2SpellToEqScale);
    CHECK(problems.size() == 2);
    // casc: a local CASC install searched after the archives, relative to the pack; casc_product: which product.
    problems.clear();
    const PackAssets c = parse_pack_assets("casc = wow\nCASC_Product = wow_classic\ncasc =\n", pack, &problems);
    CHECK(c.casc.folder == pack / "wow");
    CHECK(c.casc.product == "wow_classic");
    CHECK(c.mpq.empty());
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].starts_with("line 3: "));
    CHECK(parse_pack_assets("mpq = x", pack).casc.folder.empty());

    // The pack in use gives the archives; another pack, or none, gives its own or none.
    test::ScratchDir dir("m2_pack_assets");
    write_bytes(dir.path() / "one" / "archives" / "a.MPQ",
                test::make_mpq({test::MpqTestFile{"Item\\Test.txt", std::vector<std::byte>(4, std::byte{1})}}));
    write_text(dir.path() / "one" / "m2" / "assets.txt", "mpq = archives\n");
    std::filesystem::create_directories(dir.path() / "two" / "m2");
    set_mpq_folder(dir.path() / "one" / "archives"); // set elsewhere: the pack's file is what counts
    texture_overrides().set_folder(dir.path() / "two");
    CHECK_FALSE(pack_archives());
    texture_overrides().set_folder(dir.path() / "one");
    const auto one = pack_archives();
    REQUIRE(one);
    CHECK(one->read("Item\\Test.txt"));
    CHECK(pack_archives() == one); // kept while the pack is
    texture_overrides().set_folder({});
    CHECK_FALSE(pack_archives());
}

TEST_CASE("M2: a ribbon leaves edges behind its moving point, ages them and drops them past their lifetime") {
    M2Model m;
    M2Ribbon r;
    r.edges_per_second = 10.0f;
    r.edge_lifetime = 1.0f;
    r.rows = 2;
    r.cols = 2;
    m.ribbons.push_back(r);
    M2RibbonRun run(m, 0);
    CHECK(run.strip().empty());
    CHECK(run.u0() == 0.0f);
    CHECK(run.u_span() == 0.5f);
    CHECK(run.v_span() == 0.5f);

    // The point moves along x at a unit a second; its y axis is up, so each edge runs from y -10 to y +10 (the
    // heights' rest values, their tracks having no keys).
    auto at = [](float x) { return glm::translate(glm::mat4(1.0f), glm::vec3(x, 0, 0)); };
    run.update(0.1f, 0, 0, 0, at(0.0f));
    auto strip = run.strip();
    REQUIRE(strip.size() == 2); // the first step is an edge's time: one edge, and the newest at the point
    CHECK(strip[0].below.y == doctest::Approx(-10.0f));
    CHECK(strip[0].above.y == doctest::Approx(10.0f));
    CHECK(strip[1].age == 0.0f);

    float x = 0.0f;
    for (int i = 0; i < 20; ++i) {
        x += 0.1f;
        run.update(0.1f, 0, 0, 0, at(x));
    }
    strip = run.strip();
    // A lifetime's edges at ten a second, room for no more than its 12.
    CHECK(strip.size() >= 10);
    CHECK(strip.size() <= 12);
    CHECK(strip.back().below.x == doctest::Approx(x));
    for (std::size_t i = 0; i + 1 < strip.size(); ++i) {
        CHECK(strip[i].age <= 1.0f);
        CHECK(strip[i].age >= strip[i + 1].age);     // oldest first
        CHECK(strip[i].below.x <= strip[i + 1].below.x + 1e-4f); // left behind
    }
    // An edge's place is where the point was when it was left: about its age back.
    const auto& mid = strip[strip.size() / 2];
    CHECK(mid.below.x == doctest::Approx(x - mid.age).epsilon(0.05));

    // Off: no more edges; those left are gone after their lifetime.
    run.set_emitting(false);
    for (int i = 0; i < 12; ++i) run.update(0.1f, 0, 0, 0, at(x));
    CHECK(run.strip().empty());
}

TEST_CASE("M2: a ribbon's edges fall with its gravity, and a hidden ribbon leaves none") {
    M2Model m;
    M2Ribbon r;
    r.edges_per_second = 20.0f;
    r.edge_lifetime = 1.0f;
    r.gravity = -2.0f;
    m.ribbons.push_back(r);
    M2RibbonRun run(m, 0);
    for (int i = 0; i < 10; ++i) run.update(0.05f, 0, 0, 0, glm::mat4(1.0f));
    auto strip = run.strip();
    REQUIRE(strip.size() > 2);
    // About gravity times its age squared below where it was left; the newest, at the point, does not fall.
    const float age = strip.front().age;
    CHECK(age > 0.3f);
    CHECK(strip.front().below.z < 0.0f);
    CHECK(strip.front().below.z == doctest::Approx(-2.0f * age * age).epsilon(0.1));
    CHECK(strip.back().below.z == doctest::Approx(0.0f));
    CHECK(strip.front().above.z - strip.front().below.z == doctest::Approx(0.0f));

    // Its visibility track at 0: it leaves no edges.
    M2Model hidden = m;
    auto& v = hidden.ribbons[0].visibility;
    v.sequences.resize(1);
    v.sequences[0].times = {0};
    v.sequences[0].values = {0.0f};
    v.sequences[0].loaded = true;
    v.sequences[0].time_count = v.sequences[0].value_count = 1;
    M2RibbonRun none(hidden, 0);
    for (int i = 0; i < 10; ++i) none.update(0.05f, 0, 0, 0, glm::mat4(1.0f));
    CHECK(none.strip().empty());
}

TEST_CASE("M2 effects: a model's ribbon is drawn as triangles of its texture, a held item's too") {
    auto m = std::make_shared<M2Model>();
    m->textures.push_back({0, 0, "Spells\\Ribbon_Test.blp"});
    m->textures.push_back({2, 0, ""}); // the item's own: not drawn on a ribbon
    m->materials.push_back({0, 4});
    M2Ribbon r;
    r.edges_per_second = 10.0f;
    r.edge_lifetime = 1.0f;
    r.textures = {0, 1};
    r.materials = {0, 0};
    m->ribbons.push_back(r);
    CHECK(m2_has_item_effects(*m, M2Skin{}));

    for (const bool item_parts : {false, true}) {
        auto run = game::make_m2_effect(m, nullptr, 1.0f, -1.0f, item_parts);
        REQUIRE(run);
        for (int i = 0; i < 5; ++i)
            run->update(0.1f, glm::translate(glm::mat4(1.0f), glm::vec3(0.1f * static_cast<float>(i), 0, 0)));
        std::vector<game::EffectLayer> layers;
        run->layers(layers);
        REQUIRE(layers.size() == 1);
        CHECK(layers[0].texture == "spells\\ribbon_test.blp");
        CHECK(layers[0].additive);
        CHECK(layers[0].wrap == 0);
        REQUIRE(layers[0].triangles.size() >= 12);
        CHECK(layers[0].triangles.size() % 6 == 0);
        // Its texture runs from u 0 at the point back along its age; v from 0 below to 1 above.
        float u_max = 0.0f;
        for (const auto& c : layers[0].triangles) {
            CHECK(c.uv.y >= 0.0f);
            CHECK(c.uv.y <= 1.0f);
            u_max = std::max(u_max, c.uv.x);
        }
        CHECK(u_max > 0.2f);
        CHECK(u_max <= 1.0f);
    }
}

namespace {

// A .skel file (made at the end of this file).
std::vector<std::byte> make_skel(const std::vector<std::uint32_t>& loops, const std::vector<M2Sequence>& seqs,
                                 const std::vector<TestBone>& bones, std::vector<std::byte>& anim,
                                 const std::vector<std::pair<std::string, std::vector<std::byte>>>& others = {});

} // namespace

namespace hailstone::test {

M2FuzzSeeds m2_fuzz_seeds() {
    M2FuzzSeeds s;
    // Two bones, a sequence in the model and one in the .anim file, a global sequence, an emitter and a ribbon.
    const std::vector<M2Sequence> seqs = {test_sequence(0, 1000, 0x20), test_sequence(4, 1000, 0)};
    TestBone root;
    root.rotation.interpolation = 1;
    root.rotation.sequences = {{{0, 1000}, quat_bytes({about_z(0), about_z(90)}), 2},
                               {{0}, quat_bytes({about_z(180)}), 1, true}};
    root.translation.interpolation = 1;
    root.translation.global_sequence = 0;
    root.translation.sequences = {{{0, 500}, vec3_bytes({{0, 0, 0}, {0, 0, 2}}), 2}};
    TestBone child;
    child.parent = 0;
    child.scale.interpolation = 3;
    child.scale.sequences = {{{0, 1000},
                              vec3_bytes({{1, 1, 1}, {0, 0, 0}, {0, 0, 0}, {3, 3, 3}, {0, 0, 0}, {0, 0, 0}}),
                              2}};
    s.model = make_m2(crate());
    add_animation(s.model, s.anim, {500}, seqs, {root, child});
    TestEmitter twinkling;
    twinkling.twinkle_on_off = 0.5f;
    put_array(s.model, 296, 1, emitter_record(s.model, s.anim, twinkling));
    std::vector<std::byte> r(176);
    put32(r, 0, 9);
    put_bytes(r, 0x74, float_bytes({30.0f, 0.5f, 1.0f}));
    put_array(s.model, 288, 1, r);
    add_attachments(s.model, {{0, 0, {1, 0, 0}}}, {0});
    s.skin = crate_skin({batch(0, 0, 0), batch(1, 1, 0)});
    // The same in the chunked kind: the model in an MD21 chunk with the chunks naming its files by number, and the
    // .anim file in AFM2 and AFSB chunks.
    auto chunk = [](std::vector<std::byte>& out, const char* tag, const std::vector<std::byte>& body) {
        ByteWriter w;
        w.bytes(std::as_bytes(std::span(tag, 4)));
        w.le(static_cast<std::uint32_t>(body.size()));
        w.bytes(body);
        const auto bytes = w.take();
        out.insert(out.end(), bytes.begin(), bytes.end());
    };
    ByteWriter ids;
    for (std::uint32_t id : {916542u, 100u}) ids.le(id);
    const auto skins = ids.take();
    for (std::uint32_t id : {775194u, 0u}) ids.le(id);
    const auto textures = ids.take();
    ids.le(std::uint16_t{4});
    ids.le(std::uint16_t{0});
    ids.le(std::uint32_t{555});
    const auto anims = ids.take();
    chunk(s.chunked_model, "MD21", s.model);
    chunk(s.chunked_model, "SFID", skins);
    chunk(s.chunked_model, "TXID", textures);
    chunk(s.chunked_model, "AFID", anims);
    chunk(s.chunked_anim, "AFM2", s.anim);
    chunk(s.chunked_anim, "AFSB", s.anim);
    // A shared skeleton of the same bones and sequences (fileid 40), its parent (50) of the same, and the chunked model
    // naming the first by SKID.
    std::vector<std::byte> skeleton_anim;
    ByteWriter parent_id;
    for (std::uint32_t v : {0u, 0u, 50u, 0u}) parent_id.le(v);
    s.skeleton = make_skel({500}, seqs, {root, child}, skeleton_anim, {{"AFID", anims}, {"SKPD", parent_id.take()}});
    s.skeleton_parent = make_skel({500}, seqs, {root, child}, skeleton_anim, {{"AFID", anims}});
    s.skeleton_model = s.chunked_model;
    ByteWriter skid;
    skid.le(std::uint32_t{40});
    chunk(s.skeleton_model, "SKID", skid.take());
    TestDbc t;
    t.fields = 3;
    t.rows = {{7, t.str("Spells\\Glow.mdx"), 0x3fc00000u}, {9, t.str("Other"), 0}};
    s.dbc = t.bytes();
    {
        std::vector<Db2TestField> f(5);
        f[0] = {0, 32, 0};
        f[1] = {32, 6, 5, 32, 6};
        f[2] = {38, 2, 3, 38, 2, 0, {5, 6, 7}};
        f[3] = {40, 1, 4, 40, 1, 2, {1, 2, 3, 4}};
        f[4] = {41, 0, 2, 9, 0, 0, {}, {{2, 8}}};
        Db2TestSection a, b;
        for (std::uint32_t id : {1u, 2u}) {
            std::vector<std::byte> rec(8);
            put_bits(rec, 0, 32, id);
            put_bits(rec, 32, 6, 61);
            put_bits(rec, 38, 2, id);
            put_bits(rec, 40, 1, 1);
            a.records.insert(a.records.end(), rec.begin(), rec.end());
        }
        a.strings = {'a', '\0'};
        b.records.resize(8);
        put_bits(b.records, 0, 32, 3);
        b.copies = {{4, 1}};
        b.parents = {{90, 0}};
        s.db2 = make_db2(8, 0, f, {a, b});
    }
    return s;
}

} // namespace hailstone::test

TEST_CASE("M2 creatures' own emitters: on the spawn's bones as drawn, sized by the conversion and the spawn") {
    TestEmitter head;
    head.flags = M2ParticleFlags::kHead;
    auto b = make_m2(crate());
    std::vector<std::byte> anim;
    add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
    put_array(b, 296, 1, emitter_record(b, anim, head));
    std::string why;
    auto model = read_m2(b, &why);
    REQUIRE_MESSAGE(model, why);
    auto shared = std::make_shared<const M2Model>(std::move(*model));
    CHECK_FALSE(game::make_m2_spawn_effect(std::make_shared<const M2Model>(read_m2(make_m2(crate())).value()), 3.0f));

    auto run = game::make_m2_spawn_effect(shared, 3.0f); // M2 units to the converted model's: 3
    REQUIRE(run);
    std::vector<game::EffectLayer> layers;
    // Not posed: nothing is emitted.
    for (int f = 0; f < 3; ++f) CHECK(run->update(0.1f, glm::mat4(1.0f)));
    run->layers(layers);
    CHECK(layers.empty());

    // The spawn's bone 0 drawn at x 100, the spawn at twice its model's size.
    int asked = 0;
    const game::EffectRun::SpawnBone bone = [&](int i, glm::mat4& w) {
        ++asked;
        if (i != 0) return false;
        w = glm::translate(glm::mat4(1.0f), glm::vec3(100, 0, 0));
        return true;
    };
    for (int f = 0; f < 3; ++f) {
        run->set_spawn_pose(bone, 0, static_cast<std::uint32_t>(f * 100), nullptr, 2.0f);
        CHECK(run->update(0.1f, glm::mat4(1.0f)));
    }
    CHECK(asked == 3); // only the bone its emitter hangs from, once a frame
    run->layers(layers);
    REQUIRE(layers.size() == 1);
    REQUIRE(layers[0].quads.size() == 3);
    CHECK(layers[0].quads[0].size == glm::vec2(12, 24)); // half sizes 1 x 2, doubled, at 3 x 2
    // Its offset in M2 units times the conversion's 3, from the drawn bone.
    CHECK(layers[0].quads[0].position.x == doctest::Approx(100.0f + 0.5f * 3.0f).epsilon(1e-4));

    // A frame without the spawn's pose: it emits nothing more; what it made lives on.
    run->update(0.1f, glm::mat4(1.0f));
    layers.clear();
    run->layers(layers);
    REQUIRE(layers.size() == 1);
    CHECK(layers[0].quads.size() == 3);
}

namespace {

// A chunk: its 4-byte tag, its size, its bytes.
void put_chunk(std::vector<std::byte>& out, std::string_view tag, const std::vector<std::byte>& body) {
    for (char c : tag) out.push_back(static_cast<std::byte>(c));
    ByteWriter w;
    w.le(static_cast<std::uint32_t>(body.size()));
    const auto size = w.take();
    out.insert(out.end(), size.begin(), size.end());
    out.insert(out.end(), body.begin(), body.end());
}

std::vector<std::byte> u32_bytes(std::initializer_list<std::uint32_t> values) {
    ByteWriter w;
    for (auto v : values) w.le(v);
    return w.take();
}

// The chunked kind: `model` (made as an MD20, its offsets from its own start) in an MD21 chunk, then `others`.
std::vector<std::byte> chunked(const std::vector<std::byte>& model,
                               const std::vector<std::pair<std::string, std::vector<std::byte>>>& others = {}) {
    std::vector<std::byte> out;
    put_chunk(out, "MD21", model);
    for (const auto& [tag, body] : others) put_chunk(out, tag, body);
    return out;
}

// The crate, its first texture named by number in a chunked model of `version`.
TestM2 numbered_crate(std::uint32_t version) {
    TestM2 t = crate();
    t.version = version;
    t.textures[0].file.clear();
    return t;
}

} // namespace

TEST_CASE("M2: the chunked kind (MD21): the model in its chunk, and the files it names by number") {
    ByteWriter afid;
    for (std::uint16_t v : {std::uint16_t{4}, std::uint16_t{0}}) afid.le(v);
    afid.le(std::uint32_t{555});
    const auto bytes = chunked(make_m2(numbered_crate(274)), {{"TXAC", std::vector<std::byte>(4)},
                                                              {"SFID", u32_bytes({916542, 100, 101})},
                                                              {"TXID", u32_bytes({775194, 0})},
                                                              {"AFID", afid.take()},
                                                              {"SKID", u32_bytes({777})}});
    std::string why;
    const auto m = read_m2(bytes, &why);
    REQUIRE_MESSAGE(m, why);
    CHECK(m->chunked);
    CHECK(m->version == 274);
    CHECK(m->name == "Crate");
    REQUIRE(m->vertices.size() == 7);
    CHECK(m->vertices[2].position == glm::vec3(1, 1, 0));
    // A texture of the model's own is named by its number; a replaceable one keeps no name.
    REQUIRE(m->textures.size() == 2);
    CHECK(m->textures[0].file_id == 775194);
    CHECK(m->textures[0].file == "fileid\\775194.blp");
    CHECK(m->textures[1].type == 11);
    CHECK(m->textures[1].file.empty());
    CHECK(m->skin_files == std::vector<std::uint32_t>{916542, 100, 101});
    REQUIRE(m->anim_files.size() == 1);
    CHECK(m->anim_files[0].id == 4);
    CHECK(m->anim_files[0].file_id == 555);
    CHECK(m->skeleton_file == 777);

    // The skin by number first, then by the model's name; an unchunked model's by its name alone.
    CHECK(m2_skin_names("World\\Crate.m2", bytes) ==
          std::vector<std::string>{"fileid\\916542.skin", "World\\Crate00.skin"});
    CHECK(m2_skin_names("World\\Crate.m2", make_m2(crate())) == std::vector<std::string>{"World\\Crate00.skin"});
    // A sequence's .anim file by number when the model gives one.
    CHECK(m2_anim_name("World\\Crate.m2", m->anim_files, test_sequence(4, 1000, 0)) == "fileid\\555.anim");
    CHECK(m2_anim_name("World\\Crate.m2", m->anim_files, test_sequence(5, 1000, 0)) == "World\\Crate0005-00.anim");

    // Version 272 too; an unchunked model is not chunked.
    const auto v272 = read_m2(chunked(make_m2(numbered_crate(272)), {{"TXID", u32_bytes({9})}}), &why);
    REQUIRE_MESSAGE(v272, why);
    CHECK(v272->textures[0].file == "fileid\\9.blp");
    CHECK(v272->skin_files.empty());
    CHECK_FALSE(read_m2(make_m2(crate()))->chunked);

    // Refused, each by name.
    const auto model = make_m2(numbered_crate(274));
    CHECK(error_of_m2(chunked({}, {})).find("not an M2") != std::string::npos);
    CHECK(error_of_m2(chunked(model, {{"MD21", model}})).find("two MD21") != std::string::npos);
    CHECK(error_of_m2(chunked(model, {{"SFID", {}}, {"SFID", {}}})).find("two SFID") != std::string::npos);
    CHECK(error_of_m2(chunked(model, {{"SKID", u32_bytes({1, 2})}})).find("SKID") != std::string::npos);
    auto cut = chunked(model, {{"SFID", u32_bytes({1})}});
    cut.resize(cut.size() - 1);
    CHECK(error_of_m2(cut).find("past the end") != std::string::npos);
    cut.resize(model.size() + 8 + 3);
    CHECK(error_of_m2(cut).find("cut short") != std::string::npos);
    CHECK(error_of_m2(chunked(make_m2(numbered_crate(273)))).find("version 273") != std::string::npos);
}

TEST_CASE("M2: version 274's blend time, and version 272's larger emitters with their newer flags") {
    // Version 274 keeps two 16-bit blend times, in then out; the in time is read. Version 264's is 32 bits.
    for (const std::uint32_t version : {264u, 274u}) {
        CAPTURE(version);
        auto b = make_m2(numbered_crate(version));
        std::vector<std::byte> anim;
        M2Sequence s = test_sequence(0, 1000, 0x20);
        s.blend_time = 250u | (900u << 16);
        add_animation(b, anim, {}, {s}, {TestBone{}});
        std::string why;
        const auto m = read_m2(chunked(b), &why);
        REQUIRE_MESSAGE(m, why);
        REQUIRE(m->sequences.size() == 1);
        CHECK(m->sequences[0].blend_time == (version == 274 ? 250u : (250u | (900u << 16))));
    }

    // From version 272 an emitter is 492 bytes: the second is read at 492, not 476.
    TestEmitter plain;
    TestEmitter newer;
    // Its gravity compressed: straight down at strength 236 * 0.04238648 (z turned over by the negative strength),
    // and its texture three 5-bit indices, the first drawn.
    newer.flags = M2ParticleFlags::kCompressedGravity | M2ParticleFlags::kPackedTextures;
    ByteWriter g;
    g.le(std::int8_t{0});
    g.le(std::int8_t{0});
    g.le(std::int16_t{-236});
    newer.gravity_bytes = g.take();
    newer.texture = static_cast<std::uint16_t>(1 | (5 << 5) | (7 << 10));
    for (const std::uint32_t version : {264u, 272u}) {
        CAPTURE(version);
        const std::size_t size = version == 272 ? 492 : 476;
        auto b = make_m2(numbered_crate(version));
        std::vector<std::byte> anim;
        add_animation(b, anim, {}, {test_sequence(0, 1000, 0x20)}, {TestBone{}});
        std::vector<std::byte> records;
        for (const TestEmitter* t : {&plain, &newer}) {
            auto rec = emitter_record(b, anim, *t);
            rec.resize(size);
            records.insert(records.end(), rec.begin(), rec.end());
        }
        put32(records, size, 8); // the second's id
        put_array(b, 296, 2, records);
        std::string why;
        const auto m = read_m2(b, &why);
        REQUIRE_MESSAGE(m, why);
        REQUIRE_MESSAGE(m->particle_error.empty(), m->particle_error);
        REQUIRE(m->particle_emitters.size() == 2);
        const M2ParticleEmitter& e = m->particle_emitters[1];
        CHECK(e.id == 8);
        CHECK(e.texture == 1);
        CHECK(e.gravity.stored == M2Stored::CompressedGravity);
        CHECK(m2_first_value(e.gravity, 0.0f) == doctest::Approx(236 * 0.04238648f));
        CHECK(m2_first_value(m->particle_emitters[0].gravity, 1.0f) == 0.0f);
    }

    // A compressed direction tilted from up: its z (sqrt(1 - 0.5^2)) times the strength, pulling up.
    TestEmitter tilted;
    tilted.flags = M2ParticleFlags::kCompressedGravity;
    ByteWriter t;
    t.le(std::int8_t{64});
    t.le(std::int8_t{0});
    t.le(std::int16_t{100});
    tilted.gravity_bytes = t.take();
    const auto m = model_with_emitter(tilted);
    CHECK(m2_first_value(m->particle_emitters[0].gravity, 0.0f) ==
          doctest::Approx(-std::sqrt(0.75f) * 100 * 0.04238648f));
}

TEST_CASE("M2: a chunked .anim file: its keys in its AFM2 chunk, the bones' in its AFSB chunk when it has one") {
    const std::vector<M2Sequence> seqs = {test_sequence(0, 1000, 0x20), test_sequence(4, 1000, 0)};
    TestBone root;
    root.rotation.sequences = {{{0}, quat_bytes({about_z(0)}), 1}, {{0}, quat_bytes({about_z(90)}), 1, true}};
    auto bytes = make_m2(numbered_crate(274));
    std::vector<std::byte> anim;
    add_animation(bytes, anim, {}, seqs, {root});
    const auto model = read_m2(chunked(bytes));
    REQUIRE(model);
    auto turned = [](const M2Model& m) {
        return glm::degrees(glm::angle(m2_sample(m.bones[0].rotation, m, 1, 0, 0, glm::quat(1, 0, 0, 0))));
    };
    std::string why;
    // The keys in AFM2, their offsets from its start; other chunks are passed over.
    std::vector<std::byte> afm2;
    put_chunk(afm2, "AFM2", anim);
    put_chunk(afm2, "XXXX", std::vector<std::byte>(5));
    M2Model a = *model;
    REQUIRE_MESSAGE(read_m2_anim(a, 1, afm2, &why), why);
    CHECK(turned(a) == doctest::Approx(90.0f).epsilon(1e-3));
    // The bones' keys in AFSB, the AFM2 chunk holding none of them.
    std::vector<std::byte> apart;
    put_chunk(apart, "AFM2", std::vector<std::byte>(16));
    put_chunk(apart, "AFSB", anim);
    M2Model b = *model;
    REQUIRE_MESSAGE(read_m2_anim(b, 1, apart, &why), why);
    CHECK(turned(b) == doctest::Approx(90.0f).epsilon(1e-3));
    // An AFSB chunk alone: the bones' keys, read from its payload (not from the file's start).
    std::vector<std::byte> alone;
    put_chunk(alone, "AFSB", anim);
    M2Model e = *model;
    REQUIRE_MESSAGE(read_m2_anim(e, 1, alone, &why), why);
    CHECK(turned(e) == doctest::Approx(90.0f).epsilon(1e-3));
    // Refused: two AFM2 chunks, and one past the end.
    M2Model c = *model;
    std::vector<std::byte> twice = afm2;
    put_chunk(twice, "AFM2", anim);
    CHECK_FALSE(read_m2_anim(c, 1, twice, &why));
    CHECK(why.find("two AFM2") != std::string::npos);
    std::vector<std::byte> cut = afm2;
    cut.resize(10);
    CHECK_FALSE(read_m2_anim(c, 1, cut, &why));
    CHECK(why.find("past the end") != std::string::npos);
}

namespace {

std::uint32_t get32(const std::vector<std::byte>& b, std::size_t at) {
    ByteReader r(b);
    r.seek(at);
    return r.le<std::uint32_t>();
}

// A .skel file: `loops`, `seqs` and `bones` laid out as a test model's header arrays are, each chunk the model's bytes
// with its arrays' places written at the chunk's start; `others` (AFID, SKPD, SKA1 ...) after. The .anim file's bytes
// go to `anim`.
std::vector<std::byte> make_skel(const std::vector<std::uint32_t>& loops, const std::vector<M2Sequence>& seqs,
                                 const std::vector<TestBone>& bones, std::vector<std::byte>& anim,
                                 const std::vector<std::pair<std::string, std::vector<std::byte>>>& others) {
    auto body = make_m2(crate());
    add_animation(body, anim, loops, seqs, bones);
    const std::uint32_t loop_n = get32(body, 20), loop_at = get32(body, 24), seq_n = get32(body, 28),
                        seq_at = get32(body, 32), bone_n = get32(body, 44), bone_at = get32(body, 48);
    auto sks = body;
    for (auto [at, v] : {std::pair{0, loop_n}, {4, loop_at}, {8, seq_n}, {12, seq_at}, {16, 0u}, {20, 0u}})
        put32(sks, static_cast<std::size_t>(at), v);
    auto skb = body;
    for (auto [at, v] : {std::pair{0, bone_n}, {4, bone_at}, {8, 0u}, {12, 0u}})
        put32(skb, static_cast<std::size_t>(at), v);
    std::vector<std::byte> out;
    put_chunk(out, "SKL1", std::vector<std::byte>(16));
    put_chunk(out, "SKS1", sks);
    put_chunk(out, "SKB1", skb);
    for (const auto& [tag, chunk] : others) put_chunk(out, tag, chunk);
    return out;
}

std::vector<std::byte> anim_file_entry(std::uint16_t id, std::uint16_t variation, std::uint32_t file) {
    ByteWriter w;
    w.le(id);
    w.le(variation);
    w.le(file);
    return w.take();
}

} // namespace

TEST_CASE("M2: a shared skeleton (.skel): its sequences, bones and attachments, and a parent's merged in") {
    // The parent (fileid 50): stand (turning a quarter), walk in fileid\900.anim (half a turn), run (an eighth); its
    // second bone rises 7 over its 700 ms global sequence.
    const std::vector<M2Sequence> parent_seqs = {test_sequence(0, 1000, 0x20), test_sequence(4, 1000, 0),
                                                 test_sequence(5, 1000, 0x20)};
    TestBone proot;
    proot.rotation.interpolation = 1;
    proot.rotation.sequences = {{{0, 1000}, quat_bytes({about_z(0), about_z(90)}), 2},
                                {{0}, quat_bytes({about_z(180)}), 1, true},
                                {{0}, quat_bytes({about_z(45)}), 1}};
    TestBone pchild;
    pchild.parent = 0;
    pchild.translation.interpolation = 1;
    pchild.translation.global_sequence = 0;
    pchild.translation.sequences = {{{0, 700}, vec3_bytes({{0, 0, 0}, {0, 0, 7}}), 2}};
    std::vector<std::byte> parent_anim;
    const auto parent = make_skel({700}, parent_seqs, {proot, pchild}, parent_anim,
                                  {{"AFID", anim_file_entry(4, 0, 900)}});
    // The child (fileid 40, its parent 50): its own stand (30 degrees) and sequence 13 (60), a 500 ms global sequence,
    // and an attachment; its second bone has no keys.
    const std::vector<M2Sequence> child_seqs = {test_sequence(0, 1000, 0x20), test_sequence(13, 1000, 0x20)};
    TestBone croot;
    croot.rotation.interpolation = 1;
    croot.rotation.sequences = {{{0}, quat_bytes({about_z(30)}), 1}, {{0}, quat_bytes({about_z(60)}), 1}};
    TestBone cchild;
    cchild.parent = 0;
    ByteWriter ska;
    for (std::uint32_t v : {1u, 16u, 0u, 0u}) ska.le(v);
    ska.le(std::uint32_t{11}); // the attachment's id, its bone, a pad, its place, an on / off track of nothing
    ska.le(std::uint16_t{1});
    ska.zeros(2);
    for (float f : {1.0f, 2.0f, 3.0f}) ska.f32(f);
    ska.zeros(20);
    std::vector<std::byte> child_anim;
    const auto child = make_skel({500}, child_seqs, {croot, cchild}, child_anim,
                                 {{"SKPD", u32_bytes({0, 0, 50, 0})}, {"SKA1", ska.take()}});
    std::map<std::uint32_t, std::vector<std::byte>> files = {{40, child}, {50, parent}};
    const M2FileReader read = [&](std::uint32_t id) -> std::optional<std::vector<std::byte>> {
        if (const auto f = files.find(id); f != files.end()) return f->second;
        return std::nullopt;
    };
    const auto bytes = chunked(make_m2(numbered_crate(274)), {{"SKID", u32_bytes({40})}});

    std::string why;
    auto m = read_m2(bytes, &why, read);
    REQUIRE_MESSAGE(m, why);
    REQUIRE_MESSAGE(m->animation_error.empty(), m->animation_error);
    CHECK(m->skeleton_files == std::vector<std::uint32_t>{40, 50});
    // The child's sequences, then the parent's it has not; the parent's global sequence after the child's.
    REQUIRE(m->sequences.size() == 4);
    CHECK(m->sequences[0].id == 0);
    CHECK(m->sequences[1].id == 13);
    CHECK(m->sequences[2].id == 4);
    CHECK(m->sequences[3].id == 5);
    CHECK(m->global_loops == std::vector<std::uint32_t>{500, 700});
    REQUIRE(m->bones.size() == 2);
    auto turned = [&](std::size_t seq, std::uint32_t t) {
        return glm::degrees(glm::angle(m2_sample(m->bones[0].rotation, *m, seq, t, 0, glm::quat(1, 0, 0, 0))));
    };
    CHECK(turned(0, 500) == doctest::Approx(30.0f).epsilon(1e-3)); // the child's stand, not the parent's
    CHECK(turned(1, 0) == doctest::Approx(60.0f).epsilon(1e-3));
    CHECK(turned(3, 0) == doctest::Approx(45.0f).epsilon(1e-3)); // the parent's run
    // The parent's walk, in the parent's .anim file.
    CHECK(turned(2, 0) == doctest::Approx(0.0f));
    CHECK(m2_anim_name("x.m2", m->anim_files, m->sequences[2]) == "fileid\\900.anim");
    REQUIRE_MESSAGE(read_m2_anim(*m, 2, parent_anim, &why), why);
    CHECK(turned(2, 0) == doctest::Approx(180.0f).epsilon(1e-3));
    // The second bone has no keys of its own: it takes the parent's on its global sequence, now the second.
    CHECK(m2_sample(m->bones[1].translation, *m, 0, 0, 350, glm::vec3(0)).z == doctest::Approx(3.5f));
    REQUIRE(m->attachments.size() == 1);
    CHECK(m->attachments[0].id == 11);
    CHECK(m->attachments[0].bone == 1);
    CHECK(m->attachments[0].position == glm::vec3(1, 2, 3));

    // Without a reader, or with the skeleton not there: no bones, the mesh kept, and why.
    const auto alone = read_m2(bytes, &why);
    REQUIRE(alone);
    CHECK(alone->bones.empty());
    files.erase(40);
    auto missing = read_m2(bytes, &why, read);
    REQUIRE(missing);
    CHECK(missing->bones.empty());
    CHECK_FALSE(missing->vertices.empty());
    CHECK(missing->animation_error.find("fileid\\40.skel is not there") != std::string::npos);
    // Refused: a parent of other bones, and a skeleton its own parent.
    std::vector<std::byte> unused;
    files[40] = make_skel({}, child_seqs, {croot}, unused, {{"SKPD", u32_bytes({0, 0, 50, 0})}});
    CHECK(read_m2(bytes, &why, read)->animation_error.find("1 bones, its parent 2") != std::string::npos);
    files[40] = make_skel({}, child_seqs, {croot}, unused, {{"SKPD", u32_bytes({0, 0, 40, 0})}});
    CHECK(read_m2(bytes, &why, read)->animation_error.find("its own parent") != std::string::npos);
    files[40] = std::vector<std::byte>(6);
    CHECK(read_m2(bytes, &why, read)->animation_error.find("skeleton:") != std::string::npos);
}
