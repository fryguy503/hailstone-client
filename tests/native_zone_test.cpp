#include <doctest/doctest.h>

#include <array>
#include <fstream>

#include "assets/native_zone.h"
#include "core/byte_io.h"
#include "core/game_dir.h"
#include "core/native_world.h"
#include "core/png_write.h"
#include "core/zip_write.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {
ByteWriter world_index() {
    ByteWriter w;
    w.fixed_string("HSZN", 4);
    w.le<std::uint32_t>(1);
    w.fixed_string("sample", 7);
    for (int i = 0; i < 3; ++i) w.le<std::uint32_t>(1);
    for (float value : {10.f, 20.f, 2.f, 1.f}) w.f32(value);
    for (int i = 0; i < 4; ++i) w.le<std::uint8_t>(1);
    for (float value : {50.f, 600.f, .3f}) w.f32(value);
    w.fixed_string("leaf.png", 9);
    w.zeros(8); // models and instances
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(30);
    for (float f : {11.f, 21.f, 5.f, 2.f, 2.f, 4.f}) w.f32(f);
    w.le<std::uint32_t>(0);
    for (float f : {11.f, 21.f, 0.f, 2.f, 2.f, 2.f}) w.f32(f);
    w.le<std::uint32_t>(1);
    for (float f : {11.f, 21.f, 3.f, 1.f, .5f, .25f, 6.f}) w.f32(f);
    return w;
}

void write_fixture(const std::filesystem::path& path, std::span<const std::byte> index, bool duplicate = false) {
    ZipWriter zip;
    ByteWriter t;
    t.zeros(4 * 3 * 4 + 4 * 3);
    t.le<std::uint8_t>(1);
    t.le<std::uint8_t>(1);
    t.f32(4);
    t.fixed_string("leaf.png", 9);
    auto image = encode_png_rgba(std::array<std::byte, 4>{}, 1, 1);
    REQUIRE(zip.add("leaf.png", std::as_bytes(std::span(image)), {}));
    REQUIRE(zip.add("__terrain_0_0_c.png", std::as_bytes(std::span(image)), {}));
    REQUIRE(zip.add("tiles/0.bin", t.data(), {}));
    REQUIRE(zip.add("world.bin", index, {}));
    if (duplicate) REQUIRE(zip.add("world.bin", index, {}));
    const auto& bytes = zip.finish();
    std::ofstream file(path, std::ios::binary);
    REQUIRE(file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())).good());
}
} // namespace

TEST_CASE("Native zone loads a tiled surface with passable water and honours stock archives") {
    test::ScratchDir dir("native_zone");
    const auto path = dir.path() / "sample.hszone";
    write_fixture(path, world_index().data());
    auto zone = load_zone(GameDir(dir.path()), "SAMPLE");
    REQUIRE(zone.native_world);
    CHECK_FALSE(zone.from_eqg);
    REQUIRE(zone.terrain.size() == 2);
    CHECK(zone.terrain[0].vertices.at(3).position == glm::vec3(12, 22, 0));
    CHECK(zone.terrain[0].parts.at(0).solid);
    CHECK_FALSE(zone.terrain[1].parts.at(0).solid);
    CHECK(zone.terrain[1].vertices.at(0).position.z == 1);
    CHECK(zone.regions.lookup({11, 21, 0}).is_water());
    CHECK_FALSE(zone.regions.lookup({11, 21, 2}).is_water());
    const auto exit = zone.regions.lookup({11, 21, 5});
    REQUIRE(exit.is_zone_line());
    CHECK(exit.zone_line->zone_point == 30);
    CHECK_FALSE(zone.regions.lookup({11, 21, 8}).is_zone_line());
    REQUIRE(zone.lights.size() == 1);
    CHECK(zone.lights.front().radius == 6.f);
    CHECK(zone.generated_files.contains("__terrain_0_0_c.png"));
    CHECK_THROWS_AS(load_native_zone(path, "sample", [] { return true; }), ZoneLoadCancelled);
    CHECK_THROWS(load_native_zone(path, "different"));
    SUBCASE("stock S3D") { std::ofstream(dir.path() / "sample.s3d"); }
    SUBCASE("stock EQG") { std::ofstream(dir.path() / "sample.eqg"); }
    GameDir stock(dir.path());
    CHECK_FALSE(uses_native_world(stock, "sample"));
    CHECK_THROWS(load_zone(stock, "sample"));
}

TEST_CASE("Native zone rejects duplicate entries, truncated headers and invalid counts") {
    test::ScratchDir dir("native_bad");
    const auto path = dir.path() / "sample.hszone";
    auto index = world_index().take();
    write_fixture(path, index, true);
    CHECK_THROWS(load_native_zone(path, "sample"));
    for (std::size_t n = 0; n < index.size(); ++n) {
        write_fixture(path, std::span(index).first(n));
        CHECK_THROWS(load_native_zone(path, "sample"));
    }
    index[18] = std::byte{255};
    write_fixture(path, index);
    CHECK_THROWS(load_native_zone(path, "sample"));
}
