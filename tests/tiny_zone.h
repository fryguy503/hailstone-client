#pragma once

// A game folder with one small heightmap zone, for the tests of a zone's whole load.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "core/byte_io.h"
#include "pfs_fixtures.h"

namespace hailstone::test {

inline constexpr int kTinyZoneQuads = 4; // a side

// Writes <name>.eqg: one tile of hilly ground, no objects and no lights.
inline void write_tiny_zone(const std::filesystem::path& folder, const std::string& name) {
    const auto text = [](std::string_view s) {
        std::vector<std::byte> out;
        for (char c : s) out.push_back(static_cast<std::byte>(c));
        return out;
    };
    constexpr int kVertices = (kTinyZoneQuads + 1) * (kTinyZoneQuads + 1);
    ByteWriter w; // the layout is tests/eqg_test.cpp's "heightmap diagnostics ..."
    w.le<std::uint32_t>(20);
    w.zeros(8);
    w.fixed_string("", 1);
    w.le<std::uint32_t>(1); // one tile, at the origin
    w.le<std::int32_t>(100000);
    w.le<std::int32_t>(100000);
    w.zeros(4);
    for (int i = 0; i < kVertices; ++i) w.f32(static_cast<float>(i * 7 % 5)); // heights
    w.zeros(kVertices * 8);                                                 // colours
    w.zeros(kTinyZoneQuads * kTinyZoneQuads);                               // quad flags
    w.zeros(8);                                                             // water
    w.le<std::uint32_t>(1);
    w.fixed_string("base", 5);
    w.zeros(12);            // single objects, regions, lights
    w.le<std::uint32_t>(0); // object groups
    const auto archive = pfs_fixtures::make_pfs(
        {{name + ".zon", text("EQTZP\n*NAME " + name + "\n*MINLNG 0 *MAXLNG 0\n*MINLAT 0 *MAXLAT 0\n*UNITSPERVERT 8\n" +
                              "*QUADSPERTILE " + std::to_string(kTinyZoneQuads) + "\n")},
         {name + ".dat", w.take()},
         {"base.eco", text("*TEXTUREPART\n*LAYER\n*END_LAYER\n*END_TEXTUREPART\n")}});
    std::ofstream f(folder / (name + ".eqg"), std::ios::binary);
    f.write(reinterpret_cast<const char*>(archive.data()), static_cast<std::streamsize>(archive.size()));
}

} // namespace hailstone::test
