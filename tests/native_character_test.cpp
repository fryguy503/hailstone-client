#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <fstream>
#include <string>

#include "assets/eqg_character.h"
#include "assets/native_character.h"
#include "assets/png_read.h"
#include "core/byte_io.h"
#include "core/env.h"
#include "core/game_dir.h"
#include "core/png_write.h"
#include "game/appearance.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

// A single triangle, one joint and two sampled poses. Build the PNG in memory
// so this exercises the same file lookup and image decoder as a generated actor.
std::vector<std::byte> triangle_actor(bool external = false) {
    ByteWriter bin;
    for (float f : {0.f,0.f,0.f, 1.f,0.f,0.f, 0.f,1.f,0.f}) bin.f32(f);
    for (int i = 0; i < 3; ++i)
        for (float f : {0.f,0.f,1.f}) bin.f32(f);
    for (float f : {0.f,0.f, 1.f,0.f, 0.f,1.f}) bin.f32(f);
    for (int i = 0; i < 12; ++i) bin.le<std::uint16_t>(0);
    for (int i = 0; i < 3; ++i)
        for (float f : {1.f,0.f,0.f,0.f}) bin.f32(f);
    for (std::uint32_t i = 0; i < 3; ++i) bin.le(i);
    for (int i = 0; i < 16; ++i) bin.f32(i % 5 == 0 ? 1.f : 0.f);
    for (float f : {0.f,1.f, 0.f,0.f,0.f, 1.f,2.f,3.f, 0.f,0.f,0.f,1.f, 0.f,1.f,0.f,0.f}) bin.f32(f);
    const auto png = encode_png_rgba(std::array<std::byte, 4>{}, 1, 1);
    bin.bytes(std::as_bytes(std::span(png)));

    std::string json = R"({
        "asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1]}],
        "nodes":[{"name":"hip"},{"mesh":0,"skin":0}],
        "skins":[{"joints":[0],"skeleton":0,"inverseBindMatrices":6}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2,
            "JOINTS_0":3,"WEIGHTS_0":4},"indices":5,"material":0}]}],
        "animations":[{"name":"WALK_BA_1","channels":[
            {"target":{"node":0,"path":"translation"},"sampler":0},
            {"target":{"node":0,"path":"rotation"},"sampler":1}],
            "samplers":[{"input":7,"output":8},{"input":7,"output":9}]}],
        "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],
        "textures":[{"source":0}],"images":[{"bufferView":10,"mimeType":"image/png"}],
        "accessors":[)";
    const std::string types[] = {"VEC3","VEC3","VEC2","VEC4","VEC4","SCALAR","MAT4","SCALAR","VEC3","VEC4"};
    const std::size_t offsets[] = {0,36,72,96,120,168,180,244,252,276,308,bin.size()};
    std::string views;
    for (int i = 0; i < 11; ++i) {
        if (i) views += ",";
        views += R"({"buffer":0,"byteOffset":)" + std::to_string(offsets[i]) +
                 R"(,"byteLength":)" + std::to_string(offsets[i+1]-offsets[i]) + "}";
        if (i == 10) break;
        if (i) json += ",";
        json += R"({"bufferView":)" + std::to_string(i) + R"(,"type":")" + types[i] +
                R"(","componentType":)" + std::to_string(i == 3 ? 5123 : i == 5 ? 5125 : 5126) +
                R"(,"count":)" + std::to_string(i < 6 ? 3 : i == 6 ? 1 : 2) + "}";
    }
    json += R"(],"bufferViews":[)" + views + R"(],"buffers":[{"byteLength":)" + std::to_string(bin.size());
    if (external) json += R"(,"uri":"external.bin")";
    json += "}]}";
    while (json.size() % 4) json += ' ';
    while (bin.size() % 4) bin.le<std::uint8_t>(0);
    ByteWriter glb;
    glb.fixed_string("glTF", 4);
    glb.le<std::uint32_t>(2);
    glb.le(static_cast<std::uint32_t>(28 + json.size() + bin.size()));
    glb.le(static_cast<std::uint32_t>(json.size()));
    glb.fixed_string("JSON", 4);
    glb.fixed_string(json, json.size());
    glb.le(static_cast<std::uint32_t>(bin.size()));
    glb.fixed_string("BIN", 4);
    glb.bytes(bin.data());
    return glb.take();
}

} // namespace

TEST_CASE("Native GLB actor loads a skin, animation and atlas without any legacy archives") {
    test::ScratchDir dir("glb_actor");
    const auto bytes = triangle_actor();
    std::ofstream(dir.path() / "abc.glb", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    std::ofstream(dir.path() / "meadow.hszone");
    std::ofstream(dir.path() / "old.hszone");
    std::ofstream(dir.path() / "old.s3d");
    GameDir game(dir.path());
    CharacterArchiveCache cache;
    CHECK_FALSE(cache.library_for_zone(game, "old")->model("ABC"));
    REQUIRE(cache.library_for_zone(game, "meadow")->model("ABC"));
    CHECK_FALSE(cache.library_for_zone(game, "old")->model("ABC"));
    auto library = CharacterLibrary::load(game, "meadow");
    const auto model = library.model("ABC");
    REQUIRE(model);
    CHECK(model->source == "abc.glb");
    REQUIRE(model->vertices.size() == 3);
    CHECK(model->vertices[2].position.z == 1.f);
    CHECK(model->vertices[2].normal.y == -1.f);
    const auto* walk = model->clip("WALK_BA_1");
    REQUIRE(walk);
    CHECK(walk->length_ms() == 1000);
    CHECK(walk->tracks.at(0)[1].translation == glm::vec3(1, -3, 2));
    CHECK(walk->tracks.at(0)[1].rotation.z == 1.f);
    const auto image = library.read_file(model->materials.at(0).frames.at(0));
    REQUIRE(image);
    CHECK(decode_png(*image).has_value());
}

TEST_CASE("Native GLB actor rejects external buffers, truncated data and invalid skin indices") {
    CHECK_THROWS(read_native_character(triangle_actor(true), "ABC"));
    auto bytes = triangle_actor();
    ByteReader header(bytes);
    header.seek(12);
    const auto start = 28 + header.le<std::uint32_t>();
    bytes.at(start + 96) = std::byte{1};
    CHECK_THROWS(read_native_character(bytes, "ABC"));
    bytes.at(start + 96) = std::byte{0};
    bytes.pop_back();
    CHECK_THROWS(read_native_character(bytes, "ABC"));
}

TEST_CASE("Native GLB actor collection dresses its own meshes and samples every clip") {
    const char* folder = core::env("NATIVE_ACTORS");
    if (!folder || !*folder) return;
    const GameDir game_dir(folder);
    auto library = CharacterLibrary::load(game_dir, "plainsgen");
    std::size_t count = 0;
    for (const auto& entry : game_dir.list("")) {
        if (!entry.name.ends_with(".glb")) continue;
        CAPTURE(entry.name);
        auto model = library.model(entry.name.substr(0, entry.name.size()-4));
        REQUIRE(model);
        REQUIRE(model->source == entry.name);
        const auto mesh = library.dress(*model, game::Appearance{});
        REQUIRE(mesh);
        CHECK(mesh->vertices.size() == model->vertices.size());
        CHECK(mesh->indices == model->indices);
        const auto image = library.read_file(mesh->materials.at(0).frames.at(0));
        REQUIRE(image);
        CHECK(decode_png(*image).has_value());
        for (const auto& item : model->clips) {
            CAPTURE(item.first);
            std::vector<glm::mat4> bones;
            model->sample(item.second, static_cast<float>(item.second.length_ms()) / 3000.f, false, bones);
            model->skin(bones);
            REQUIRE(bones.size() == model->bone_names.size());
            bool valid = true;
            for (const auto& bone : bones)
                for (int c = 0; c < 4; ++c)
                    for (int r = 0; r < 4; ++r) {
                        valid &= std::isfinite(bone[c][r]);
                        if (item.first.empty()) valid &= std::abs(bone[c][r] - (c == r ? 1.f : 0.f)) < 0.001f;
                    }
            CHECK(valid);
        }
        ++count;
    }
    CHECK(count > 0);
}
