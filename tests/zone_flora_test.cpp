// Hailstone's flora for zones without any (assets/zone_flora.h): the rules file and the placement over the terrain.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <set>
#include <tuple>
#include <string>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/flora.h"
#include "assets/ground_refine.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/worker_pool.h"
#include "render/culling.h"
#include "render/flora_renderer.h"
#include "render/scene_lighting.h"
#include "render/zone_renderer.h"
#include "game_files.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

eqg::FloraDefinition definition(const std::string& name, float size) {
    eqg::FloraDefinition d;
    d.name = name;
    d.texture = name + ".dds";
    d.min_width = d.max_width = size;
    d.min_height = d.max_height = size;
    return d;
}

// A square of side `size` at height `z`, its far corner raised by `rise` (a slope), facing up (or down when `flip`),
// textured `texture`.
Mesh square(const std::string& texture, float size, float rise = 0.0f, bool flip = false) {
    Mesh m;
    glm::vec3 up = flip ? glm::vec3(0, 0, -1) : glm::vec3(0, 0, 1);
    for (auto p : {glm::vec3(0, 0, 0), glm::vec3(size, 0, 0), glm::vec3(size, size, rise), glm::vec3(0, size, rise)}) {
        Vertex v;
        v.position = p;
        v.normal = up;
        v.color = 0xff808080u;
        m.vertices.push_back(v);
    }
    m.indices = {0, 1, 2, 0, 2, 3};
    Material mat;
    mat.frames = {texture};
    m.materials.push_back(mat);
    m.parts.push_back({0, 6, 0, true});
    return m;
}

} // namespace

TEST_CASE("zone flora: the rules file") {
    std::vector<std::string> errors;
    auto greenish = parse_zone_flora_rules("ground *grass* 12 +greenish grass\n");
    REQUIRE(greenish.ground.size() == 1);
    CHECK(greenish.ground[0].green_only);
    CHECK(greenish.ground[0].greenish);
    auto rules = parse_zone_flora_rules(R"(# East Commonlands
donor Commonlands.eqg
max_slope 30
scale 0.8 1.2
ground cpath* 0          # the roads stay bare
ground CPG* 12.5 grassblades:3 grass2
ground sand 2 DesertPlant1:0.5
ground bad x grass
ground bad 1 grass:-1
nonsense here
)", &errors);
    REQUIRE(rules.donors.size() == 1);
    CHECK(rules.donors[0] == "commonlands.eqg");
    CHECK(rules.max_slope == 30.0f);
    CHECK(rules.min_scale == doctest::Approx(0.8f));
    CHECK(rules.max_scale == doctest::Approx(1.2f));
    REQUIRE(rules.ground.size() == 3);
    CHECK(rules.ground[0].texture == "cpath*");
    CHECK(rules.ground[0].density == 0.0f);
    CHECK(rules.ground[1].density == 12.5f);
    REQUIRE(rules.ground[1].kinds.size() == 2);
    CHECK(rules.ground[1].kinds[0].definition == "grassblades");
    CHECK(rules.ground[1].kinds[0].weight == 3.0f);
    CHECK(rules.ground[1].kinds[1].weight == 1.0f);
    CHECK(rules.ground[2].kinds[0].weight == 0.5f);
    CHECK(errors.size() == 3);
}

TEST_CASE("zone flora: several donors, and a kind by its donor") {
    auto rules = parse_zone_flora_rules("donor commonlands.eqg\ndonor OldKithicor.eqg\ndonor commonlands.eqg\n");
    REQUIRE(rules.donors.size() == 2); // in order, once each
    CHECK(rules.donors[0] == "commonlands.eqg");
    CHECK(rules.donors[1] == "oldkithicor.eqg");
    CHECK(flora_kind_matches("fern", "oldkithicor/fern"));
    CHECK(flora_kind_matches("FERN", "oldkithicor/fern"));
    CHECK(flora_kind_matches("oldkithicor/fern", "oldkithicor/fern"));
    CHECK_FALSE(flora_kind_matches("moors/fern", "oldkithicor/fern"));
    CHECK_FALSE(flora_kind_matches("fern", "oldkithicor/fernA"));
    CHECK(flora_kind_matches("grass", "grass")); // a definition of no donor (tests, an EQG zone's own)
    // The first donor's definition of a plain name; another's by its donor.
    std::vector<eqg::FloraDefinition> defs = {definition("commonlands/grass", 2.0f), definition("elddar/grass", 6.0f)};
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    ZoneFlora first, second;
    place_zone_flora(zone, parse_zone_flora_rules("ground grass* 10 grass\n"), defs, first);
    place_zone_flora(zone, parse_zone_flora_rules("ground grass* 10 elddar/grass\n"), defs, second);
    REQUIRE(!first.instances.empty());
    REQUIRE(!second.instances.empty());
    CHECK(first.instances[0].definition == 0);
    CHECK(second.instances[0].definition == 1);
}

TEST_CASE("zone flora: include reads another rules file in place") {
    auto include = [](std::string_view name) -> std::optional<std::string> {
        if (name == "default") return std::string("donor shared.eqg\nmax_slope 45\nground * 12 +green grass\n");
        if (name == "loop") return std::string("include loop\n");
        return std::nullopt;
    };
    std::vector<std::string> errors;
    // The zone's own lines first: its exceptions win over the shared catch-all; a setting after the include wins.
    auto rules = parse_zone_flora_rules("ground road* 0\ninclude default\nmax_slope 30\n", &errors, include);
    CHECK(errors.empty());
    REQUIRE(rules.donors.size() == 1);
    CHECK(rules.donors[0] == "shared.eqg");
    CHECK(rules.max_slope == 30.0f);
    REQUIRE(rules.ground.size() == 2);
    CHECK(rules.ground[0].texture == "road*");
    CHECK(rules.ground[1].texture == "*");
    CHECK(rules.ground[1].green_only);
    // A missing file, an include without a reader and a loop are errors, not hangs.
    errors.clear();
    parse_zone_flora_rules("include nothing\ninclude loop\n", &errors, include);
    CHECK(errors.size() == 2);
    errors.clear();
    parse_zone_flora_rules("include default\n", &errors);
    CHECK(errors.size() == 1);

    // A file naming another 20 times at every depth is read kMaxFloraIncludes times in all, not 20^4.
    int reads = 0;
    auto fan = [&reads](std::string_view) -> std::optional<std::string> {
        ++reads;
        std::string text;
        for (int i = 0; i < 20; ++i) text += "include fan\n";
        return text;
    };
    errors.clear();
    parse_zone_flora_rules("include fan\n", &errors, fan);
    CHECK(reads == kMaxFloraIncludes);
    CHECK(std::count_if(errors.begin(), errors.end(), [](const std::string& e) {
              return e.find("too many includes") != std::string::npos;
          }) > 0);
}

TEST_CASE("zone flora: a zone's own rules, else default.txt when it is outdoor") {
    test::ScratchDir dir("zone_flora");
    auto write = [&](const char* name, const char* text) {
        std::ofstream(dir.path() / name, std::ios::binary) << text;
    };
    write("default.txt", "donor shared.eqg\nground * 12 +green grass\n");
    write("ecommons.txt", "ground sand* 1 cactus\ninclude default\n");
    std::string source;
    auto own = load_zone_flora_rules(dir.path(), "EComMons", false, &source);
    REQUIRE(own);
    CHECK(source == "ecommons");
    CHECK(own->ground.size() == 2);
    CHECK(std::isinf(own->terrain_cover)); // indoor: the terrain covers at any height
    auto shared = load_zone_flora_rules(dir.path(), "gfaydark", true, &source);
    REQUIRE(shared);
    CHECK(source == "default");
    CHECK(shared->terrain_cover == kOutdoorTerrainCover); // outdoor: grass under an overhang, the tools' too
    CHECK_FALSE(load_zone_flora_rules(dir.path(), "guktop", false)); // indoor: only a file of its own
    // A name that is not a zone's never reads a path of its own: indoor nothing, outdoor the default.
    CHECK(load_zone_flora_rules(dir.path(), "../ecommons", false) == std::nullopt);
    REQUIRE(load_zone_flora_rules(dir.path(), "../ecommons", true, &source));
    CHECK(source == "default");
}

TEST_CASE("zone flora: placement by texture, density and slope") {
    ZoneFloraRules rules = parse_zone_flora_rules("donor x.eqg\nmax_slope 30\nground path* 0\n"
                                                  "ground grass* 10 tall:1 short:1\n");
    std::vector<eqg::FloraDefinition> defs = {definition("short", 2.0f), definition("tall", 5.0f)};
    Zone zone;
    zone.name = "test";
    zone.terrain.push_back(square("GRASS01.BMP", 100.0f));         // 10,000 units: about 1,000 plants
    zone.terrain.push_back(square("path1.bmp", 100.0f));           // bare
    zone.terrain.push_back(square("rock.bmp", 100.0f));            // no rule
    zone.terrain.push_back(square("grass02.bmp", 100.0f, 100.0f)); // 45 degrees: too steep
    zone.terrain.push_back(square("grass03.bmp", 100.0f, 0.0f, true)); // a ceiling
    // Side by side, so none lies over another (that is cover).
    for (std::size_t i = 1; i < zone.terrain.size(); ++i)
        for (auto& v : zone.terrain[i].vertices) v.position.x += 200.0f * static_cast<float>(i);
    ZoneFlora flora;
    place_zone_flora(zone, rules, defs, flora);
    CHECK(flora.definitions.size() == 2);
    CHECK(flora.instances.size() > 900);
    CHECK(flora.instances.size() < 1100);
    std::size_t tall = 0;
    for (const auto& p : flora.instances) {
        CHECK(p.position.x >= 0.0f);
        CHECK(p.position.x <= 100.0f); // the grass square alone (the slope comes in below)
        CHECK(p.position.z == 0.0f);
        CHECK(p.color == 0xff808080u); // no texel lookup: neutral
        if (p.definition == 1) {
            ++tall;
            CHECK(p.height == 5.0f);
        }
    }
    CHECK(tall > 400);
    CHECK(tall < 600);
    // Binned by kZoneFloraTile: the 100-unit square lies in one tile.
    REQUIRE(flora.tiles.size() == 1);
    CHECK(flora.tiles[0].count == flora.instances.size());
    CHECK(flora.tile_size == kZoneFloraTile);

    // The same plants at every load.
    ZoneFlora again;
    place_zone_flora(zone, rules, defs, again);
    REQUIRE(again.instances.size() == flora.instances.size());
    CHECK(again.instances.front().position == flora.instances.front().position);
    CHECK(again.instances.back().rotation == flora.instances.back().rotation);

    // A gentler limit lets the slope grow too; a kind the definitions lack places nothing.
    rules.max_slope = 50.0f;
    ZoneFlora steep;
    place_zone_flora(zone, rules, defs, steep);
    CHECK(steep.instances.size() > flora.instances.size() + 900);
    ZoneFlora none;
    place_zone_flora(zone, parse_zone_flora_rules("ground grass* 10 missing\n"), defs, none);
    CHECK(none.instances.empty());
}

TEST_CASE("zone flora: no plants under a roof or a ceiling") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass\nground roof* 0\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    // A roof 20 units over the square's left half (x 0 .. 50): bare ground under it.
    Mesh roof = square("roof.bmp", 50.0f);
    for (auto& v : roof.vertices) {
        v.position.y *= 2.0f;
        v.position.z = 20.0f;
    }
    zone.terrain.push_back(roof);
    ZoneFlora flora;
    place_zone_flora(zone, rules, defs, flora);
    CHECK(flora.instances.size() > 400);
    CHECK(flora.instances.size() < 600);
    for (const auto& p : flora.instances) CHECK(p.position.x >= 50.0f);
    // A roof that is never drawn (an outdoor zone's invisible collision ceiling) is no cover.
    zone.terrain[1].materials[0].blend = BlendMode::Invisible;
    ZoneFlora open;
    place_zone_flora(zone, rules, defs, open);
    CHECK(open.instances.size() > 900);
    // Nothing grows on a translucent surface (the classic water).
    zone.terrain[0].materials[0].blend = BlendMode::Transparent50;
    ZoneFlora water;
    place_zone_flora(zone, rules, defs, water);
    CHECK(water.instances.empty());
}

TEST_CASE("zone flora: no plants under a placed object low over the ground, but under a tree's crown") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    // A crate's lid: a 50-unit square placed 5 units over the square's left half (x 0 .. 50).
    Mesh lid = square("crate.bmp", 50.0f);
    for (auto& v : lid.vertices) v.position.y *= 2.0f;
    zone.objects["CRATE"] = lid;
    Placement crate;
    crate.actor = "CRATE";
    crate.transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 5.0f));
    zone.placements.push_back(crate);
    ZoneFlora flora;
    place_zone_flora(zone, rules, defs, flora);
    CHECK(flora.instances.size() > 400);
    CHECK(flora.instances.size() < 600);
    for (const auto& p : flora.instances) CHECK(p.position.x >= 50.0f);
    // A cut-out surface (leaves) is no cover.
    zone.objects["CRATE"].materials[0].blend = BlendMode::Masked;
    ZoneFlora leaves;
    place_zone_flora(zone, rules, defs, leaves);
    CHECK(leaves.instances.size() > 900);
    // A surface only just over the ground (a campfire's logs, half a unit up) covers it.
    zone.objects["CRATE"].materials[0].blend = BlendMode::Opaque;
    zone.placements[0].transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.5f));
    ZoneFlora logs;
    place_zone_flora(zone, rules, defs, logs);
    CHECK(logs.instances.size() < 600);
    for (const auto& p : logs.instances) CHECK(p.position.x >= 50.0f);
    // Nor is an opaque one high over the ground: a tree's crown.
    zone.objects["CRATE"].materials[0].blend = BlendMode::Opaque;
    zone.placements[0].transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 40.0f));
    ZoneFlora crown;
    place_zone_flora(zone, rules, defs, crown);
    CHECK(crown.instances.size() > 900);
}

TEST_CASE("zone flora: a campfire clears its whole footprint, a rock or a bush of its shape does not") {
    // A campfire's ring of logs: eight upright quads 5 units round (60, 60), a unit tall, nothing over the middle.
    Mesh ring;
    constexpr int kLogs = 8;
    for (int k = 0; k < kLogs; ++k) {
        const float a0 = 6.2831853f * static_cast<float>(k) / kLogs, a1 = 6.2831853f * static_cast<float>(k + 1) / kLogs;
        const glm::vec2 p0 = 5.0f * glm::vec2(std::cos(a0), std::sin(a0)), p1 = 5.0f * glm::vec2(std::cos(a1), std::sin(a1));
        const auto base = static_cast<std::uint32_t>(ring.vertices.size());
        for (const glm::vec3 q : {glm::vec3(p0, 0), glm::vec3(p1, 0), glm::vec3(p1, 1), glm::vec3(p0, 1)}) {
            Vertex v;
            v.position = q;
            v.normal = glm::vec3(p0 + p1, 0.0f);
            ring.vertices.push_back(v);
        }
        for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) ring.indices.push_back(base + i);
    }
    Material logs;
    logs.frames = {"logs.bmp"};
    ring.materials.push_back(logs);
    ring.parts.push_back({0, static_cast<std::uint32_t>(ring.indices.size()), 0, true});

    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass lawn\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 128.0f));
    zone.objects["CAMPFIRE"] = ring;
    Placement fire;
    fire.actor = "CAMPFIRE";
    fire.transform = glm::translate(glm::mat4(1.0f), glm::vec3(60.0f, 60.0f, 0.0f));
    zone.placements.push_back(fire);
    auto near_fire = [](const ZoneFlora& f, float r) {
        return std::count_if(f.instances.begin(), f.instances.end(), [r](const FloraInstance& p) {
            return glm::length(glm::vec2(p.position) - glm::vec2(60.0f, 60.0f)) < r;
        });
    };
    ZoneFlora flora;
    place_zone_flora(zone, rules, defs, flora);
    CHECK(near_fire(flora, 5.0f + kFootprintMargin) == 0); // the middle too, whatever the lawn's offset
    CHECK(near_fire(flora, 14.0f) > 0);
    // A rock of the same shape (no fire in its name or materials) covers only under its surfaces, so the grass grows
    // up to it and, a ring with nothing over it, inside it.
    zone.placements[0].actor = "ROCK";
    zone.objects["ROCK"] = ring;
    zone.objects["ROCK"].materials[0].frames = {"stone.bmp"};
    ZoneFlora rock;
    place_zone_flora(zone, rules, defs, rock);
    CHECK(near_fire(rock, 4.0f) > 0);
    CHECK(near_fire(rock, 6.0f) > near_fire(rock, 4.0f));
    // A bush of the same shape (see-through leaves, named so) keeps the grass under it, its name notwithstanding.
    zone.placements[0].actor = "CAMPFIRE";
    zone.objects["CAMPFIRE"].materials[0].frames = {"bush.bmp"};
    zone.objects["CAMPFIRE"].materials[0].blend = BlendMode::Masked;
    ZoneFlora bush;
    place_zone_flora(zone, rules, defs, bush);
    CHECK(near_fire(bush, 4.0f) > 0);
}

TEST_CASE("zone flora: which objects are fires") {
    Mesh m;
    Material stone;
    stone.frames = {"stone.bmp"};
    m.materials.push_back(stone);
    CHECK_FALSE(is_fire_object("ROCK01", m));
    CHECK(is_fire_object("CAMPFIRE", m));
    CHECK(is_fire_object("FIREWOOD_ACTORDEF", m));
    m.materials[0].frames = {"coals.bmp"};
    CHECK(is_fire_object("PIT", m));
}

TEST_CASE("zone flora: cover from outside the zone's files (the server's objects, a campfire)") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass lawn\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 128.0f));
    ZoneFloraGrower grower(zone, rules, defs, {});
    // The tile at the origin (its neighbours hold the margin round the square).
    const auto& tiles = grower.tiles();
    const auto found = std::find(tiles.begin(), tiles.end(), glm::vec2(0.0f));
    REQUIRE(found != tiles.end());
    const auto tile = static_cast<std::size_t>(found - tiles.begin());
    std::vector<FloraInstance> open;
    grower.grow(tile, open);
    REQUIRE(open.size() > 1000);
    // Everything west of x 40 covered: nothing, lawn or plant, stands there; the rest grows as before.
    std::vector<FloraInstance> covered;
    grower.grow(tile, covered, nullptr, [](const glm::vec3& at) { return at.x < 40.0f; });
    CHECK(covered.size() < open.size());
    CHECK(covered.size() > open.size() / 2);
    for (const auto& p : covered) CHECK(p.position.x >= 40.0f - kLawnCoverJitter);
}

TEST_CASE("zone flora: placed objects' triangles over a tile, as the server's objects cover the grass") {
    // A 10-unit square lid at z 3 over (20..30, 20..30), and another 30 units up (a crown) over (60..70, 20..30).
    auto lid = [](float x, float z) {
        return std::vector<glm::vec3>{{x, 20, z}, {x + 10, 20, z}, {x + 10, 30, z}, {x, 20, z}, {x + 10, 30, z}, {x, 30, z}};
    };
    std::vector<glm::vec3> tris = lid(20.0f, 3.0f);
    const auto crown = lid(60.0f, 30.0f);
    tris.insert(tris.end(), crown.begin(), crown.end());
    // And one wholly outside the square, and one seen edge-on (a wall).
    const auto outside = lid(500.0f, 3.0f);
    tris.insert(tris.end(), outside.begin(), outside.end());
    tris.insert(tris.end(), {{40, 40, 0}, {50, 40, 0}, {50, 40, 10}});
    ObjectCoverTris cover(tris, {0, 0}, {128, 128});
    CHECK(cover.covered({25, 25, 0}));
    CHECK(cover.covered({25, 25, 2.5f}));
    CHECK_FALSE(cover.covered({25, 25, 2.9f})); // 0.1 under it: within kObjectCoverClearance
    CHECK_FALSE(cover.covered({35, 25, 0}));
    CHECK_FALSE(cover.covered({65, 25, 0}));  // past kObjectCoverReach
    CHECK(cover.covered({65, 25, 20}));       // from nearer it covers
    CHECK_FALSE(cover.covered({505, 25, 0})); // outside the square
    CHECK_FALSE(cover.covered({45, 40, -1}));
    CHECK_FALSE(cover.covered({-5, 25, 0}));
    CHECK(ObjectCoverTris({}, {0, 0}, {128, 128}).empty());
    CHECK(ObjectCoverTris(outside, {0, 0}, {128, 128}).empty());
}

TEST_CASE("zone flora: a campfire spawn covers a disc round its feet") {
    const CoverDisc fire = campfire_cover({10, 10, 5}, 5.0f);
    CHECK(fire.radius == doctest::Approx(5.0f + kFootprintMargin));
    CHECK(fire.covers({16, 10, 5}));
    CHECK(fire.covers({10, 10, 5 - kCoverDiscHeight}));
    CHECK_FALSE(fire.covers({17, 10, 5}));
    CHECK_FALSE(fire.covers({10, 10, 5 + kCoverDiscHeight + 1}));
    CHECK(campfire_cover({}, 0.0f).radius == doctest::Approx(kCoverDiscMin + kFootprintMargin));
    CHECK(campfire_cover({}, 50.0f).radius == doctest::Approx(kCoverDiscMax + kFootprintMargin));
    CHECK(campfire_cover({}, std::numeric_limits<float>::quiet_NaN()).radius ==
          doctest::Approx(kCoverDiscMin + kFootprintMargin));
}

TEST_CASE("zone flora: no lawn under a floor laid a unit over the grass") {
    // Plane of Knowledge's brick tiles lie one unit over its grass texture: the blades (1.8 .. 3 units) showed through.
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass lawn\nground brick* 0\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    Mesh floor = square("brick.bmp", 50.0f);
    for (auto& v : floor.vertices) {
        v.position.y *= 2.0f;
        v.position.z = 1.0f;
    }
    zone.terrain.push_back(floor);
    ZoneFlora flora;
    place_zone_flora(zone, rules, defs, flora);
    CHECK(flora.instances.size() > 500);
    for (const auto& p : flora.instances) CHECK(p.position.x >= 50.0f);
}

TEST_CASE("zone flora: outdoors the terrain covers only within kOutdoorTerrainCover") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass\nground roof* 0\n");
    rules.terrain_cover = kOutdoorTerrainCover;
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    // An overhang over the square's left half (x 0 .. 50), first high (a cliff's), then low (a hut's roof).
    Mesh roof = square("roof.bmp", 50.0f);
    for (auto& v : roof.vertices) {
        v.position.y *= 2.0f;
        v.position.z = kOutdoorTerrainCover + 20.0f;
    }
    zone.terrain.push_back(roof);
    ZoneFlora high;
    place_zone_flora(zone, rules, defs, high);
    CHECK(high.instances.size() > 900);
    for (auto& v : zone.terrain[1].vertices) v.position.z = 10.0f;
    ZoneFlora low;
    place_zone_flora(zone, rules, defs, low);
    CHECK(low.instances.size() < 600);
    for (const auto& p : low.instances) CHECK(p.position.x >= 50.0f);
}

TEST_CASE("zone flora: roofs across the whole zone still cover, and their cell references stay bounded") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass\nground roof* 0\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    // 600 roof triangles each across 180,000 units at z 20: every one lies over 7.9 million cover cells, which once
    // wrapped the 32-bit cell totals and wrote past the cell index. They are tested at every point instead.
    Mesh huge = square("roof.bmp", 180000.0f);
    for (auto& v : huge.vertices) v.position += glm::vec3(-90000.0f, -90000.0f, 20.0f);
    for (int i = 0; i < 600; ++i) zone.terrain.push_back(huge);
    ZoneFlora flora;
    place_zone_flora(zone, rules, defs, flora);
    CHECK(flora.instances.empty());

    // 20,000 roof pieces of 31 x 31 cells over the ground: more references than the grid holds. The first fill it
    // and cover the ground; those past the bound are no cover, and nothing is written out of range.
    Zone many;
    many.terrain.push_back(square("grass.bmp", 100.0f));
    Mesh roof = square("roof.bmp", 1980.0f);
    for (auto& v : roof.vertices) v.position += glm::vec3(-940.0f, -940.0f, 30.0f);
    Mesh roofs = roof;
    roofs.indices.clear();
    roofs.vertices.clear();
    for (int i = 0; i < 20000; ++i) {
        const auto base = static_cast<std::uint32_t>(roofs.vertices.size());
        roofs.vertices.insert(roofs.vertices.end(), roof.vertices.begin(), roof.vertices.end());
        for (std::uint32_t k : {0u, 1u, 2u}) roofs.indices.push_back(base + k);
    }
    roofs.parts = {{0, static_cast<std::uint32_t>(roofs.indices.size()), 0, true}};
    many.terrain.push_back(roofs);
    ZoneFlora covered;
    place_zone_flora(many, rules, defs, covered);
    // Each roof is the square's first triangle (0, 1, 2), over the ground's half y <= x: plants grow on the rest.
    CHECK(covered.instances.size() > 400);
    CHECK(covered.instances.size() < 600);
    for (const auto& p : covered.instances) CHECK(p.position.x < p.position.y);
}

TEST_CASE("zone flora: non-finite and absurd vertices grow nothing and cover nothing") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass\nground roof* 0\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    ZoneFlora plain;
    place_zone_flora(zone, rules, defs, plain);
    REQUIRE(plain.instances.size() > 900);
    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    // Damaged ground: NaN, infinity, and a finite triangle a billion units across (once split into 4^10 pieces,
    // each walked over millions of tiles).
    for (glm::vec3 bad : {glm::vec3(nan, 0, 0), glm::vec3(inf, 0, 0), glm::vec3(0, -inf, 0), glm::vec3(1e9f, 1e9f, 0)}) {
        Mesh m = square("grass.bmp", 100.0f);
        m.vertices[2].position = bad; // in both its triangles
        zone.terrain.push_back(m);
        Mesh r = square("roof.bmp", 100.0f);
        for (auto& v : r.vertices) v.position.z = 10.0f;
        r.vertices[1].position = bad;
        zone.terrain.push_back(r);
    }
    ZoneFloraGrower grower(zone, rules, defs, {});
    CHECK(grower.triangles() < 100);
    ZoneFlora flora;
    place_zone_flora(zone, rules, defs, flora);
    // The roofs' sane triangle (0, 2, 3) still covers the ground's half y >= x.
    CHECK(flora.instances.size() > 400);
    CHECK(flora.instances.size() < 600);
    for (const auto& p : flora.instances) CHECK(p.position.x > p.position.y);
}

TEST_CASE("zone flora: a long sliver of ground is not binned into every tile its bounds touch") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 100.0f));
    ZoneFloraGrower plain(zone, rules, defs, {});
    // A triangle under kMaxGrowArea (so never split) whose bounds cover some 150,000 tiles.
    Mesh sliver = square("grass.bmp", 100.0f);
    sliver.vertices[0].position = {0.0f, 0.0f, 0.0f};
    sliver.vertices[1].position = {50000.0f, 50000.0f, 0.0f};
    sliver.vertices[2].position = {50000.0f, 50000.05f, 0.0f};
    sliver.indices = {0, 1, 2};
    sliver.parts = {{0, 3, 0, true}};
    zone.terrain.push_back(sliver);
    ZoneFloraGrower grower(zone, rules, defs, {});
    CHECK(grower.triangles() == plain.triangles() + 1);
    CHECK(grower.tiles().size() == plain.tiles().size());
}

TEST_CASE("zone flora: tile by tile, each plant once, in the tile its foot is in") {
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    auto rules = parse_zone_flora_rules("ground grass* 10 grass\n");
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 300.0f)); // two triangles over 3 x 3 tiles
    for (auto& v : zone.terrain[0].vertices) v.position -= glm::vec3(100.0f, 100.0f, 0.0f);
    ZoneFloraGrower grower(zone, rules, defs, {});
    CHECK(grower.triangles() >= 2 * 16); // each split into pieces no larger than a quarter tile
    REQUIRE(grower.tiles().size() == 9);
    std::size_t total = 0;
    std::set<std::tuple<float, float>> feet;
    for (std::size_t t = 0; t < grower.tiles().size(); ++t) {
        std::vector<FloraInstance> plants;
        grower.grow(t, plants);
        const glm::vec2 lo = grower.tiles()[t];
        for (const auto& p : plants) {
            CHECK(p.position.x >= lo.x);
            CHECK(p.position.x < lo.x + kZoneFloraTile);
            CHECK(p.position.y >= lo.y);
            CHECK(p.position.y < lo.y + kZoneFloraTile);
            feet.insert({p.position.x, p.position.y});
        }
        total += plants.size();
        // The same plants when grown again.
        std::vector<FloraInstance> again;
        grower.grow(t, again);
        REQUIRE(again.size() == plants.size());
        if (!plants.empty()) CHECK(again.back().position == plants.back().position);
    }
    CHECK(feet.size() == total); // no plant in two tiles
    CHECK(total > 8500);         // 90,000 units at 10 per 100
    CHECK(total < 9500);
}

TEST_CASE("zone flora: +green keeps the plants on the grass of a blended texture") {
    CHECK(is_green_texel(60, 90, 40));
    CHECK_FALSE(is_green_texel(200, 170, 120)); // sand
    CHECK_FALSE(is_green_texel(150, 110, 70));  // cliff
    CHECK_FALSE(is_green_texel(10, 14, 8));     // too dark to tell
    CHECK_FALSE(is_green_texel(80, 80, 80));    // grey
    CHECK_FALSE(is_green_texel(50, 90, 82));    // the classic water's teal
    CHECK_FALSE(is_green_texel(70, 72, 40));    // olive mud
    CHECK(is_green_texel(140, 170, 120));       // Luclin's pale grass
    // +greenish takes the dry, olive grass of a texture named grass; still not its dirt, nor water.
    CHECK_FALSE(is_green_texel(92, 95, 48));
    CHECK(is_greenish_texel(92, 95, 48));
    CHECK_FALSE(is_greenish_texel(120, 96, 64)); // dirt
    CHECK_FALSE(is_greenish_texel(50, 90, 82));  // water
    std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    Zone zone;
    zone.terrain.push_back(square("blend.bmp", 100.0f));
    for (auto& v : zone.terrain[0].vertices) v.uv = glm::vec2(v.position) / 100.0f;
    // The picture's left half is grass, its right half sand.
    GroundTextures textures = [](std::string_view) -> std::optional<Image> {
        Image im;
        im.width = 2;
        im.height = 1;
        im.mips.push_back({std::byte{0x3c}, std::byte{0x5a}, std::byte{0x28}, std::byte{0xff},
                           std::byte{0xc8}, std::byte{0xaa}, std::byte{0x78}, std::byte{0xff}});
        return im;
    };
    ZoneFlora all, masked, unreadable;
    place_zone_flora(zone, parse_zone_flora_rules("ground blend* 10 grass\n"), defs, all, textures);
    place_zone_flora(zone, parse_zone_flora_rules("ground blend* 10 +green grass\n"), defs, masked, textures);
    CHECK(all.instances.size() > 900);
    CHECK(masked.instances.size() > 400);
    CHECK(masked.instances.size() < 600);
    for (const auto& p : masked.instances) {
        CHECK(p.position.x < 50.0f);
        CHECK(p.color == 0xff285a3cu); // the ground's texel
    }
    // A texture the lookup cannot read grows nothing (no telling grass from stone), nor does one without a lookup.
    place_zone_flora(zone, parse_zone_flora_rules("ground blend* 10 +green grass\n"), defs, unreadable,
                     [](std::string_view) { return std::optional<Image>(); });
    CHECK(unreadable.instances.empty());
    ZoneFlora blind;
    place_zone_flora(zone, parse_zone_flora_rules("ground blend* 10 +green grass\n"), defs, blind);
    CHECK(blind.instances.empty());
}

TEST_CASE("zone flora: East Commonlands' ground (game files)") {
    const GameDir* game = test::game_dir();
    if (!game || !game->exists("ecommons.s3d")) return;
    Zone zone = load_zone(*game, "ecommons");
    // The terrain's area by texture and how much of it faces up, for tuning flora/ecommons.txt.
    struct Stat {
        double area = 0.0, flat = 0.0;
        double r = 0, g = 0, b = 0;
    };
    std::map<std::string, Stat> stats;
    for (const auto& mesh : zone.terrain)
        for (const auto& part : mesh.parts) {
            if (part.material >= mesh.materials.size() || mesh.materials[part.material].frames.empty()) continue;
            auto& s = stats[mesh.materials[part.material].frames.front()];
            for (std::uint32_t i = part.first_index; i + 3 <= part.first_index + part.index_count; i += 3) {
                const auto &a = mesh.vertices[mesh.indices[i]], &b = mesh.vertices[mesh.indices[i + 1]],
                           &c = mesh.vertices[mesh.indices[i + 2]];
                glm::vec3 n = glm::cross(b.position - a.position, c.position - a.position);
                double area = glm::length(n) * 0.5;
                if (glm::dot(n, a.normal + b.normal + c.normal) < 0.0f) n = -n;
                s.area += area;
                if (glm::length(n) > 0 && glm::normalize(n).z > 0.766f) s.flat += area;
                s.r += area * (a.color & 0xff);
                s.g += area * (a.color >> 8 & 0xff);
                s.b += area * (a.color >> 16 & 0xff);
            }
        }
    for (const auto& [tex, s] : stats)
        if (s.area > 0)
            MESSAGE(tex << " area " << static_cast<long long>(s.area) << " flat " << static_cast<long long>(s.flat)
                        << " colour " << static_cast<int>(s.r / s.area) << "," << static_cast<int>(s.g / s.area) << ","
                        << static_cast<int>(s.b / s.area));
    CHECK(!stats.empty());

    // The shipped rules: plants on the meadows, none in the water.
    REQUIRE(add_zone_flora(*game, zone, HAILSTONE_SOURCE_DIR "/flora", true) > 500);
    CHECK(!zone.flora.donors.empty());
    REQUIRE(zone.flora.grower);
    std::vector<FloraInstance> plants;
    for (std::size_t t = 0; t < zone.flora.grower->tiles().size(); ++t) zone.flora.grower->grow(t, plants);
    // The accent plants (ferns, flowers, bushes) are a quarter as dense since the lawn took over the ground
    // (density 0.95, was 3.8): about 190,000 here.
    CHECK(plants.size() > 150000);
    std::size_t wet = 0;
    for (const auto& p : plants)
        if (zone.regions.lookup(p.position + glm::vec3(0, 0, 1)).is_water()) ++wet;
    CHECK(wet == 0);
    for (std::size_t i = 0; i < plants.size(); i += plants.size() / 8) {
        const auto& p = plants[i];
        MESSAGE("plant " << p.position.x << " " << p.position.y << " " << p.position.z << " colour " << std::hex
                         << p.color << std::dec);
    }
}

TEST_CASE("flora distance: all the plants within kFloraReach, fewer by the square of the distance past it") {
    CHECK(render::flora_keep(0.0f) == 1.0f);
    CHECK(render::flora_keep(render::kFloraReach) == 1.0f);
    CHECK(render::flora_keep(render::kFloraReach * 2.0f) == doctest::Approx(0.25f));
    CHECK(render::flora_keep(render::kMaxFloraReach) == doctest::Approx(1.0f / 9.0f));
    // Thinner the further out.
    float last = 1.0f;
    for (float d = render::kFloraReach; d <= render::kMaxFloraReach; d += 50.0f) {
        CHECK(render::flora_keep(d) <= last);
        last = render::flora_keep(d);
    }
}

TEST_CASE("zone flora: the lawn's rules") {
    std::vector<std::string> errors;
    auto rules = parse_zone_flora_rules("lawn_height 1.5 4\nground *grass* 0 +greenish lawn\n"
                                        "ground * 2 +green lawn fern:1\nground road* 0\nground dirt* 3\n"
                                        "lawn_height 3 2\n",
                                        &errors);
    CHECK(rules.lawn_min == 1.5f);
    CHECK(rules.lawn_max == 4.0f);
    REQUIRE(rules.ground.size() == 3);
    CHECK(rules.ground[0].lawn);
    CHECK(rules.ground[0].green_only);
    CHECK(rules.ground[0].kinds.empty());
    CHECK(rules.ground[0].grows());
    CHECK(rules.ground[1].lawn);
    REQUIRE(rules.ground[1].kinds.size() == 1);
    CHECK(rules.ground[1].kinds[0].definition == "fern");
    CHECK_FALSE(rules.ground[2].lawn);
    CHECK_FALSE(rules.ground[2].grows()); // bare
    // A density without kinds and a band upside down are errors.
    CHECK(errors.size() == 2);
    // Defaults.
    auto plain = parse_zone_flora_rules("ground * 0 lawn\n");
    CHECK(plain.lawn_min == 1.8f);
    CHECK(plain.lawn_max == 3.0f);
}

TEST_CASE("zone flora: the lawn is an even carpet, one patch per square, without donors") {
    Zone zone;
    zone.name = "test";
    zone.terrain.push_back(square("grass.bmp", 128.0f));         // the whole of tile (0, 0)
    zone.terrain.push_back(square("road.bmp", 64.0f));           // bare
    for (auto& v : zone.terrain[1].vertices) v.position.x += 300.0f;
    ZoneFlora flora;
    place_zone_flora(zone, parse_zone_flora_rules("ground road* 0\nground grass* 0 lawn\n"), {}, flora);
    // 40 x 40 squares over the tile, every one once: the two triangles' shared edge grows each square on it once.
    REQUIRE(flora.instances.size() == 1600);
    std::set<std::pair<long, long>> cells;
    for (const auto& p : flora.instances) {
        CHECK(p.definition == kLawnDefinition);
        CHECK(p.width == kLawnCell);
        CHECK(p.height >= 1.8f * 0.55f); // the edge tapers (soften_lawn_edges)
        CHECK(p.height <= 3.0f);
        CHECK(p.color == 0xff3f6b3au); // no texel lookup: the lawn's own green
        CHECK(p.slope == glm::vec2(0.0f));
        const float fx = p.position.x / kLawnCell - 0.5f, fy = p.position.y / kLawnCell - 0.5f;
        CHECK(fx == doctest::Approx(std::round(fx)).epsilon(1e-4));
        CHECK(fy == doctest::Approx(std::round(fy)).epsilon(1e-4));
        cells.emplace(std::lround(fx), std::lround(fy));
    }
    CHECK(cells.size() == 1600);
    // The same at every load.
    ZoneFlora again;
    place_zone_flora(zone, parse_zone_flora_rules("ground road* 0\nground grass* 0 lawn\n"), {}, again);
    REQUIRE(again.instances.size() == flora.instances.size());
    CHECK(again.instances[700].height == flora.instances[700].height);

    // On a slope a patch keeps the ground's: the square's far side rises 32 over 128.
    Zone hill;
    hill.terrain.push_back(square("grass.bmp", 128.0f, 32.0f));
    ZoneFlora sloped;
    place_zone_flora(hill, parse_zone_flora_rules("ground grass* 0 lawn\n"), {}, sloped);
    REQUIRE(sloped.instances.size() == 1600);
    for (const auto& p : sloped.instances) {
        CHECK(p.slope.x == doctest::Approx(0.0f));
        CHECK(p.slope.y == doctest::Approx(0.25f));
        CHECK(p.position.z == doctest::Approx(p.position.y * 0.25f));
    }

    // +green: only over the green texels, which give the patch its colour.
    Image half;
    half.width = half.height = 2;
    half.mips.push_back({});
    for (int px : {0, 1, 0, 1}) {
        const std::uint32_t c = px == 0 ? 0xff285a3cu : 0xff808080u; // green left, grey right
        for (int k = 0; k < 4; ++k) half.mips[0].push_back(static_cast<std::byte>(c >> (8 * k) & 0xff));
    }
    for (auto& v : zone.terrain[0].vertices) v.uv = glm::vec2(v.position) / 128.0f;
    ZoneFlora green;
    place_zone_flora(zone, parse_zone_flora_rules("ground grass* 0 +green lawn\n"), {}, green,
                     [&](std::string_view) { return std::optional<Image>(half); });
    CHECK(green.instances.size() == 800);
    for (const auto& p : green.instances) {
        CHECK(p.position.x < 64.0f);
        CHECK(p.color == 0xff285a3cu);
    }
}

TEST_CASE("zone flora: the lawn tapers where it meets bare ground") {
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 64.0f)); // 20 x 20 squares inside tile (0, 0)
    for (auto& v : zone.terrain[0].vertices) v.position += glm::vec3(32.0f, 32.0f, 0.0f);
    auto rules = parse_zone_flora_rules("lawn_height 2 2\nground grass* 0 lawn\n");
    ZoneFlora flora;
    place_zone_flora(zone, rules, {}, flora);
    REQUIRE(flora.instances.size() == 400);
    auto at = [&](int x, int y) {
        for (const auto& p : flora.instances)
            if (std::lround(p.position.x / kLawnCell - 0.5f) == x && std::lround(p.position.y / kLawnCell - 0.5f) == y)
                return p.height;
        return -1.0f;
    };
    // Squares 10 .. 29 each way: inside, the whole height; at the edge the least, rising over kLawnEdgeCells.
    CHECK(at(20, 20) == doctest::Approx(2.0f));
    CHECK(at(10, 20) == doctest::Approx(2.0f * lawn_edge_factor(1.0f)));
    CHECK(at(10, 10) == doctest::Approx(2.0f * lawn_edge_factor(1.0f)));
    CHECK(at(11, 20) == doctest::Approx(2.0f * lawn_edge_factor(2.0f)));
    CHECK(at(10 + kLawnEdgeCells, 20) == doctest::Approx(2.0f));
    CHECK(lawn_edge_factor(1.0f) == doctest::Approx(0.55f));
    CHECK(lawn_edge_factor(static_cast<float>(kLawnEdgeCells) + 0.5f) == doctest::Approx(1.0f));
    for (float d = 1.0f; d < 5.0f; d += 0.25f) CHECK(lawn_edge_factor(d + 0.25f) >= lawn_edge_factor(d));
    // Across a tile's border too: ground of 256 units over four tiles tapers at its own edge only.
    Zone whole;
    whole.terrain.push_back(square("grass.bmp", 256.0f));
    for (auto& v : whole.terrain[0].vertices) v.position -= glm::vec3(128.0f, 128.0f, 0.0f);
    ZoneFlora full;
    place_zone_flora(whole, rules, {}, full);
    REQUIRE(full.tiles.size() == 4);
    REQUIRE(full.instances.size() == 6400);
    std::size_t edge = 0;
    for (const auto& p : full.instances) {
        const float band = 128.0f - kLawnCell * static_cast<float>(kLawnEdgeCells);
        const bool at_edge = std::abs(p.position.x) > band || std::abs(p.position.y) > band;
        if (at_edge) ++edge;
        CHECK((p.height < 1.99f) == at_edge);
    }
    CHECK(edge == 6400 - 74 * 74);
}

TEST_CASE("zone flora: the lawn's edge under a platform wobbles, and its edges fray") {
    // Ground of 256 units, a platform 20 units over its left half (x < 0): no straight line of bare ground under the
    // platform's straight edge, but one that wanders either side of it by up to kLawnCoverJitter.
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 256.0f));
    for (auto& v : zone.terrain[0].vertices) v.position -= glm::vec3(128.0f, 128.0f, 0.0f);
    Mesh platform = square("roof.bmp", 128.0f);
    for (auto& v : platform.vertices) {
        v.position.x -= 128.0f;
        v.position.y = v.position.y * 2.0f - 128.0f;
        v.position.z = 20.0f;
    }
    zone.terrain.push_back(platform);
    auto rules = parse_zone_flora_rules("ground grass* 0 lawn\nground roof* 0\n");
    ZoneFlora flora;
    place_zone_flora(zone, rules, {}, flora);
    std::map<int, float> first; // a row of squares (y): the least x grown
    for (const auto& p : flora.instances) {
        // Away from the ground's and the platform's own edges.
        if (std::abs(p.position.y) > 100.0f || p.position.x < -100.0f) continue;
        CHECK(p.position.x > -kLawnCoverJitter - kLawnCell);
        const int row = static_cast<int>(std::floor(p.position.y / kLawnCell));
        auto [it, fresh] = first.try_emplace(row, p.position.x);
        if (!fresh) it->second = std::min(it->second, p.position.x);
    }
    REQUIRE(first.size() > 50);
    float lo = 1e9f, hi = -1e9f;
    for (const auto& [row, x] : first) {
        lo = std::min(lo, x);
        hi = std::max(hi, x);
    }
    CHECK(lo < -kLawnCell);         // in under the platform somewhere
    CHECK(hi > 2.0f * kLawnCell);   // short of it elsewhere
    CHECK(hi < kLawnCoverJitter + 2.0f * kLawnCell);

    // The offset stays within its bound and wanders smoothly.
    for (float x = -300.0f; x < 300.0f; x += 3.7f) {
        const glm::vec2 o = lawn_cover_offset({x, 0.5f * x + 11.0f});
        CHECK(std::abs(o.x) <= kLawnCoverJitter);
        CHECK(std::abs(o.y) <= kLawnCoverJitter);
        CHECK(glm::length(lawn_cover_offset({x + kLawnCell, 0.5f * x + 11.0f}) - o) < 1.25f * kLawnCoverJitter);
    }
    // An edge patch keeps a share of its blades of its own, all of them inside.
    float least = 1.0f, most = 0.0f;
    for (int k = 0; k < 200; ++k) {
        const float c = lawn_edge_cover(1.0f, {static_cast<float>(k) * kLawnCell + 1.0f, 7.0f});
        CHECK(c >= 0.25f);
        CHECK(c <= 0.85f);
        least = std::min(least, c);
        most = std::max(most, c);
    }
    CHECK(most - least > 0.4f);
    CHECK(lawn_edge_cover(static_cast<float>(kLawnEdgeCells) + 0.5f, {3.0f, 5.0f}) == doctest::Approx(1.0f));
    std::size_t frayed = 0;
    for (const auto& p : flora.instances)
        if (p.cover < 1.0f) ++frayed;
    CHECK(frayed > 0);
}

TEST_CASE("zone flora: the lawn grows no lone tufts") {
    auto rules = parse_zone_flora_rules("ground grass* 0 +green lawn\n");
    // Ground a little over one square: its patch has no neighbours and goes.
    Zone speck;
    speck.terrain.push_back(square("grass.bmp", kLawnCell * 1.5f));
    for (auto& v : speck.terrain[0].vertices) v.position += glm::vec3(32.0f, 32.0f, 0.0f);
    ZoneFlora none;
    place_zone_flora(speck, parse_zone_flora_rules("ground grass* 0 lawn\n"), {}, none);
    CHECK(none.instances.empty());

    // A texture green but for a scatter of single grey texels (one in nine): a square's majority keeps the lawn whole
    // over them. And one grey but for a scatter of green ones grows nothing.
    auto scatter = [](bool green_ground) {
        Image img;
        img.width = img.height = 96;
        img.mips.push_back({});
        for (std::uint32_t y = 0; y < img.height; ++y)
            for (std::uint32_t x = 0; x < img.width; ++x) {
                const bool odd = x % 3 == 1 && y % 3 == 1;
                const std::uint32_t c = (odd != green_ground) ? 0xff285a3cu : 0xff808080u;
                for (int k = 0; k < 4; ++k) img.mips[0].push_back(static_cast<std::byte>(c >> (8 * k) & 0xff));
            }
        return img;
    };
    Zone zone;
    zone.terrain.push_back(square("grass.bmp", 128.0f));
    for (auto& v : zone.terrain[0].vertices) v.uv = glm::vec2(v.position) / 128.0f;
    for (bool green_ground : {true, false}) {
        const Image img = scatter(green_ground);
        ZoneFlora flora;
        place_zone_flora(zone, rules, {}, flora, [&](std::string_view) { return std::optional<Image>(img); });
        if (green_ground) CHECK(flora.instances.size() == 1600);
        else CHECK(flora.instances.empty());
    }
}

TEST_CASE("zone flora: the lawn's height wanders smoothly between 0 and 1") {
    float lo = 1.0f, hi = 0.0f;
    for (float x = -500.0f; x < 500.0f; x += 7.0f)
        for (float y = -300.0f; y < 300.0f; y += 11.0f) {
            const float h = lawn_height_noise({x, y});
            CHECK(h >= 0.0f);
            CHECK(h <= 1.0f);
            lo = std::min(lo, h);
            hi = std::max(hi, h);
            // Neighbouring patches differ by little.
            CHECK(std::abs(lawn_height_noise({x + kLawnCell, y}) - h) < 0.2f);
        }
    CHECK(hi - lo > 0.5f);
}

TEST_CASE("lawn: Grass Density scales each draw's blades, which keep their width") {
    for (std::size_t k = 0; k < render::kLawnLods.size(); ++k)
        CHECK(render::lawn_lod_blades(k) == render::kLawnLods[k].blades);
    CHECK(render::lawn_lod_blades(0, 2.0f) == 98);
    CHECK(render::lawn_lod_blades(1, 0.5f) == 8);
    CHECK(render::lawn_lod_blades(2, 0.25f) == 2);
    CHECK(render::lawn_lod_blades(0, 3.0f) == 147);
    CHECK(render::lawn_lod_blades(0, 10.0f) == 147); // clamped to kMaxGrassDensity
    CHECK(render::lawn_lod_blades(2, 0.0f) == 2);    // and kMinGrassDensity
    CHECK(render::lawn_lod_blades(0, std::numeric_limits<float>::quiet_NaN()) == 49);
    CHECK(render::lawn_lod_blades(3) == 0);
    for (float density : {0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f}) {
        CHECK(render::lawn_blades(0.0f, density) == static_cast<float>(render::lawn_lod_blades(0, density)));
        CHECK(render::lawn_blades(5000.0f, density) == static_cast<float>(render::lawn_lod_blades(2, density)));
        CHECK(render::lawn_blade_width(0.0f, density) == render::kLawnBladeWidth);
        // Each draw holds the blades that stand anywhere in its range.
        for (float d = 0.0f; d < 400.0f; d += 5.0f)
            CHECK(static_cast<float>(render::lawn_lod_blades(render::lawn_lod(d), density)) + 1e-3f >=
                  render::lawn_blades(d, density));
    }
    CHECK(render::grass_density_percent(100) == 100);
    CHECK(render::grass_density_percent(0) == 25);
    CHECK(render::grass_density_percent(300) == 300);
    CHECK(render::grass_density_percent(1000) == 300);
}

TEST_CASE("lawn: each step draws every blade that stands in it, within its level") {
    CHECK(render::lawn_step(0.0f) == 0);
    for (std::size_t k = 0; k < render::kLawnSteps.size(); ++k) {
        CHECK(render::lawn_step(std::nextafter(render::kLawnSteps[k], 0.0f)) == k);
        CHECK(render::lawn_step(render::kLawnSteps[k]) == k + 1);
    }
    CHECK(render::lawn_step(5000.0f) == render::kLawnStepCount - 1);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(render::lawn_step(nan) == render::kLawnStepCount - 1);
    CHECK(render::lawn_lod(nan) == render::lawn_lod(render::kLawnSteps.back()));
    CHECK(render::lawn_step_blades(render::kLawnStepCount) == 0);
    CHECK(render::lawn_draw_blades(render::kLawnStepCount, 1.0f, false) == 0);
    for (float density : {0.25f, 1.0f, 3.0f}) {
        for (int i = 0; i <= 800; ++i) {
            const float d = 0.5f * static_cast<float>(i);
            const std::size_t step = render::lawn_step(d);
            const std::uint32_t drawn = render::lawn_step_blades(step, density);
            const std::uint32_t level = render::lawn_lod_blades(render::lawn_lod(d), density);
            CHECK(static_cast<float>(drawn) >= render::lawn_blades(d, density));
            CHECK(drawn <= level);
            CHECK(render::lawn_draw_blades(step, density, true) == drawn);
            CHECK(render::lawn_draw_blades(step, density, false) == level);
        }
    }
}

TEST_CASE("lawn: the steps run fewer vertices than the levels over an even ring of patches") {
    double levels = 0.0, steps = 0.0;
    for (int i = 0; i < 800; ++i) {
        const float d = 0.5f * static_cast<float>(i) + 0.25f; // a ring's patches grow with its radius
        const std::size_t lod = render::lawn_lod(d);
        const std::uint32_t per_blade = render::kLawnLods[lod].vertices() / render::kLawnLods[lod].blades;
        levels += static_cast<double>(d) * render::lawn_lod_blades(lod) * per_blade;
        steps += static_cast<double>(d) * render::lawn_step_blades(render::lawn_step(d)) * per_blade;
    }
    CHECK(steps < 0.86 * levels);
}

TEST_CASE("lawn: the vertex shader takes a patch's blades from its distance, not from the draw") {
    std::ifstream in(HAILSTONE_SOURCE_DIR "/shaders/lawn.vert", std::ios::binary);
    REQUIRE(in);
    std::string line;
    bool reads_segments = false;
    while (std::getline(in, line)) {
        const std::string code = line.substr(0, line.find("//"));
        CHECK(code.find("lod.x") == std::string::npos);
        if (code.find("pc.lod.y") != std::string::npos) reads_segments = true;
    }
    CHECK(reads_segments);
}

TEST_CASE("lawn: levels of detail and the far patches' stride") {
    CHECK(render::lawn_lod(0.0f) == 0);
    CHECK(render::lawn_lod(render::kLawnNear + 1.0f) == 1);
    CHECK(render::lawn_lod(render::kLawnMid + 1.0f) == 2);
    CHECK(render::kLawnLods[0].vertices() == 49 * 15);
    CHECK(render::kLawnLods[2].vertices() == 9 * 3);
    // The blades thin out smoothly, never more than the draw a patch is in holds, and the width grows as they thin.
    CHECK(render::lawn_blades(0.0f) == 49.0f);
    CHECK(render::lawn_blades(render::kLawnNear) == doctest::Approx(16.0f));
    CHECK(render::lawn_blades(render::kLawnMid) == doctest::Approx(9.0f));
    CHECK(render::lawn_blades(5000.0f) == 9.0f);
    float last_n = 49.0f, last_w = 0.0f;
    for (float d = 0.0f; d < 600.0f; d += 0.5f) {
        const float n = render::lawn_blades(d), w = render::lawn_blade_width(d);
        CHECK(n <= static_cast<float>(render::kLawnLods[render::lawn_lod(d)].blades) + 1e-4f);
        CHECK(n <= last_n);
        CHECK(last_n - n < 0.5f); // no step
        CHECK(w >= last_w);
        last_n = n;
        last_w = w;
    }
    CHECK(render::lawn_blade_width(0.0f) == render::kLawnBladeWidth);
    // Far patches: those a coarser stride drops fade out over the band before it, the kept ones grow to take their
    // squares, smoothly.
    CHECK(render::lawn_patch_fade(1, 0.0f) == 1.0f);
    CHECK(render::lawn_patch_fade(1, render::kFloraReach - render::kLawnStrideBand) == 1.0f);
    CHECK(render::lawn_patch_fade(1, render::kFloraReach) == 0.0f);
    CHECK(render::lawn_patch_fade(2, render::kFloraReach * 2.0f) == 0.0f);
    CHECK(render::lawn_patch_fade(4, 5000.0f) == 1.0f);
    CHECK(render::lawn_patch_side(1, 0.0f) == kLawnCell);
    CHECK(render::lawn_patch_side(2, render::kFloraReach) == doctest::Approx(2.0f * kLawnCell));
    CHECK(render::lawn_patch_side(4, render::kFloraReach) == doctest::Approx(2.0f * kLawnCell));
    CHECK(render::lawn_patch_side(4, render::kFloraReach * 2.0f) == doctest::Approx(4.0f * kLawnCell));
    for (std::uint32_t own : {1u, 2u, 4u}) {
        float fade = 1.0f, side = 0.0f;
        for (float d = 0.0f; d < 1300.0f; d += 1.0f) {
            CHECK(render::lawn_patch_fade(own, d) <= fade);
            CHECK(fade - render::lawn_patch_fade(own, d) < 0.03f);
            CHECK(render::lawn_patch_side(own, d) >= side);
            CHECK(render::lawn_patch_side(own, d) - side < 0.2f + (side == 0.0f ? kLawnCell : 0.0f));
            // A patch is gone wherever lawn_stride drops it (a far tile skips those).
            if (own < render::lawn_stride(d)) CHECK(render::lawn_patch_fade(own, d) == 0.0f);
            fade = render::lawn_patch_fade(own, d);
            side = render::lawn_patch_side(own, d);
        }
    }
    CHECK(render::lawn_stride(0.0f) == 1);
    CHECK(render::lawn_stride(render::kFloraReach) == 1);
    CHECK(render::lawn_stride(render::kFloraReach + 1.0f) == 2);
    CHECK(render::lawn_stride(render::kFloraReach * 2.0f) == 2);
    CHECK(render::lawn_stride(render::kMaxFloraReach) == 4);
    // A patch's own stride: its square's column and row, negative ones too.
    const float c = kLawnCell;
    CHECK(render::lawn_patch_stride({0.5f * c, 0.5f * c}) == 4);
    CHECK(render::lawn_patch_stride({2.5f * c, 0.5f * c}) == 2);
    CHECK(render::lawn_patch_stride({2.5f * c, 1.5f * c}) == 1);
    CHECK(render::lawn_patch_stride({-3.5f * c, -7.5f * c}) == 4); // squares -4 and -8
    CHECK(render::lawn_patch_stride({-1.5f * c, -3.5f * c}) == 2); // -2 and -4
    CHECK(render::lawn_patch_stride({-0.5f * c, 0.5f * c}) == 1);  // -1
    CHECK(render::lawn_stride(std::numeric_limits<float>::infinity()) >= 1);
}

TEST_CASE("zone flora: cull whole lawn patches but keep blades that reach into the view") {
    // Orthographic Vulkan clip space: x and y in [-1,1], z in [0,1].
    const auto view = render::frustum_from(glm::mat4(1.0f));
    FloraInstance patch;
    patch.height = 1.5f;
    patch.slope = {0.25f, -0.5f};
    for (float density : {0.25f, 1.0f, 3.0f}) {
        const float width = render::lawn_blade_width(render::kLawnMid, density);
        for (float d : {0.0f, 90.0f, 250.0f, 400.0f, 800.0f, 1200.0f}) {
            const float side = render::lawn_patch_side(4, d);
            auto visible = [&](glm::vec3 centre) {
                patch.position = centre;
                return render::box_in_frustum(view, render::lawn_patch_bounds(patch, side, width));
            };
            CHECK(visible({0, 0, 0.5f}));
            // The edge of a blade can still enter from the side, or its tip rise from below.
            const float bent = 0.5f * side + patch.height * 1.1f * 0.9f +
                               0.5f * render::lawn_blade_width(d, density) * side / kLawnCell;
            CHECK(visible({1.0f + bent, 0, 0.5f}));
            CHECK(visible({0, -1.0f - bent, 0.5f}));
            CHECK(visible({0, 0, -0.5f * side * 0.75f - patch.height * 1.1f}));
            for (float sign : {-1.0f, 1.0f}) {
                CHECK_FALSE(visible({sign * 25.0f, 0, 0.5f}));
                CHECK_FALSE(visible({0, sign * 25.0f, 0.5f}));
                CHECK_FALSE(visible({0, 0, sign * 25.0f}));
            }
        }
    }
}

TEST_CASE("zone flora: a single load supplies the zone and the land as Horizon hills changes") {
    test::ScratchDir dir("zone_flora_land");
    std::ofstream(dir.path() / "default.txt") << "donor absent.eqg\nground grass* 0 lawn\n";
    const GameDir game(dir.path());
    Zone zone;
    zone.name = "test";
    zone.terrain.push_back(square("grass.bmp", 128.0f));
    FloraExtraGround land;
    land.texture = "grass.bmp";
    land.density = 0.01f;
    land.triangles = {{128, 0, 0}, {256, 0, 0}, {256, 128, 0}, {128, 0, 0}, {128, 128, 0}, {256, 128, 0}};
    REQUIRE(add_zone_flora(game, zone, dir.path(), true, &land) > 0);
    const auto grower = zone.flora.grower;
    REQUIRE(grower);
    CHECK(add_zone_flora(game, zone, dir.path(), true, &land) == 0);
    CHECK(zone.flora.grower == grower);
    CHECK_FALSE(grower->has_land(grower->tiles().size()));
    std::size_t inside = 0, past = 0;
    for (std::size_t t = 0; t < grower->tiles().size(); ++t) {
        std::vector<FloraInstance> bare, extended, hidden;
        grower->grow(t, bare, nullptr, {}, false);
        grower->grow(t, extended);
        grower->grow(t, hidden, nullptr, {}, false);
        CHECK(hidden.size() == bare.size());
        for (const auto& p : bare) CHECK(p.position.x < 128.0f);
        for (const auto& p : extended)
            if (p.position.x >= 128.0f) {
                CHECK(grower->has_land(t));
                ++past;
            }
        inside += bare.size();
    }
    CHECK(inside == 1600);
    CHECK(past > 1200);
    // Native flora survives the land build. The land alone cannot give a bare zone a lawn.
    Zone native;
    native.name = "test";
    native.flora.instances.emplace_back();
    CHECK(add_zone_flora(game, native, dir.path(), true, &land) == 0);
    CHECK(native.flora.instances.size() == 1);
    native.flora = {};
    CHECK(add_zone_flora(game, native, dir.path(), true, &land) == 0);
    CHECK(native.flora.empty());
}

TEST_CASE("zone flora: plants made on a worker thread are the ones made at once") {
    test::ScratchDir dir("zone_flora_worker");
    std::ofstream(dir.path() / "default.txt") << "donor absent.eqg\nground grass* 0 lawn\n";
    const GameDir game(dir.path());
    Zone direct;
    direct.name = "test";
    direct.terrain.push_back(square("grass.bmp", 128.0f));
    auto land = std::make_shared<FloraExtraGround>();
    land->texture = "grass.bmp";
    land->density = 0.01f;
    land->triangles = {{128, 0, 0}, {256, 0, 0}, {256, 128, 0}, {128, 0, 0}, {128, 128, 0}, {256, 128, 0}};
    const Zone bare = direct;
    const std::size_t tiles = add_zone_flora(game, direct, dir.path(), true, land.get());
    REQUIRE(tiles > 0);
    core::WorkerPool two(2), none(0);
    for (core::WorkerPool* pool : {&two, &none, static_cast<core::WorkerPool*>(nullptr)}) {
        Zone zone = bare;
        {
            ZoneFloraTask left(pool); // the zone is left before the plants are wanted
            left.start(game, zone, dir.path(), true, land);
        }
        CHECK(zone.flora.empty());
        ZoneFloraTask task(pool);
        CHECK_FALSE(task.started());
        task.start(game, zone, dir.path(), true, land);
        task.start(game, zone, dir.path(), true, nullptr); // the first one counts
        CHECK(task.started());
        CHECK(task.finish(zone) == tiles);
        REQUIRE(zone.flora.grower);
        REQUIRE(zone.flora.tiles.size() == direct.flora.tiles.size());
        CHECK(zone.flora.tile_size == direct.flora.tile_size);
        for (std::size_t t = 0; t < tiles; ++t) {
            CHECK(zone.flora.tiles[t].min == direct.flora.tiles[t].min);
            std::vector<FloraInstance> a, b;
            direct.flora.grower->grow(t, a);
            zone.flora.grower->grow(t, b);
            REQUIRE(a.size() == b.size());
            bool same = true;
            for (std::size_t i = 0; i < a.size(); ++i)
                same = same && a[i].position == b[i].position && a[i].width == b[i].width &&
                       a[i].height == b[i].height && a[i].rotation == b[i].rotation && a[i].color == b[i].color &&
                       a[i].definition == b[i].definition && a[i].slope == b[i].slope && a[i].cover == b[i].cover;
            CHECK(same);
        }
    }
    // Never started, and a zone that grows nothing.
    Zone zone = bare;
    ZoneFloraTask idle(&two);
    CHECK(idle.finish(zone) == 0);
    zone.terrain.clear();
    ZoneFloraTask nothing(&two);
    nothing.start(game, zone, dir.path(), true, land);
    CHECK(nothing.finish(zone) == 0);
    CHECK(zone.flora.empty());
}

TEST_CASE("zone flora: preparing a zone tells once when its land is final") {
    Zone zone;
    zone.name = "test";
    zone.terrain.push_back(square("grass.bmp", 128.0f));
    int calls = 0;
    std::shared_ptr<const render::HorizonBuild> told;
    render::ZoneRenderOptions options;
    options.land_ready = [&](const std::shared_ptr<const render::HorizonBuild>& land) {
        ++calls;
        told = land;
    };
    const auto prepared = render::ZoneRenderer::prepare(zone, options, 8);
    REQUIRE(prepared);
    CHECK(calls == 1);
    CHECK(told == render::ZoneRenderer::prepared_land(*prepared).build);
}

TEST_CASE("zone flora: extra ground past the zone (the land by its edge) grows as the zone's of its texture") {
    Zone zone;
    zone.name = "test";
    zone.terrain.push_back(square("grass.bmp", 128.0f)); // tile (0, 0)
    const auto rules = parse_zone_flora_rules("ground grass* 0 lawn\n");
    // A level square beside it, past the zone's own ground (tile (1, 0)), either winding, and one on bare ground.
    FloraExtraGround extra;
    extra.texture = "GRASS.BMP";
    extra.density = 0.01f;
    extra.triangles = {{128, 0, 0}, {256, 0, 0}, {256, 128, 0}, {128, 0, 0}, {128, 128, 0}, {256, 128, 0}};
    ZoneFloraGrower plain(zone, rules, {}, {});
    ZoneFloraGrower grower(zone, rules, {}, {}, &extra);
    CHECK(plain.tiles().size() < grower.tiles().size());
    std::size_t past = 0;
    for (std::size_t t = 0; t < grower.tiles().size(); ++t) {
        std::vector<FloraInstance> plants;
        grower.grow(t, plants);
        for (const auto& p : plants)
            if (p.position.x >= 128.0f + kLawnCell && p.definition == kLawnDefinition) ++past;
    }
    CHECK(past > 1200); // most of its 40 x 40 squares
    // A texture the rules do not grow on: nothing more.
    extra.texture = "road.bmp";
    ZoneFloraGrower bare(zone, rules, {}, {}, &extra);
    CHECK(bare.tiles().size() == plain.tiles().size());
}

TEST_CASE("zone flora: grass grows in a zone line's region (a classic zone's can be a field's size)") {
    // North Qeynos's line to Qeynos Hills is a box over the whole field north of the city: no grass grew there.
    Zone zone;
    zone.name = "test";
    zone.terrain.push_back(square("grass.bmp", 128.0f));
    zone.regions = ZoneRegions::from_boxes({{"ATP_00001", {64, 64, 0}, {0, 0, 0}, {200, 200, 100}}});
    REQUIRE(zone.regions.lookup({64, 64, 1}).is_zone_line());
    ZoneFlora flora;
    place_zone_flora(zone, parse_zone_flora_rules("ground grass* 0 lawn\n"), {}, flora);
    CHECK(flora.instances.size() == 1600);
    // Water still keeps it out.
    zone.regions = ZoneRegions::from_boxes({{"AWT_pond", {64, 64, 0}, {0, 0, 0}, {200, 200, 100}}});
    place_zone_flora(zone, parse_zone_flora_rules("ground grass* 0 lawn\n"), {}, flora);
    CHECK(flora.instances.empty());
}

namespace lawn_shape_test {
using glm::clamp;
using glm::mix;
using glm::smoothstep;
using glm::uint;
#include "../shaders/lawn_shape.glsl"
} // namespace lawn_shape_test

TEST_CASE("zone flora: meadow blades vary within the original culling bounds") {
    using namespace lawn_shape_test;
    for (float size : {0.0f, 0.5f, 1.0f}) {
        CHECK(meadow_width(size) > 0);
        CHECK(meadow_width(size) <= 1);
        CHECK(meadow_height(size, -1) > 0);
        CHECK(meadow_height(size, 1) <= 1);
        CHECK(meadow_height(size, -1) < meadow_height(size, 1));
    }
}

TEST_CASE("zone flora: each lawn draw starts with all surviving blades at full height") {
    using namespace lawn_shape_test;
    for (float density : {0.25f, 1.0f, 3.0f}) {
        for (float d : {render::kLawnFull, render::kLawnNear, render::kLawnMid}) {
            const float count = static_cast<float>(render::lawn_lod_blades(render::lawn_lod(d), density));
            const float shown = render::lawn_blades(d, density);
            CHECK(lawn_growth(shown, count - 1) == 1.0f);
            CHECK(lawn_growth(shown, count) == 0.0f);
            CHECK(lawn_growth(shown - 0.5f, count - 1) == doctest::Approx(0.5f));
        }
    }
}

TEST_CASE("zone flora: the last curved strip fits the distant triangle without losing area") {
    using namespace lawn_shape_test;
    float near_area = 0;
    const int segments = 2; // the centre blade of the tuft
    for (int i = 0; i <= segments; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segments);
        CHECK(lawn_curve(t, 1) == doctest::Approx(t));
        CHECK(lawn_profile(t, 1) == doctest::Approx((1 - t) * lawn_profile(0, 1)));
        near_area += lawn_profile(t, 0) * (i == 0 || i == segments ? 0.5f : 1.0f);
    }
    CHECK(0.5f * lawn_profile(0, 1) >= near_area / static_cast<float>(segments));
    CHECK(lawn_curve(0.5f, 0) < lawn_curve(0.5f, 1));
    CHECK(lawn_profile(1, 0) == 0);
}

TEST_CASE("zone flora: every density fits three shoots in the near draw and one in the far draw") {
    using namespace lawn_shape_test;
    for (std::size_t k = 0; k < render::kLawnLods.size(); ++k) {
        const bool close = k < 2;
        const auto lod = render::kLawnLods[k];
        const int vertices = static_cast<int>(lod.vertices() / lod.blades);
        REQUIRE(vertices == (close ? 15 : 3));
        int tips[3]{};
        for (int v = 0; v < vertices; ++v) {
            const int shoot = lawn_shoot(v);
            REQUIRE(shoot >= -1);
            REQUIRE(shoot <= 1);
            CHECK(shoot == lawn_shoot(v - v % 3));
            if (lawn_level(v, close) == 1) {
                CHECK(lawn_side(v, close) == 0);
                ++tips[shoot + 1];
            } else {
                CHECK(std::abs(lawn_side(v, close)) == 1);
            }
        }
        CHECK(tips[1] == 1);
        CHECK(tips[0] == (close ? 1 : 0));
        CHECK(tips[2] == (close ? 1 : 0));
    }
    for (float size : {0.0f, 0.5f, 1.0f}) {
        CHECK(lawn_shoot_scale(size, 0) < 1);
        CHECK(lawn_shoot_scale(size, 0) > lawn_shoot_scale(size, 0.5f));
        CHECK(lawn_shoot_scale(size, 1) == 0);
    }
}

namespace {

constexpr float kLevelSide = 128.0f; // a tile

// `n` x `n` squares of level ground from `origin`, kLevelSide across, at `height` over it, added to `mesh`'s vertices;
// their indices to `indices`.
template <class Height>
void add_grid(Mesh& mesh, std::vector<std::uint32_t>& indices, glm::vec2 origin, int n, Height height) {
    const float cell = kLevelSide / static_cast<float>(n);
    const auto first = static_cast<std::uint32_t>(mesh.vertices.size());
    for (int y = 0; y <= n; ++y)
        for (int x = 0; x <= n; ++x) {
            Vertex v;
            const glm::vec2 local(static_cast<float>(x) * cell, static_cast<float>(y) * cell);
            v.position = glm::vec3(origin + local, height(local));
            v.normal = {0, 0, 1};
            mesh.vertices.push_back(v);
        }
    const auto row = static_cast<std::uint32_t>(n + 1);
    for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(n); ++y)
        for (std::uint32_t x = 0; x < static_cast<std::uint32_t>(n); ++x) {
            const std::uint32_t a = first + y * row + x;
            indices.insert(indices.end(), {a, a + 1, a + row + 1, a, a + row + 1, a + row});
        }
}

// A ground with coarser levels made by hand: level 0 is 32 x 32 squares at `height`, level 1 16 x 16 `off1` over it
// and level 2 8 x 8 `off2` over it (under it when negative), measured 0.4 and 0.9 off.
template <class Height>
void add_levelled(Zone& zone, glm::vec2 origin, Height height, float off1, float off2) {
    Mesh m = square("grass.bmp", 1.0f); // for its material
    m.vertices.clear();
    m.indices.clear();
    add_grid(m, m.indices, origin, 32, height);
    m.parts = {{0, static_cast<std::uint32_t>(m.indices.size()), 0, true}};
    zone.terrain.push_back(m);
    std::array<Zone::GroundLevel, Zone::kCoarseGround> levels;
    for (std::size_t l = 0; l < Zone::kCoarseGround; ++l) {
        const float off = l == 0 ? off1 : off2;
        add_grid(m, levels[l].indices, origin, 16 >> l, [&](glm::vec2 p) { return height(p) + off; });
        levels[l].source.assign(levels[l].indices.size() / 3, 0);
        levels[l].parts = {{0, static_cast<std::uint32_t>(levels[l].indices.size()), 0, true}};
    }
    std::vector<std::array<float, Zone::kCoarseGround>> error(m.indices.size() / 3, {0.4f, 0.9f});
    zone.draw_terrain.push_back(std::move(m));
    zone.draw_terrain_levels.push_back(std::move(levels));
    zone.draw_terrain_error.push_back(std::move(error));
}

constexpr std::size_t kLevel0 = 2048, kLevel1 = 512, kLevel2 = 128; // add_levelled's triangles

// Every tile's plants, by where they stand on the plane.
std::map<std::pair<long, long>, FloraInstance> grow_all(const ZoneFloraGrower& grower) {
    std::map<std::pair<long, long>, FloraInstance> out;
    for (std::size_t t = 0; t < grower.tiles().size(); ++t) {
        std::vector<FloraInstance> plants;
        grower.grow(t, plants);
        for (const auto& p : plants)
            out[{std::lround(p.position.x / kLawnCell - 0.5f), std::lround(p.position.y / kLawnCell - 0.5f)}] = p;
    }
    return out;
}

ZoneFloraRules lawn_rules() { return parse_zone_flora_rules("ground grass* 0 lawn\n"); }

// The plants on a coarser level of `zone` (the finest that fits `pieces`) are those on its drawn ground.
void check_stands_as_drawn(const Zone& zone, std::size_t pieces, std::size_t level) {
    const ZoneFloraGrower drawn(zone, lawn_rules(), {}, {});
    const ZoneFloraGrower coarse(zone, lawn_rules(), {}, {}, nullptr, {.pieces = pieces});
    REQUIRE(drawn.level() == 0);
    REQUIRE(coarse.level() == level);
    const auto want = grow_all(drawn), got = grow_all(coarse);
    REQUIRE(!want.empty());
    CHECK(got.size() == want.size());
    float off = 0.0f;
    for (const auto& [at, p] : want) {
        const auto found = got.find(at);
        if (found == got.end()) continue;
        off = std::max(off, std::abs(found->second.position.z - p.position.z));
    }
    CHECK(off < 1e-3f);
    CHECK(coarse.ground_tally().tried > 0);
    CHECK(coarse.ground_tally().missed == 0);
    CHECK(drawn.ground_tally().tried == 0);
}

// Every tile and every plant of two growers equal in all fields.
void check_same_plants(const ZoneFloraGrower& a, const ZoneFloraGrower& b) {
    CHECK(a.tiles() == b.tiles());
    CHECK(a.triangles() == b.triangles());
    CHECK(a.level() == b.level());
    REQUIRE(a.tiles().size() == b.tiles().size());
    for (std::size_t t = 0; t < a.tiles().size(); ++t) {
        std::vector<FloraInstance> pa, pb;
        a.grow(t, pa);
        b.grow(t, pb);
        REQUIRE(pa.size() == pb.size());
        bool same = true;
        for (std::size_t i = 0; i < pa.size(); ++i)
            same = same && pa[i].position == pb[i].position && pa[i].width == pb[i].width &&
                   pa[i].height == pb[i].height && pa[i].rotation == pb[i].rotation && pa[i].color == pb[i].color &&
                   pa[i].definition == pb[i].definition && pa[i].slope == pb[i].slope && pa[i].cover == pb[i].cover;
        CHECK(same);
    }
}

// Gives every triangle of the drawn ground, level 0 and coarser, three vertices of its own.
void unshare_drawn_ground(Zone& zone) {
    for (std::size_t mi = 0; mi < zone.draw_terrain.size(); ++mi) {
        Mesh& mesh = zone.draw_terrain[mi];
        std::vector<Vertex> vertices;
        auto expand = [&](std::vector<std::uint32_t>& indices) {
            for (std::size_t i = 0; i + 3 <= indices.size(); i += 3) {
                const std::uint32_t old[3] = {indices[i], indices[i + 1], indices[i + 2]};
                for (int k = 0; k < 3; ++k) {
                    vertices.push_back(mesh.vertices[old[k]]);
                    indices[i + k] = static_cast<std::uint32_t>(vertices.size() - 1);
                }
            }
        };
        expand(mesh.indices);
        for (auto& level : zone.draw_terrain_levels[mi]) expand(level.indices);
        mesh.vertices = std::move(vertices);
    }
}

} // namespace

TEST_CASE("zone flora: on a coarser level the plants stand on the drawn ground, over a bulge and a hollow") {
    for (const float rise : {1.0f, -1.0f}) {
        CAPTURE(rise);
        const auto height = [rise](glm::vec2 p) {
            const float k = std::numbers::pi_v<float> / kLevelSide;
            return rise * std::sin(p.x * k) * std::sin(p.y * k);
        };
        // A coarser level cuts under a bulge and over a hollow.
        Zone zone;
        add_levelled(zone, {0, 0}, height, -0.4f * rise, -0.9f * rise);
        check_stands_as_drawn(zone, kLevel0 - 1, 1);
        check_stands_as_drawn(zone, kLevel1 - 1, 2);
    }
}

TEST_CASE("zone flora: a coarser level's plants on a border of the cover grid's cells") {
    // The ground starts at a square's centre, so a cell border (every 64 units from there) runs through centres.
    Zone zone;
    add_levelled(zone, glm::vec2(kLawnCell * 0.5f), [](glm::vec2) { return 0.0f; }, -0.4f, -0.9f);
    check_stands_as_drawn(zone, kLevel0 - 1, 1);
    check_stands_as_drawn(zone, kLevel1 - 1, 2);
}

TEST_CASE("zone flora: a coarser level's plants keep to their own floor, closer than the level's error") {
    // Two floors 0.6 apart, the level's pieces 0.2 toward each other; the lower floor is under the upper's cover.
    Zone zone;
    add_levelled(zone, {0, 0}, [](glm::vec2) { return 0.0f; }, 0.2f, 0.2f);
    add_levelled(zone, {0, 0}, [](glm::vec2) { return 0.6f; }, -0.2f, -0.2f);
    check_stands_as_drawn(zone, 2 * kLevel0 - 1, 1);
}

TEST_CASE("zone flora: corners shared by triangles or not give the same plants") {
    const auto rules = parse_zone_flora_rules("ground grass* 10 lawn grass\n");
    const std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    Zone zone;
    add_levelled(zone, {0, 0}, [](glm::vec2) { return 0.0f; }, 0.0f, 0.0f);
    // A roof over part of the ground.
    Mesh roof = square("roof.bmp", 50.0f);
    for (auto& v : roof.vertices) {
        v.position.y *= 2.0f;
        v.position.z = 20.0f;
    }
    zone.terrain.push_back(roof);
    zone.draw_terrain.push_back(roof);
    zone.draw_terrain_levels.emplace_back();
    zone.draw_terrain_error.emplace_back();
    // A ground triangle large enough to be split, beside the first.
    Mesh big;
    for (const glm::vec3 p : {glm::vec3(256, 0, 0), glm::vec3(384, 0, 0), glm::vec3(384, 128, 0)}) {
        Vertex v;
        v.position = p;
        v.normal = {0, 0, 1};
        big.vertices.push_back(v);
    }
    big.indices = {0, 1, 2};
    Material grass_material;
    grass_material.frames = {"grass.bmp"};
    big.materials.push_back(grass_material);
    big.parts = {{0, 3, 0, true}};
    zone.terrain.push_back(big);
    zone.draw_terrain.push_back(big);
    auto& big_levels = zone.draw_terrain_levels.emplace_back();
    for (auto& level : big_levels) {
        level.indices = {0, 1, 2};
        level.source = {0};
        level.parts = {{0, 3, 0, true}};
    }
    std::vector<std::array<float, Zone::kCoarseGround>> big_error(1, {0.4f, 0.9f});
    zone.draw_terrain_error.push_back(std::move(big_error));
    FloraExtraGround extra;
    extra.texture = "grass.bmp";
    extra.density = 0.01f;
    extra.triangles = {{128, 0, 0}, {256, 0, 0}, {256, 128, 0}};
    Zone unshared = zone;
    unshare_drawn_ground(unshared);

    const ZoneFloraGrower shared_grower(zone, rules, defs, {}, &extra);
    const ZoneFloraGrower unshared_grower(unshared, rules, defs, {}, &extra);
    REQUIRE(shared_grower.level() == 0);
    check_same_plants(shared_grower, unshared_grower);
    std::size_t grown = 0;
    for (std::size_t t = 0; t < shared_grower.tiles().size(); ++t) {
        std::vector<FloraInstance> plants;
        shared_grower.grow(t, plants);
        grown += plants.size();
    }
    CHECK(grown > 0);

    // Forced to level 1: 512 triangles of the levelled ground and four pieces of the big one.
    constexpr std::size_t kLevel1Pieces = kLevel1 + 4;
    const ZoneFloraGrower shared_coarse(zone, rules, defs, {}, nullptr, {.pieces = kLevel1Pieces});
    const ZoneFloraGrower unshared_coarse(unshared, rules, defs, {}, nullptr, {.pieces = kLevel1Pieces});
    REQUIRE(shared_coarse.level() == 1);
    check_same_plants(shared_coarse, unshared_coarse);
}

TEST_CASE("zone flora: a refused triangle between two good ones adds nothing") {
    const auto rules = parse_zone_flora_rules("ground grass* 10 grass\n");
    const std::vector<eqg::FloraDefinition> defs = {definition("grass", 2.0f)};
    Mesh mesh;
    Material grass_material;
    grass_material.frames = {"grass.bmp"};
    mesh.materials.push_back(grass_material);
    auto add_vertex = [&](glm::vec3 p) {
        Vertex v;
        v.position = p;
        v.normal = {0, 0, 1};
        mesh.vertices.push_back(v);
        return static_cast<std::uint32_t>(mesh.vertices.size() - 1);
    };
    // Two good squares of 64 units each, with shared corners.
    const std::uint32_t a0 = add_vertex({0, 0, 0}), a1 = add_vertex({64, 0, 0}), a2 = add_vertex({64, 64, 0}),
                       a3 = add_vertex({0, 64, 0});
    const std::uint32_t wall_top = add_vertex({64, 0, 10}); // a vertical wall on the first square's edge
    const std::uint32_t b0 = add_vertex({192, 0, 0}), b1 = add_vertex({256, 0, 0}), b2 = add_vertex({256, 64, 0}),
                       b3 = add_vertex({192, 64, 0});
    const std::uint32_t bad = add_vertex({128, 0, std::numeric_limits<float>::quiet_NaN()});
    const std::uint32_t bad2 = add_vertex({128, 64, 0});
    const std::uint32_t x = static_cast<std::uint32_t>(mesh.vertices.size()); // out of range: refused
    mesh.indices = {a0, a1, a2, a0, a2, a3, a1, wall_top, a2, b0, b1, b2, bad, b0, bad2, b0, b2, b3};
    mesh.parts = {{0, static_cast<std::uint32_t>(mesh.indices.size()), 0, true}};
    Zone refused;
    refused.terrain.push_back(mesh);
    Zone plain = refused;
    // The same triangle numbers: the refused slots are out of range, so every good triangle keeps its seed.
    plain.terrain[0].indices = {a0, a1, a2, a0, a2, a3, x, x, x, b0, b1, b2, x, x, x, b0, b2, b3};
    const ZoneFloraGrower refused_grower(refused, rules, defs, {});
    const ZoneFloraGrower plain_grower(plain, rules, defs, {});
    CHECK(refused_grower.triangles() == 4);
    check_same_plants(refused_grower, plain_grower);
    // Every plant of every tile: the squares lie east of the first tile, so tile 0 alone grows nothing.
    const auto plants = grow_all(refused_grower);
    REQUIRE(!plants.empty());
    std::size_t first = 0, second = 0;
    for (const auto& [at, p] : plants) (p.position.x < 128.0f ? first : second) += 1;
    CHECK(first > 0);
    CHECK(second > 0);
}

TEST_CASE("zone flora: no drawn ground within a piece's margin grows nothing, and is counted") {
    Zone zone;
    add_levelled(zone, {0, 0}, [](glm::vec2) { return 0.0f; }, 2.0f, 2.0f); // farther off than its error says
    const ZoneFloraGrower grower(zone, lawn_rules(), {}, {}, nullptr, {.pieces = kLevel0 - 1});
    CHECK(grow_all(grower).empty());
    CHECK(grower.ground_tally().tried > 0);
    CHECK(grower.ground_tally().missed == grower.ground_tally().tried);
}

TEST_CASE("zone flora: a smoothed hill takes the finest level that fits, with the same lawn") {
    Zone zone;
    Mesh m = square("grass.bmp", 1.0f);
    m.vertices.clear();
    m.indices.clear();
    add_grid(m, m.indices, {0, 0}, 8, [](glm::vec2 p) {
        const glm::vec2 d = p - glm::vec2(64.0f);
        return 24.0f * std::exp(-glm::dot(d, d) / (2.0f * 30.0f * 30.0f));
    });
    m.parts = {{0, static_cast<std::uint32_t>(m.indices.size()), 0, true}};
    zone.terrain.push_back(m);
    refine_ground(zone);
    const ZoneFloraGrower full(zone, lawn_rules(), {}, {});
    REQUIRE(full.level() == 0);
    const auto want = grow_all(full);
    REQUIRE(want.size() > 1500);

    const ZoneFloraGrower fits(zone, lawn_rules(), {}, {}, nullptr, {.pieces = full.triangles()});
    CHECK(fits.level() == 0);
    const auto same = grow_all(fits);
    REQUIRE(same.size() == want.size());
    for (const auto& [at, p] : want) CHECK(same.at(at).position == p.position);

    const Mesh& drawn = zone.draw_terrain[0];
    const auto height_at = [&drawn](glm::vec2 q) {
        for (std::size_t i = 0; i + 3 <= drawn.indices.size(); i += 3) {
            const glm::vec3 &a = drawn.vertices[drawn.indices[i]].position,
                            &b = drawn.vertices[drawn.indices[i + 1]].position,
                            &c = drawn.vertices[drawn.indices[i + 2]].position;
            if (covers_from_above(a, b, c, glm::vec3(q, -1000.0f), 0.0f, 2000.0f)) {
                const float d = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
                const float u = ((q.x - a.x) * (c.y - a.y) - (c.x - a.x) * (q.y - a.y)) / d;
                const float v = ((b.x - a.x) * (q.y - a.y) - (q.x - a.x) * (b.y - a.y)) / d;
                return a.z + (b.z - a.z) * u + (c.z - a.z) * v;
            }
        }
        return std::numeric_limits<float>::quiet_NaN();
    };
    std::size_t level1 = 0;
    for (const std::size_t level : {std::size_t{1}, std::size_t{2}}) {
        CAPTURE(level);
        const std::size_t pieces = level == 1 ? full.triangles() - 1 : level1 - 1;
        const ZoneFloraGrower grower(zone, lawn_rules(), {}, {}, nullptr, {.pieces = pieces});
        REQUIRE(grower.level() == level);
        if (level == 1) level1 = grower.triangles();
        CHECK(grower.tiles() == full.tiles());
        const auto got = grow_all(grower);
        CHECK(got.size() > want.size() * 97 / 100);
        CHECK(got.size() < want.size() * 103 / 100);
        std::size_t off = 0;
        for (const auto& [at, p] : got) {
            const float z = height_at(glm::vec2(p.position));
            if (!std::isnan(z) && std::abs(p.position.z - z) > 1e-2f) ++off;
        }
        CHECK(off == 0);
        const FloraGroundTally tally = grower.ground_tally();
        CHECK(tally.tried > 0);
        CHECK(tally.missed * 200 <= tally.tried); // half a percent
    }
}

TEST_CASE("zone flora: more ground than even the coarsest level fits grows thinner all over, with a warning") {
    Zone zone;
    const auto flat = [](glm::vec2) { return 0.0f; };
    add_levelled(zone, {0, 0}, flat, 0.0f, 0.0f);
    add_levelled(zone, {512, 0}, flat, 0.0f, 0.0f);
    const std::size_t room = kLevel2; // half of level 2's two meshes
    const ZoneFloraGrower grower(zone, lawn_rules(), {}, {}, nullptr, {.pieces = room});
    CHECK(grower.level() == 2);
    CHECK(grower.triangles() <= room);
    CHECK(grower.triangles() + 1 >= room);
    char lines[4096] = {};
    log::copy_recent_lines(lines, sizeof(lines));
    CHECK(std::string_view(lines).find("grows thinner") != std::string_view::npos);
    std::size_t first = 0, last = 0;
    for (const auto& [at, p] : grow_all(grower)) (p.position.x < 256.0f ? first : last) += 1;
    CHECK(first > 100);
    CHECK(last > 100);
}

TEST_CASE("zone flora: the land keeps its share when the zone's ground fills the rest") {
    Zone zone;
    add_levelled(zone, {0, 0}, [](glm::vec2) { return 0.0f; }, 0.0f, 0.0f);
    FloraExtraGround extra;
    extra.texture = "grass.bmp";
    extra.density = 0.01f;
    extra.triangles = {{256, 0, 0}, {384, 0, 0}, {384, 128, 0}, {256, 0, 0}, {384, 128, 0}, {256, 128, 0}};
    constexpr std::size_t kLand = 8; // each of its two triangles in four
    const ZoneFloraGrower grower(zone, lawn_rules(), {}, {}, &extra, {.pieces = kLevel1 + kLand, .land = 2 * kLand});
    CHECK(grower.level() == 1);
    CHECK(grower.triangles() == kLevel1 + kLand);
    std::size_t land = 0;
    for (const auto& [at, p] : grow_all(grower))
        if (p.position.x >= 256.0f) ++land;
    CHECK(land > 1200);
}

TEST_CASE("lawn: only the isometric camera's cut needs the shader that discards") {
    render::SceneLighting lighting{};
    CHECK_FALSE(render::lawn_needs_cut(lighting));
    lighting.reveal_origin.w = 1.0f;
    CHECK(render::lawn_needs_cut(lighting));
    lighting.reveal_origin.w = 0.0f;
    lighting.reveal_roof.w = 1.0f;
    CHECK(render::lawn_needs_cut(lighting));
}
