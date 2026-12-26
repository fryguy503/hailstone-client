// Drawing for a GPU with tile memory (DeviceCaps::tile_memory, docs/graphics.md "Tile memory"): what its parts decide on
// the CPU, their switches, and the Metal renderer's stores and pass times.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "render/actor_parts.h"
#include "render/metal/pass_times.h"
#include "render/metal/sample_pass.h"
#include "render/scene_options.h"
#include "render/zone_draw_plan.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

std::string read_source(const std::string& path) {
    std::ifstream in(HAILSTONE_SOURCE_DIR "/" + path, std::ios::binary);
    REQUIRE(in);
    std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    std::erase(text, '\r'); // a checkout on Windows may have either kind of line end
    return text;
}

float row(const std::vector<GpuSection>& rows, std::string_view name) {
    float ms = -1.0f;
    for (const auto& r : rows)
        if (r.name == name) {
            CHECK(ms < 0.0f); // each row once
            ms = r.ms;
        }
    return ms;
}

} // namespace

TEST_CASE("Tile memory: a rendering's samples are stored only where the next one loads them") {
    using metal::SampleStore;
    using metal::SampleUse;
    using metal::sample_store;
    const SampleStore both{true, true}, kept{true, false}, resolved{false, true}, none{};
    for (const bool depth : {false, true})
        for (const auto& begun : {both, kept, resolved, none}) {
            CHECK(sample_store(begun, SampleUse::AsBegun, depth) == begun);
            // Resumed: always stored, whatever was asked, and of the resolves only the depth's is read before the end.
            CHECK(sample_store(begun, SampleUse::Resumed, depth) == SampleStore{true, depth && begun.resolve});
            // Done: never stored, still resolved.
            CHECK(sample_store(begun, SampleUse::Done, depth) == SampleStore{false, begun.resolve});
        }
}

TEST_CASE("Tile memory: overlapping passes share the frame's GPU time, each moment once") {
    constexpr std::uint64_t ms = 1'000'000;
    const char* const shadows = "shadows";
    const char* const scene = "scene";
    const char* const bloom = "bloom";
    // The scene's vertices run beside the shadows' pixels; bloom is a compute pass after a gap.
    const std::array<metal::PassTimes, 3> passes{{{shadows, 10 * ms, 12 * ms, 11 * ms, 15 * ms},
                                                  {scene, 12 * ms, 18 * ms, 18 * ms, 30 * ms},
                                                  {bloom, 0, 0, 31 * ms, 33 * ms}}};
    std::vector<GpuSection> rows{{"stale", 9.0f}};
    metal::share_pass_times(passes, rows);
    CHECK(row(rows, "shadows") == doctest::Approx(4.0f));
    CHECK(row(rows, "shadows: vertices") == doctest::Approx(1.0f));
    CHECK(row(rows, "scene") == doctest::Approx(12.0f));
    CHECK(row(rows, "scene: vertices") == doctest::Approx(3.0f)); // only what ran after the shadows' pixels
    CHECK(row(rows, "bloom") == doctest::Approx(2.0f));
    CHECK(row(rows, "bloom: vertices") == -1.0f);
    CHECK(row(rows, metal::kWaitingRow) == doctest::Approx(1.0f));
    CHECK(row(rows, "stale") == -1.0f);
    float sum = 0.0f;
    for (const auto& r : rows) sum += r.ms;
    CHECK(sum == doctest::Approx(23.0f));
    // The order the passes were encoded in, and the same address each frame: the window averages rows by it.
    CHECK(rows.front().name == shadows);
    CHECK(rows[1].name == metal::vertex_row(shadows));
}

TEST_CASE("Tile memory: a pass whose counters were not read has no row, and the same pass twice adds up") {
    const char* const cubes = "lamp cubes";
    const std::array<metal::PassTimes, 4> passes{{{cubes, 0, 0, 1'000'000, 2'000'000},
                                                  {"unread", 0, 0, 0, 0},
                                                  {"backwards", 0, 0, 9'000'000, 8'000'000},
                                                  {cubes, 0, 0, 2'000'000, 4'000'000}}};
    std::vector<GpuSection> rows;
    metal::share_pass_times(passes, rows);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].name == cubes);
    CHECK(rows[0].ms == doctest::Approx(3.0f));
    metal::share_pass_times({}, rows);
    CHECK(rows.empty());
}

TEST_CASE("Tile memory: the ground's pre-pass is left out only with several samples") {
    for (const std::uint32_t samples : {2u, 4u, 8u}) CHECK(zone_cutout_prepass(true, true, samples));
    CHECK_FALSE(zone_cutout_prepass(true, true, 1)); // the GPU culling and the clouds' mask read the whole depth
    CHECK_FALSE(zone_cutout_prepass(true, false, 4));
    CHECK_FALSE(zone_cutout_prepass(false, true, 4));
}

TEST_CASE("Tile memory: solid actor parts are swept before those with an alpha test") {
    for (const bool two_sided : {false, true})
        for (const bool eqg : {false, true}) {
            const int group = actor_opaque_state_group(two_sided, eqg);
            CHECK(actor_opaque_state_group(two_sided, eqg, 0.0f) == group);
            CHECK(actor_opaque_state_group(two_sided, eqg, 0.5f) == group + kActorOpaqueStateGroups);
        }
}

TEST_CASE("Tile memory: a lamp cube face's draw carries the layer it goes to") {
    const glm::vec3 light(1.0f, 2.0f, 3.0f);
    const auto alone = zone_point_shadow_push(nullptr, 5, light, 40.0f, 0);
    const auto layered = zone_point_shadow_push(nullptr, 5, light, 40.0f, 0, 17);
    CHECK(alone.tex2.z == 0u);
    CHECK(layered.tex2.z == 17u);
    CHECK(alone.tex2.w == 5u);
    CHECK(layered.tex2.w == 5u);
    CHECK(alone.slide == layered.slide);
}

TEST_CASE("Tile memory: /debug_tile_memory turns its parts over by name") {
    std::uint32_t all = 0;
    for (const auto& [name, part] : tile_part::kNames) {
        CHECK((all & part) == 0u);
        all |= part;
        CHECK(tile_part::toggled(0, name) == part);
        CHECK(tile_part::toggled(part, name) == 0u);
    }
    CHECK(all == tile_part::kAll); // every part has a name
    CHECK(tile_part::toggled(0, "off") == tile_part::kAll);
    CHECK(tile_part::toggled(tile_part::kAll, "on") == 0u);
    CHECK(tile_part::toggled(3, "") == 3u);
    std::string unknown;
    CHECK(tile_part::toggled(0, " solid_shaders  bogus layered_cubes nope", &unknown) ==
          (tile_part::kSolidShaders | tile_part::kLayeredCubes));
    CHECK(unknown == "bogus, nope");
}

// Metal's library takes these in 16-bit colour maths (shaders/half.glsl). A shader whose head does not ask for the
// extension under HAILSTONE_HALF has no such build, and one that asks for it always would need it of every GPU.
TEST_CASE("Metal's 16-bit shaders ask for the maths in that build alone") {
    const auto cmake = read_source("cmake/Shaders.cmake");
    const auto from = cmake.find("set(HAILSTONE_HALF_STAGES");
    REQUIRE(from != std::string::npos);
    std::istringstream names(cmake.substr(from + 25, cmake.find(')', from) - from - 25));
    std::set<std::string> files;
    for (std::string name; names >> name;) {
        for (const char* prefix : {"tile_", "motion_"})
            if (name.starts_with(prefix)) name.erase(0, std::string_view(prefix).size());
        const auto stage = name.rfind('.');
        for (const char* suffix : {"_solid", "_light", "_fused", "_down", "_up"})
            if (std::string_view(name).substr(0, stage).ends_with(suffix)) {
                name.erase(stage - std::string_view(suffix).size(), std::string_view(suffix).size());
                break;
            }
        files.insert(name);
    }
    CHECK(files == std::set<std::string>{"actor.frag", "bloom.comp", "fsr_easu.frag", "fsr_rcas.frag", "object.frag",
                                         "post.frag", "zone.frag"});
    for (const auto& name : files) {
        INFO(name);
        const auto code = read_source("shaders/" + name);
        const auto asks = code.find("#ifdef HAILSTONE_HALF\n#extension");
        REQUIRE(asks != std::string::npos);
        CHECK(asks < code.find("layout("));
        CHECK(code.find("explicit_arithmetic_types") > asks);
    }
    CHECK(read_source("cmake/MetalShaders.cmake").find("${HAILSTONE_SHADER_HALF}") != std::string::npos);
}

// The plain build of zone.frag has no code for what kRareSurface names, so a draw with any of it must not get that build,
// and the shader's mask must be this one.
TEST_CASE("Tile memory: only the zone's plain surfaces get the plain build") {
    ZoneDraw d;
    const auto plain = [&](std::uint32_t flags = 0) { return zone_plain_surface(zone_push(d, flags, 0, 1.0f, true)); };
    CHECK(plain());
    CHECK(plain(zone_flags::kNoFog | zone_flags::kGroundLayers | zone_surface::kTimber | zone_surface::kNaturalGround));
    for (std::uint32_t bit = 1; bit != 0; bit <<= 1)
        if ((kRareSurface & bit) != 0) CHECK_FALSE(plain(bit));
    d.maps = 7; // a texture pack's normal map
    CHECK_FALSE(plain());
    d.maps = 0;
    d.height_slot = 3;
    CHECK_FALSE(plain());
    CHECK(zone_plain_surface(zone_push(d, 0, 0, 1.0f, false))); // its height map switched off
    d.height_slot = 0;
    d.mode = 1;
    CHECK_FALSE(plain());

    const auto code = read_source("shaders/zone.frag");
    const auto from = code.find("const uint kRareSurface =");
    REQUIRE(from != std::string::npos);
    const std::string mask = code.substr(from + 25, code.find(';', from) - from - 25);
    std::uint32_t shader = 0;
    for (std::size_t at = mask.find('k'); at != std::string::npos; at = mask.find('k', at + 1)) {
        const std::string name = mask.substr(at, mask.find_first_of(" |\n", at) - at);
        INFO(name);
        const auto value = code.find("const uint " + name + " = ");
        REQUIRE(value != std::string::npos);
        const std::string number = code.substr(value + name.size() + 14);
        shader |= number.starts_with("1u << ") ? 1u << std::stoul(number.substr(6))
                                               : static_cast<std::uint32_t>(std::stoul(number));
        at += name.size() - 1;
    }
    CHECK(shader == kRareSurface);
}

// The hidden surface removal stops at a shader that discards or writes a sample mask, so the solid variants must do
// neither; and the layered ones are the plain shaders with the layer added.
TEST_CASE("Tile memory: the solid and layered shaders are variants of the scene's own") {
    const auto cmake = read_source("CMakeLists.txt");
    CHECK(cmake.find("actor_solid.frag shaders/actor.frag -DHAILSTONE_SOLID=1") != std::string::npos);
    CHECK(cmake.find("object_solid.frag shaders/object.frag -DHAILSTONE_SOLID=1") != std::string::npos);
    CHECK(cmake.find("hailstone_add_point_shadow_layer_shaders(hailstone_point_shadow_layer_shaders)") !=
          std::string::npos);
    for (const char* variant : {"post_fused.frag shaders/post.frag", "bloom_down.comp shaders/bloom.comp",
                                "bloom_up.comp shaders/bloom.comp", "tile_zone_light.frag shaders/zone.frag"})
        CHECK(cmake.find(variant) != std::string::npos);
    const auto metal = read_source("cmake/MetalShaders.cmake");
    for (const char* group : {"actor_solid", "object_solid", "point_shadow_layer", "post_fused", "bloom_down",
                              "bloom_up", "tile_zone_light"})
        CHECK(metal.find(group) != std::string::npos);
    for (const char* name : {"actor.frag", "object.frag"}) {
        INFO(name);
        const auto code = read_source(std::string("shaders/") + name);
        // Every discard and the sample mask are between an #ifndef HAILSTONE_SOLID and its #endif.
        for (const char* what : {"discard;", "gl_SampleMask[0]"})
            for (auto at = code.find(what); at != std::string::npos; at = code.find(what, at + 1)) {
                const auto line = code.rfind('\n', at);
                if (code.substr(line, at - line).find("//") != std::string::npos) continue;
                const auto opened = code.rfind("#ifndef HAILSTONE_SOLID", at);
                REQUIRE(opened != std::string::npos);
                CHECK(code.substr(opened, at - opened).find("#endif") == std::string::npos);
            }
    }
    for (const char* name : {"zone_point_shadow.vert", "actor_point_shadow.vert", "object_point_shadow.vert"}) {
        INFO(name);
        const auto code = read_source(std::string("shaders/") + name);
        const auto layer = code.find("gl_Layer =");
        REQUIRE(layer != std::string::npos);
        CHECK(code.rfind("#ifdef HAILSTONE_LAYERED", layer) > code.rfind("#endif", layer));
    }
}
