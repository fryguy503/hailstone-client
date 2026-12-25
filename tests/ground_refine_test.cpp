// The smoothed ground (assets/ground_refine.h): smooth normals, curved and cut-up ground triangles, no cracks.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "assets/ground_refine.h"
#include "assets/zone.h"
#include "assets/zone_cell.h"
#include "assets/zone_flora.h"
#include "game/collision.h"
#include "game_files.h"
#include "render/zone_renderer.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

Material material(const std::string& name, BlendMode blend = BlendMode::Opaque) {
    Material m;
    m.name = name;
    m.blend = blend;
    m.frames = {name + ".bmp"};
    return m;
}

// A grid of n x n squares `cell` units wide, its heights from `height`, as WLD terrain: clockwise from above, the
// normals up. Squares with x index below `split` go in `first` (when given), the rest in `second`.
template <class Height>
void heightfield(Mesh& first, Mesh& second, int n, float cell, Height height, int split) {
    auto add = [&](Mesh& m, glm::vec3 p) {
        Vertex v;
        v.position = p;
        v.normal = {0, 0, 1};
        v.uv = {p.x / cell, p.y / cell};
        v.color = 0xff808080u;
        m.vertices.push_back(v);
        return static_cast<std::uint32_t>(m.vertices.size() - 1);
    };
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            Mesh& m = x < split ? first : second;
            auto p = [&](int i, int j) {
                const float fx = static_cast<float>(i) * cell, fy = static_cast<float>(j) * cell;
                return glm::vec3(fx, fy, height(fx, fy));
            };
            const std::uint32_t a = add(m, p(x, y)), b = add(m, p(x + 1, y)), c = add(m, p(x + 1, y + 1)),
                                d = add(m, p(x, y + 1));
            // Clockwise seen from above (+z).
            m.indices.insert(m.indices.end(), {a, c, b, a, d, c});
        }
    for (Mesh* m : {&first, &second}) {
        if (m->indices.empty()) continue;
        MeshPart part;
        part.index_count = static_cast<std::uint32_t>(m->indices.size());
        m->parts = {part};
        if (m->materials.empty()) m->materials = {material("grass")};
    }
}

float hill(float x, float y) {
    const float dx = x - 80.0f, dy = y - 80.0f;
    return 60.0f * std::exp(-(dx * dx + dy * dy) / (2.0f * 45.0f * 45.0f));
}

Zone hill_zone(int split = 99) {
    Zone z;
    Mesh a, b;
    b.materials = {material("dirt")};
    heightfield(a, b, 8, 20.0f, hill, split);
    z.terrain.push_back(a);
    if (!b.indices.empty()) z.terrain.push_back(b);
    return z;
}

std::tuple<std::uint32_t, std::uint32_t, std::uint32_t> bits(const glm::vec3& p) {
    std::uint32_t x, y, zz;
    std::memcpy(&x, &p.x, 4);
    std::memcpy(&y, &p.y, 4);
    std::memcpy(&zz, &p.z, 4);
    return {x, y, zz};
}

// How many drawn triangles use each edge, by its corners' exact positions: a crack shows as an edge used once
// inside the ground.
using EdgeCount = std::map<std::pair<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>,
                                     std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>>,
                           int>;
EdgeCount drawn_edges(const Zone& z) {
    EdgeCount out;
    for (const Mesh& m : z.draw_terrain)
        for (std::size_t i = 0; i + 3 <= m.indices.size(); i += 3)
            for (int k = 0; k < 3; ++k) {
                auto a = bits(m.vertices[m.indices[i + static_cast<std::size_t>(k)]].position);
                auto b = bits(m.vertices[m.indices[i + static_cast<std::size_t>((k + 1) % 3)]].position);
                if (b < a) std::swap(a, b);
                ++out[{a, b}];
            }
    return out;
}

bool on_border(const std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>& t, float lo, float hi) {
    float x, y;
    const std::uint32_t bx = std::get<0>(t), by = std::get<1>(t);
    std::memcpy(&x, &bx, 4);
    std::memcpy(&y, &by, 4);
    return x == lo || x == hi || y == lo || y == hi;
}

void check_closed(const Zone& z, float lo, float hi) {
    int inner_once = 0, border_once = 0;
    for (const auto& [edge, count] : drawn_edges(z)) {
        CHECK(count <= 2);
        if (count != 1) continue;
        if (on_border(edge.first, lo, hi) && on_border(edge.second, lo, hi))
            ++border_once;
        else
            ++inner_once;
    }
    CHECK(inner_once == 0);
    CHECK(border_once > 0);
}

// The lit side of a drawn WLD triangle (clockwise from the front).
glm::vec3 front(const Mesh& m, std::size_t i) {
    const glm::vec3 a = m.vertices[m.indices[i]].position, b = m.vertices[m.indices[i + 1]].position,
                    c = m.vertices[m.indices[i + 2]].position;
    return -glm::cross(b - a, c - a);
}

// The cell of terrain mesh m's triangle `tri`, by its flat centroid.
ZoneCell cell_of(const Zone& z, std::size_t m, std::uint32_t tri) {
    const Mesh& mesh = z.terrain[m];
    auto p = [&](std::size_t k) { return mesh.vertices[mesh.indices[tri * 3 + k]].position; };
    return zone_cell(p(0), p(1), p(2));
}

// The refined zone with each source triangle drawn at the level (0 to 2) `level` gives its cell.
template <class Level>
Zone mixed_levels(const Zone& z, Level level) {
    Zone out;
    out.draw_terrain = z.draw_terrain;
    for (std::size_t m = 0; m < z.draw_terrain.size(); ++m) {
        auto& indices = out.draw_terrain[m].indices;
        indices.clear();
        auto take = [&](const std::vector<std::uint32_t>& from, const std::vector<std::uint32_t>& source, int l) {
            for (std::size_t t = 0; t < source.size(); ++t)
                if (level(cell_of(z, m, source[t])) == l)
                    indices.insert(indices.end(), from.begin() + static_cast<std::ptrdiff_t>(t * 3),
                                   from.begin() + static_cast<std::ptrdiff_t>(t * 3 + 3));
        };
        take(z.draw_terrain[m].indices, z.draw_terrain_source[m], 0);
        for (std::size_t l = 0; l < Zone::kCoarseGround; ++l)
            take(z.draw_terrain_levels[m][l].indices, z.draw_terrain_levels[m][l].source, static_cast<int>(l) + 1);
    }
    return out;
}

// The hill within one cell, with flat ground round a hump: straight edges beside cut ones.
Zone hump_zone() {
    Zone z;
    Mesh a, b;
    heightfield(a, b, 6, 20.0f, [](float x, float y) {
        const float dx = x - 60.0f, dy = y - 60.0f;
        return std::max(0.0f, 30.0f - (dx * dx + dy * dy) / 40.0f);
    }, 99);
    z.terrain.push_back(a);
    return z;
}

// Options that cut the hills' sides into up to 3, 4 and 8 segments.
GroundRefineOptions cut_options(float max_offset, float tolerance) {
    GroundRefineOptions o;
    o.max_offset = max_offset;
    o.tolerance = tolerance;
    return o;
}
const std::vector<GroundRefineOptions> kCuts{cut_options(1.0f, 0.1f), cut_options(1.0f, 0.05f),
                                             cut_options(4.0f, 0.03f)};

// The distance from p to the triangle abc (Ericson, Real-Time Collision Detection 5.1.5). In doubles:
// float overstates it on thin triangles.
float triangle_distance(const glm::dvec3& p, const glm::dvec3& a, const glm::dvec3& b, const glm::dvec3& c) {
    const glm::dvec3 ab = b - a, ac = c - a, ap = p - a;
    const double d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
    if (d1 <= 0.0 && d2 <= 0.0) return static_cast<float>(glm::length(ap));
    const glm::dvec3 bp = p - b;
    const double d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
    if (d3 >= 0.0 && d4 <= d3) return static_cast<float>(glm::length(bp));
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) return static_cast<float>(glm::length(p - (a + ab * (d1 / (d1 - d3)))));
    const glm::dvec3 cp = p - c;
    const double d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
    if (d6 >= 0.0 && d5 <= d6) return static_cast<float>(glm::length(cp));
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) return static_cast<float>(glm::length(p - (a + ac * (d2 / (d2 - d6)))));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0.0 && d4 - d3 >= 0.0 && d5 - d6 >= 0.0)
        return static_cast<float>(glm::length(p - (b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6))))));
    const double denom = 1.0 / (va + vb + vc);
    return static_cast<float>(glm::length(p - (a + ab * (vb * denom) + ac * (vc * denom))));
}

// Every level 0 vertex lies within error + tolerance of each coarser level's surface over its terrain triangle.
void check_error_bound(const Zone& z, float tolerance) {
    for (std::size_t m = 0; m < z.draw_terrain.size(); ++m) {
        const Mesh& out = z.draw_terrain[m];
        std::vector<std::vector<std::uint32_t>> fine(z.terrain[m].indices.size() / 3);
        for (std::size_t t = 0; t < z.draw_terrain_source[m].size(); ++t)
            for (std::size_t k = 0; k < 3; ++k) fine[z.draw_terrain_source[m][t]].push_back(out.indices[t * 3 + k]);
        for (std::size_t l = 0; l < Zone::kCoarseGround; ++l) {
            const Zone::GroundLevel& level = z.draw_terrain_levels[m][l];
            std::vector<std::vector<std::size_t>> coarse(fine.size());
            for (std::size_t t = 0; t < level.source.size(); ++t) coarse[level.source[t]].push_back(t * 3);
            for (std::size_t src = 0; src < fine.size(); ++src) {
                float worst = 0.0f;
                for (std::uint32_t at : fine[src]) {
                    float best = std::numeric_limits<float>::max();
                    for (std::size_t i : coarse[src])
                        best = std::min(best, triangle_distance(out.vertices[at].position,
                                                                out.vertices[level.indices[i]].position,
                                                                out.vertices[level.indices[i + 1]].position,
                                                                out.vertices[level.indices[i + 2]].position));
                    worst = std::max(worst, best);
                }
                INFO("mesh ", m, " level ", l + 1, " triangle ", src);
                CHECK(worst <= z.draw_terrain_error[m][src][l] + tolerance + 1e-3f);
            }
        }
    }
}

// Indices in range, no triangle degenerate or turned over, sources in order, the parts as level 0's.
void check_levels(const Zone& z) {
    REQUIRE(z.draw_terrain_levels.size() == z.terrain.size());
    REQUIRE(z.draw_terrain_error.size() == z.terrain.size());
    for (std::size_t m = 0; m < z.terrain.size(); ++m) {
        const Mesh& out = z.draw_terrain[m];
        CHECK(z.draw_terrain_error[m].size() == z.terrain[m].indices.size() / 3);
        for (const Zone::GroundLevel& level : z.draw_terrain_levels[m]) {
            REQUIRE(level.indices.size() == level.source.size() * 3);
            REQUIRE(level.parts.size() == out.parts.size());
            std::uint32_t next = 0;
            for (std::size_t p = 0; p < out.parts.size(); ++p) {
                CHECK(level.parts[p].first_index == next);
                CHECK(level.parts[p].material == out.parts[p].material);
                CHECK(level.parts[p].solid == out.parts[p].solid);
                next += level.parts[p].index_count;
            }
            CHECK(next == level.indices.size());
            CHECK(std::is_sorted(level.source.begin(), level.source.end()));
            Mesh drawn;
            drawn.vertices = out.vertices;
            drawn.indices = level.indices;
            for (std::size_t t = 0; t < level.source.size(); ++t) {
                const std::uint32_t* at = &level.indices[t * 3];
                const std::uint32_t a = at[0], b = at[1], c = at[2];
                REQUIRE(std::max({a, b, c}) < out.vertices.size());
                CHECK((a != b && b != c && a != c));
                REQUIRE(level.source[t] < z.terrain[m].indices.size() / 3);
                CHECK(glm::dot(front(drawn, t * 3), front(z.terrain[m], level.source[t] * 3)) > 0.0f);
            }
        }
    }
}

} // namespace

TEST_CASE("visual floor and patch queries interpolate packed EQG heights but movement keeps the file heights") {
    Zone zone;
    auto& tile = zone.terrain.emplace_back();
    Mesh unused;
    // Enough triangles for both fine indices on the movement mesh. The first square crosses Z zero.
    heightfield(tile, unused, 12, 1.0f, [](float x, float) { return 0.5f * x - 0.22f; }, 12);
    tile.heightmap_terrain = true;
    const auto movement = game::CollisionMesh::build(zone);
    const auto visual = game::CollisionMesh::build_visual(zone);
    CHECK(std::isfinite(movement.triangle_light(0)));
    CHECK(std::isnan(visual.triangle_light(0)));
    for (float x : {0.25f, 0.75f}) {
        const glm::vec3 at(x, 0.4f, 2.0f);
        const auto floor = movement.floor_below(at, 0);
        const auto drawn = visual.visual_surface_below(at);
        const auto coarse = visual.ground_below(at);
        REQUIRE(floor);
        REQUIRE(drawn);
        REQUIRE(coarse);
        CHECK(*floor == doctest::Approx(0.5f * x - 0.22f));
        CHECK(*drawn == doctest::Approx(0.375f * x - 0.125f));
        CHECK(*coarse == doctest::Approx(*drawn));
    }
    std::uint32_t budget = 4096;
    int seen = 0;
    const auto check = [&](const game::CollisionTriangle& t) {
        for (const auto& p : {t.v0, t.v1, t.v2})
            CHECK(p.z == (p.x == 0.0f ? -0.125f : 0.25f));
        ++seen;
        return true;
    };
    REQUIRE(visual.visual_surfaces({0.1f, 0.1f}, {0.9f, 0.9f}, check, budget));
    CHECK(seen == 2);
    tile.heightmap_terrain = false;
    const auto plain = game::CollisionMesh::build_visual(zone).visual_surface_below({0.25f, 0.4f, 2.0f});
    REQUIRE(plain);
    CHECK(*plain == doctest::Approx(-0.095f));
}

TEST_CASE("world geometry visual mesh matches default smoothed drawing while movement keeps original ground") {
    auto zone=hill_zone();
    const auto physics=game::CollisionMesh::build(zone);
    const auto stats=refine_ground(zone); // the same default options selected by ClientApp
    REQUIRE(stats.curved_edges>0);
    const auto visual=game::CollisionMesh::build_visual(zone);
    std::size_t changed=0,checked=0;
    for(const auto& mesh:zone.draw_terrain)
        for(std::size_t index=0;index+2<mesh.indices.size();index+=3) {
            const auto a=mesh.vertices[mesh.indices[index]].position;
            const auto b=mesh.vertices[mesh.indices[index+1]].position;
            const auto c=mesh.vertices[mesh.indices[index+2]].position;
            if(!(glm::cross(a-b,c-b).z>0))continue;
            const auto at=(a+b+c)/3.0f;
            const auto rendered=visual.visual_surface_below({at.x,at.y,at.z+10});
            REQUIRE(rendered);
            CHECK(*rendered==doctest::Approx(at.z).epsilon(.00001));
            const auto original=physics.floor_below({at.x,at.y,at.z+10},0);
            REQUIRE(original);
            if(std::abs(*original-*rendered)>.001f)++changed;
            ++checked;
        }
    CHECK(checked>stats.ground_triangles);
    CHECK(changed>0); // querying the original collision would visibly disagree with the uploaded smooth mesh
    zone.draw_terrain.clear();zone.draw_terrain_source.clear(); // geometry selection changes on zone rebuild
    const auto unsmoothed=game::CollisionMesh::build_visual(zone);
    const glm::vec3 query{53,67,100};
    REQUIRE(physics.floor_below(query,0));
    REQUIRE(unsmoothed.visual_surface_below(query));
    CHECK(*unsmoothed.visual_surface_below(query)==*physics.floor_below(query,0));
}

TEST_CASE("the released smoothed ground frees its storage and a late reader fails instead of using the coarse ground") {
    auto zone = hill_zone();
    REQUIRE(refine_ground(zone).curved_edges > 0);
    const auto rules = parse_zone_flora_rules("ground grass* 0 lawn\n");
    const ZoneFloraGrower grower(zone, rules, {}, {});
    REQUIRE_FALSE(grower.tiles().empty());
    const auto grow_every_tile = [&] {
        std::vector<FloraInstance> plants;
        for (std::size_t t = 0; t < grower.tiles().size(); ++t) grower.grow(t, plants);
        return plants.size();
    };
    const std::size_t before = grow_every_tile();
    REQUIRE(before > 0);

    release_drawn_ground(zone);
    CHECK(zone.draw_terrain.capacity() == 0);
    CHECK(zone.draw_terrain_source.capacity() == 0);
    CHECK(zone.draw_terrain_levels.capacity() == 0);
    CHECK(zone.draw_terrain_error.capacity() == 0);
    CHECK_THROWS_AS(game::CollisionMesh::build_visual(zone), std::logic_error);
    CHECK_THROWS_AS(ZoneFloraGrower(zone, rules, {}, {}), std::logic_error);
    // Movement's mesh never used it, and what was grown from it keeps its own copy.
    CHECK(game::CollisionMesh::build(zone).floor_below({53, 67, 100}, 0));
    CHECK(grow_every_tile() == before);

    REQUIRE(refine_ground(zone).curved_edges > 0);
    CHECK_NOTHROW(game::CollisionMesh::build_visual(zone));
}

TEST_CASE("releasing a ground that was never smoothed leaves the zone readable") {
    auto zone = hill_zone();
    release_drawn_ground(zone);
    CHECK_NOTHROW(game::CollisionMesh::build_visual(zone));
}

TEST_CASE("flat ground keeps its triangles and gets normals straight up") {
    Zone z;
    Mesh a, b;
    heightfield(a, b, 4, 20.0f, [](float, float) { return 5.0f; }, 99);
    for (auto& v : a.vertices) v.normal = glm::normalize(glm::vec3(0.3f, 0.0f, 1.0f)); // the file's, tilted
    z.terrain.push_back(a);
    const auto s = refine_ground(z);
    CHECK(s.ground_triangles == 32);
    CHECK(s.triangles == 32);
    CHECK(s.curved_edges == 0);
    CHECK(s.max_offset == 0.0f);
    REQUIRE(z.draw_terrain.size() == 1);
    CHECK(z.draw_terrain[0].indices.size() == a.indices.size());
    for (std::size_t i = 0; i < z.draw_terrain[0].indices.size(); ++i) {
        const auto& v = z.draw_terrain[0].vertices[z.draw_terrain[0].indices[i]];
        CHECK(v.normal.z == doctest::Approx(1.0f));
        CHECK(v.position.z == 5.0f);
    }
}

TEST_CASE("a hill is cut up and curved, within the offset, without cracks") {
    Zone z = hill_zone();
    GroundRefineOptions o;
    o.max_offset = 1.0f;
    const auto s = refine_ground(z, o);
    CHECK(s.ground_triangles == 128);
    CHECK(s.curved_edges > 100);
    CHECK(s.triangles > 3 * s.ground_triangles);
    CHECK(s.max_offset > 0.1f);
    CHECK(s.max_offset <= 1.0f + 1e-3f);
    check_closed(z, 0.0f, 160.0f);
    // Every drawn triangle faces the way its terrain triangle does, and maps back to it.
    const Mesh& in = z.terrain[0];
    const Mesh& out = z.draw_terrain[0];
    REQUIRE(z.draw_terrain_source[0].size() == out.indices.size() / 3);
    for (std::size_t t = 0; t < z.draw_terrain_source[0].size(); ++t) {
        const std::uint32_t src = z.draw_terrain_source[0][t];
        REQUIRE(src < in.indices.size() / 3);
        CHECK(glm::dot(front(out, t * 3), front(in, src * 3)) > 0.0f);
    }
    // Smaller offsets hold too.
    o.max_offset = 0.25f;
    CHECK(refine_ground(z, o).max_offset <= 0.25f + 1e-3f);
}

TEST_CASE("the smoothed ground meets across meshes and materials without cracks") {
    Zone z = hill_zone(3); // the squares left of x = 60 in one mesh, the rest in another
    REQUIRE(z.terrain.size() == 2);
    const auto s = refine_ground(z);
    CHECK(s.ground_triangles == 128);
    check_closed(z, 0.0f, 160.0f);
}

TEST_CASE("a crease stays sharp and straight") {
    // Two flat planes meeting at a right angle: floor and wall.
    Zone z;
    Mesh m;
    m.materials = {material("stone")};
    auto add = [&](glm::vec3 p, glm::vec3 n) {
        Vertex v;
        v.position = p;
        v.normal = n;
        m.vertices.push_back(v);
        return static_cast<std::uint32_t>(m.vertices.size() - 1);
    };
    const glm::vec3 up(0, 0, 1), side(-1, 0, 0);
    // The floor (x <= 0), clockwise from above; the wall (x = 0, rising), clockwise seen from -x.
    std::uint32_t f0 = add({-20, 0, 0}, up), f1 = add({0, 0, 0}, up), f2 = add({0, 20, 0}, up), f3 = add({-20, 20, 0}, up);
    std::uint32_t w0 = add({0, 0, 0}, side), w1 = add({0, 0, 20}, side), w2 = add({0, 20, 20}, side), w3 = add({0, 20, 0}, side);
    m.indices = {f0, f2, f1, f0, f3, f2, w0, w2, w1, w0, w3, w2};
    MeshPart part;
    part.index_count = 12;
    m.parts = {part};
    z.terrain.push_back(m);
    const auto s = refine_ground(z);
    CHECK(s.curved_edges == 0);
    CHECK(s.triangles == 4);
    CHECK(s.max_offset == 0.0f);
    for (std::size_t i = 0; i < 6; ++i)
        CHECK(z.draw_terrain[0].vertices[z.draw_terrain[0].indices[i]].normal.z == doctest::Approx(1.0f));
    for (std::size_t i = 6; i < 12; ++i)
        CHECK(z.draw_terrain[0].vertices[z.draw_terrain[0].indices[i]].normal.x == doctest::Approx(-1.0f));
}

TEST_CASE("only solid opaque classic ground is smoothed; its edge with the rest stays as it was") {
    // The hill, its middle squares a cut-out and a passable surface: those are drawn as loaded, and the ground
    // round them keeps its edges with them straight and uncut.
    Zone z = hill_zone();
    Mesh& m = z.terrain[0];
    m.materials.push_back(material("fence", BlendMode::Masked));
    const std::uint32_t whole = m.parts[0].index_count;
    // Squares 27..28 (row 3, x 3..4): triangles 54..57.
    MeshPart before = m.parts[0], cut = m.parts[0], water = m.parts[0], after = m.parts[0];
    before.index_count = 54 * 3;
    cut.first_index = 54 * 3;
    cut.index_count = 6;
    cut.material = 1;
    water.first_index = 56 * 3;
    water.index_count = 6;
    water.solid = false;
    after.first_index = 58 * 3;
    after.index_count = whole - after.first_index;
    m.parts = {before, cut, water, after};
    const auto s = refine_ground(z);
    CHECK(s.ground_triangles == 124);
    const Mesh& out = z.draw_terrain[0];
    REQUIRE(out.parts.size() == 4);
    CHECK(out.parts[1].index_count == 6);
    CHECK(out.parts[2].index_count == 6);
    CHECK_FALSE(out.parts[2].solid);
    // The file's own vertices, whatever their numbers in the drawn mesh.
    const auto as_loaded = [&](std::uint32_t drawn, std::uint32_t file) {
        REQUIRE(out.indices[drawn] < out.vertices.size());
        return std::memcmp(&out.vertices[out.indices[drawn]], &m.vertices[m.indices[file]], sizeof(Vertex)) == 0;
    };
    for (std::uint32_t i = 0; i < 6; ++i) {
        CHECK(as_loaded(out.parts[1].first_index + i, cut.first_index + i));
        CHECK(as_loaded(out.parts[2].first_index + i, water.first_index + i));
    }
    const auto& source = z.draw_terrain_source[0];
    CHECK(source[out.parts[1].first_index / 3] == 54);
    CHECK(source[out.parts[2].first_index / 3 + 1] == 57);
    check_closed(z, 0.0f, 160.0f);
}

TEST_CASE("zone cells are 128 units a side") {
    CHECK(zone_cell({0.0f, 127.99f, 5000.0f}) == ZoneCell{0, 0});
    CHECK(zone_cell({128.0f, -0.01f, 0.0f}) == ZoneCell{1, -1});
    CHECK(zone_cell({-128.0f, -128.01f, 0.0f}) == ZoneCell{-1, -2});
}

TEST_CASE("the coarse levels leave level 0 as it is without them") {
    Zone with = hill_zone(), without = hill_zone();
    GroundRefineOptions o;
    o.levels = false;
    const auto a = refine_ground(with);
    const auto b = refine_ground(without, o);
    CHECK(without.draw_terrain_levels.empty());
    CHECK(without.draw_terrain_error.empty());
    CHECK(b.coarse_triangles[0] == 0);
    CHECK(a.triangles == b.triangles);
    const Mesh &ma = with.draw_terrain[0], &mb = without.draw_terrain[0];
    CHECK(ma.indices == mb.indices);
    CHECK(with.draw_terrain_source == without.draw_terrain_source);
    REQUIRE(ma.vertices.size() == mb.vertices.size());
    CHECK(std::memcmp(ma.vertices.data(), mb.vertices.data(), ma.vertices.size() * sizeof(Vertex)) == 0);
}

TEST_CASE("neighbouring cells fit whatever levels they are drawn at") {
    for (const GroundRefineOptions& o : kCuts) {
        CAPTURE(o.tolerance);
        Zone z = hill_zone(3); // 160 units a side: four cells, two meshes
        refine_ground(z, o);
        // Every level of the four cells: all 9 pairs on every border.
        for (int combination = 0; combination < 81; ++combination) {
            CAPTURE(combination);
            check_closed(mixed_levels(z, [combination](const ZoneCell& cell) {
                int n = combination;
                for (int i = cell.x + 2 * cell.y; i > 0; --i) n /= 3;
                return n % 3;
            }), 0.0f, 160.0f);
        }
    }
}

TEST_CASE("every coarse level is closed within a cell, flat edges beside cut ones") {
    for (const GroundRefineOptions& o : kCuts) {
        CAPTURE(o.tolerance);
        Zone z = hump_zone();
        const auto s = refine_ground(z, o);
        CHECK(s.curved_edges > 0);
        for (int l = 0; l < 3; ++l) {
            CAPTURE(l);
            check_closed(mixed_levels(z, [l](const ZoneCell&) { return l; }), 0.0f, 120.0f);
        }
        // Within one cell no edge is locked: level 2 is the file's own triangles.
        CHECK(s.coarse_triangles[1] == s.ground_triangles);
        CHECK(s.coarse_triangles[0] > s.coarse_triangles[1]);
        CHECK(s.coarse_triangles[0] < s.triangles);
        check_levels(z);
    }
}

TEST_CASE("the coarse levels keep the triangles' sides and parts and hold their error") {
    for (const GroundRefineOptions& o : kCuts) {
        CAPTURE(o.tolerance);
        for (Zone z : {hill_zone(), hill_zone(3), hump_zone()}) {
            const auto s = refine_ground(z, o);
            CHECK(s.coarse_triangles[0] >= s.coarse_triangles[1]);
            CHECK(s.coarse_triangles[1] >= s.ground_triangles);
            check_levels(z);
            check_error_bound(z, o.tolerance);
        }
    }
}

// The terrain triangle of mesh 0 with these corners' x and y, in index order.
std::size_t terrain_triangle(const Zone& z, const glm::vec2& a, const glm::vec2& b, const glm::vec2& c) {
    const Mesh& mesh = z.terrain[0];
    for (std::size_t t = 0; t < mesh.indices.size() / 3; ++t) {
        auto p = [&](std::size_t k) { return glm::vec2(mesh.vertices[mesh.indices[t * 3 + k]].position); };
        if (p(0) == a && p(1) == b && p(2) == c) return t;
    }
    FAIL("no such triangle");
    return 0;
}

TEST_CASE("the error holds where a formula over edges and bulge fell short") {
    // An acute corner of a level 1 grid on the hill's top.
    Zone z = hill_zone();
    GroundRefineOptions o = cut_options(4.0f, 0.03f);
    refine_ground(z, o);
    float worst = 0.0f;
    for (float x : {60.0f, 80.0f})
        for (float y : {60.0f, 80.0f}) {
            for (const std::size_t t : {terrain_triangle(z, {x, y}, {x + 20, y + 20}, {x + 20, y}),
                                        terrain_triangle(z, {x, y}, {x, y + 20}, {x + 20, y + 20})})
                worst = std::max(worst, z.draw_terrain_error[0][t][0]);
        }
    CHECK(worst > 0.1f);
    // All three edges between cells: level 2 keeps their points, and its fan still cuts through the curved inside.
    for (float max_offset : {1.0f, 4.0f}) {
        CAPTURE(max_offset);
        o = cut_options(max_offset, 0.05f);
        refine_ground(z, o);
        const std::size_t t = terrain_triangle(z, {120, 120}, {140, 140}, {140, 120});
        const auto& level = z.draw_terrain_levels[0][1];
        CHECK(std::count(level.source.begin(), level.source.end(), static_cast<std::uint32_t>(t)) > 1);
        CHECK(z.draw_terrain_error[0][t][1] > 0.05f);
    }
}

TEST_CASE("thin triangles do not overstate the error") {
    // Three rows of squares 20 long and 0.02 wide, turned and far from the origin: float arithmetic put level 2
    // 1.03 units off here.
    constexpr float kWide = 0.0201801211f, kTurn = 0.727326453f, kAt = 1149.41492f;
    Zone z;
    Mesh m, unused;
    heightfield(m, unused, 4, 20.0f, [](float, float) { return 0.0f; }, 99);
    for (auto& v : m.vertices) {
        const float x = v.position.x, y = v.position.y / 20.0f * kWide, dx = x - 40.0f;
        v.position = {kAt + x * std::cos(kTurn) - y * std::sin(kTurn), kAt + x * std::sin(kTurn) + y * std::cos(kTurn),
                      60.0f * std::exp(-dx * dx / 4050.0f)};
    }
    m.indices.resize(3 * 4 * 6); // three of the four rows
    m.parts[0].index_count = static_cast<std::uint32_t>(m.indices.size());
    z.terrain.push_back(m);
    const auto s = refine_ground(z);
    CHECK(s.curved_edges > 0);
    // Level 2 is one flat triangle per source one, so no vertex lies farther from it than from its own flat point.
    for (const auto& error : z.draw_terrain_error[0]) CHECK(error[1] <= s.max_offset + 0.01f);
}

TEST_CASE("a triangle's cell is from the file's corners, not the welded ones") {
    // Columns at x = 40, 64, ...: the lower triangle of a square from 112 has its centroid on the border x = 128. The
    // squares left of 112, met first by the weld, hold their x = 112 corners a few bits lower.
    Zone z;
    Mesh m, unused;
    heightfield(m, unused, 8, 24.0f, [](float x, float y) {
        const float dx = x + 40.0f - 128.0f, dy = y - 96.0f;
        return 50.0f * std::exp(-(dx * dx + dy * dy) / (2.0f * 40.0f * 40.0f));
    }, 99);
    float low = 112.0f;
    for (int i = 0; i < 8; ++i) low = std::nextafter(low, 0.0f);
    for (std::size_t i = 0; i < m.vertices.size(); ++i) {
        const std::size_t column = (i / 4) % 8; // four vertices a square, row by row
        m.vertices[i].position.x += 40.0f;
        if (column == 2 && m.vertices[i].position.x == 112.0f) m.vertices[i].position.x = low;
    }
    z.terrain.push_back(m);
    const std::size_t t = terrain_triangle(z, {112, 72}, {136, 96}, {136, 72});
    REQUIRE(cell_of(z, 0, static_cast<std::uint32_t>(t)) == ZoneCell{1, 0});
    REQUIRE(zone_cell({low, 72, 0}, {136, 96, 0}, {136, 72, 0}) == ZoneCell{0, 0});
    refine_ground(z);
    auto open_edges = [](const Zone& drawn) {
        std::size_t n = 0;
        for (const auto& [edge, count] : drawn_edges(drawn)) {
            CHECK(count <= 2);
            if (count == 1) ++n;
        }
        return n;
    };
    const std::size_t at_level0 = open_edges(z);
    for (int fine : {0, 1}) {
        CAPTURE(fine); // which side of x = 128 is drawn at level 0, the other at level 2
        CHECK(open_edges(mixed_levels(z, [fine](const ZoneCell& cell) { return cell.x == fine ? 0 : 2; })) ==
              at_level0);
    }
}

TEST_CASE("meshes cut side by side come out as each does alone") {
    // Forty hills far apart, one mesh each: enough for several threads' turns.
    constexpr int kHills = 40;
    Zone all;
    for (int i = 0; i < kHills; ++i) {
        Zone one = hill_zone();
        for (auto& v : one.terrain[0].vertices) v.position.x += 1024.0f * static_cast<float>(i);
        all.terrain.push_back(one.terrain[0]);
    }
    const auto together = refine_ground(all);
    std::size_t triangles = 0, coarse = 0;
    for (std::size_t m = 0; m < all.terrain.size(); ++m) {
        CAPTURE(m);
        Zone alone;
        alone.terrain.push_back(all.terrain[m]);
        const auto s = refine_ground(alone);
        triangles += s.triangles;
        coarse += s.coarse_triangles[1];
        CHECK(all.draw_terrain[m].indices == alone.draw_terrain[0].indices);
        CHECK(all.draw_terrain_source[m] == alone.draw_terrain_source[0]);
        CHECK(all.draw_terrain_error[m] == alone.draw_terrain_error[0]);
        for (std::size_t l = 0; l < Zone::kCoarseGround; ++l)
            CHECK(all.draw_terrain_levels[m][l].indices == alone.draw_terrain_levels[0][l].indices);
    }
    CHECK(together.triangles == triangles);
    CHECK(together.coarse_triangles[1] == coarse);
}

TEST_CASE("the smoothed ground does not depend on the number of threads") {
    // Enough faces and corners for several turns: a wide rolling ground in two meshes.
    Zone one;
    Mesh a, b;
    b.materials = {material("dirt")};
    const auto rolling = [](float x, float y) { return 25.0f * std::sin(x / 70.0f) * std::cos(y / 90.0f); };
    heightfield(a, b, 80, 20.0f, rolling, 37);
    one.terrain = {a, b};
    Zone four = one;
    const auto s1 = refine_ground(one, {.threads = 1}), s4 = refine_ground(four, {.threads = 4});
    CHECK(s1.triangles > s1.ground_triangles);
    CHECK(s1.curved_edges > 0);
    CHECK(s1.curved_edges == s4.curved_edges);
    CHECK(s1.triangles == s4.triangles);
    CHECK(s1.coarse_triangles == s4.coarse_triangles);
    for (std::size_t m = 0; m < one.terrain.size(); ++m) {
        CAPTURE(m);
        const auto &va = one.draw_terrain[m].vertices, &vb = four.draw_terrain[m].vertices;
        REQUIRE(va.size() == vb.size());
        CHECK(std::memcmp(va.data(), vb.data(), va.size() * sizeof(Vertex)) == 0);
        CHECK(one.draw_terrain[m].indices == four.draw_terrain[m].indices);
        CHECK(one.draw_terrain_error[m] == four.draw_terrain_error[m]);
        for (std::size_t l = 0; l < Zone::kCoarseGround; ++l)
            CHECK(one.draw_terrain_levels[m][l].indices == four.draw_terrain_levels[m][l].indices);
    }
}

TEST_CASE("the smoothed ground holds each corner once and no vertex that nothing uses") {
    Zone z = hill_zone();
    // A cut-out beside the ground, and a vertex of the file's that no triangle uses.
    Mesh& m = z.terrain[0];
    const auto first = static_cast<std::uint32_t>(m.vertices.size());
    for (const glm::vec3 p : {glm::vec3(0, 0, 90), glm::vec3(20, 0, 90), glm::vec3(0, 20, 90), glm::vec3(0, 0, 500)}) {
        Vertex v;
        v.position = p;
        m.vertices.push_back(v);
    }
    MeshPart leaf;
    leaf.material = static_cast<std::uint32_t>(m.materials.size());
    leaf.first_index = static_cast<std::uint32_t>(m.indices.size());
    leaf.index_count = 6;
    m.materials.push_back(material("leaf", BlendMode::Masked));
    m.parts.push_back(leaf);
    // Twice the same triangle: its corners are taken over once.
    m.indices.insert(m.indices.end(), {first, first + 1, first + 2, first, first + 1, first + 2});
    refine_ground(z);

    const Mesh& out = z.draw_terrain[0];
    std::vector<bool> used(out.vertices.size());
    for (const std::uint32_t i : out.indices) {
        REQUIRE(i < out.vertices.size());
        used[i] = true;
    }
    CHECK(std::ranges::count(used, false) == 0);
    std::map<std::string, int> alike;
    for (const Vertex& v : out.vertices) ++alike[std::string(reinterpret_cast<const char*>(&v), sizeof v)];
    CHECK(alike.size() == out.vertices.size());
    // The cut-out keeps the file's corners.
    for (std::size_t k = 0; k < 6; ++k) {
        const std::size_t at = out.parts.back().first_index + k;
        CHECK(out.vertices[out.indices[at]].position == m.vertices[first + k % 3].position);
        CHECK(z.draw_terrain_levels[0][1].indices[z.draw_terrain_levels[0][1].parts.back().first_index + k] ==
              out.indices[at]);
    }
}

// How many segments each side of the terrain's squares along x has at `level` of mesh 0, by its place: the squares are
// told by the UVs, which stay linear over a triangle.
std::map<std::pair<int, int>, std::size_t> sides_along_x(const Zone& z, std::size_t level) {
    const Mesh& mesh = z.draw_terrain[0];
    const auto& indices = level == 0 ? mesh.indices : z.draw_terrain_levels[0][level - 1].indices;
    std::map<std::pair<int, int>, std::set<std::uint32_t>> inside;
    std::map<std::pair<int, int>, std::size_t> out;
    constexpr float kNear = 1e-4f;
    for (const std::uint32_t i : indices) {
        const glm::vec2 uv = mesh.vertices[i].uv;
        const float row = std::round(uv.y), column = std::floor(uv.x + kNear);
        if (std::abs(uv.y - row) > kNear) continue;
        const std::pair at(static_cast<int>(column), static_cast<int>(row));
        auto& points = inside[at];
        if (uv.x - column > kNear) points.insert(static_cast<std::uint32_t>(std::lround((uv.x - column) * 1000.0f)));
        out[at] = points.size() + 1;
    }
    return out;
}

TEST_CASE("a side is cut into the counts between the powers of two too, and half as many at level 1") {
    std::set<std::size_t> seen;
    for (const GroundRefineOptions& o : kCuts) {
        CAPTURE(o.tolerance);
        Zone z = hump_zone();
        refine_ground(z, o);
        const auto fine = sides_along_x(z, 0), half = sides_along_x(z, 1), flat = sides_along_x(z, 2);
        for (const auto& [at, segments] : fine) {
            CAPTURE(at.first);
            CAPTURE(at.second);
            seen.insert(segments);
            CHECK(half.at(at) == (segments + 1) / 2); // the hump lies in one cell
            CHECK(flat.at(at) == 1);
        }
    }
    CHECK(seen.contains(3));
    for (const std::size_t segments : seen)
        CHECK(std::ranges::count(std::vector<std::size_t>{1, 2, 3, 4, 6, 8}, segments) == 1);
}

TEST_CASE("a triangle with two segments on every side is drawn as four, without a point inside") {
    std::size_t found = 0;
    for (const GroundRefineOptions& o : kCuts) {
        Zone z = hill_zone();
        refine_ground(z, o);
        const Mesh& out = z.draw_terrain[0];
        const auto& source = z.draw_terrain_source[0];
        for (std::size_t t = 0; t < source.size();) {
            std::size_t end = t;
            std::set<std::uint32_t> points;
            for (; end < source.size() && source[end] == source[t]; ++end)
                points.insert(out.indices.begin() + static_cast<std::ptrdiff_t>(end * 3),
                              out.indices.begin() + static_cast<std::ptrdiff_t>(end * 3 + 3));
            if (points.size() == 6 && end - t == 4) ++found;
            t = end;
        }
    }
    CHECK(found > 0);
}

// How far the drawn ground lies off its curve, over each terrain triangle that is cut: the largest distance from the
// points of a much finer cut of the same ground to the drawn triangles. Sorted.
std::vector<float> distances_to_curve(const Zone& zone, const GroundRefineOptions& options, float fine_tolerance) {
    Zone drawn, curve;
    drawn.terrain = curve.terrain = zone.terrain;
    refine_ground(drawn, options);
    GroundRefineOptions fine = options;
    fine.tolerance = fine_tolerance;
    fine.max_segments = 64;
    fine.levels = false;
    refine_ground(curve, fine);
    std::vector<float> out;
    for (std::size_t m = 0; m < drawn.draw_terrain.size(); ++m) {
        const Mesh &a = drawn.draw_terrain[m], &b = curve.draw_terrain[m];
        const auto &from_a = drawn.draw_terrain_source[m], &from_b = curve.draw_terrain_source[m];
        // Both hold the terrain's triangles in the same order, each one's cuts together.
        for (std::size_t ta = 0, tb = 0; ta < from_a.size();) {
            std::size_t end_a = ta, end_b = tb;
            while (end_a < from_a.size() && from_a[end_a] == from_a[ta]) ++end_a;
            while (end_b < from_b.size() && from_b[end_b] == from_a[ta]) ++end_b;
            REQUIRE(end_b > tb);
            std::vector<std::uint32_t> points(b.indices.begin() + static_cast<std::ptrdiff_t>(tb * 3),
                                              b.indices.begin() + static_cast<std::ptrdiff_t>(end_b * 3));
            std::ranges::sort(points);
            points.erase(std::unique(points.begin(), points.end()), points.end());
            float worst = 0.0f;
            for (const std::uint32_t i : points) {
                float nearest = std::numeric_limits<float>::max();
                for (std::size_t t = ta; t < end_a && nearest > worst; ++t)
                    nearest = std::min(nearest, triangle_distance(b.vertices[i].position,
                                                                  a.vertices[a.indices[t * 3]].position,
                                                                  a.vertices[a.indices[t * 3 + 1]].position,
                                                                  a.vertices[a.indices[t * 3 + 2]].position));
                worst = std::max(worst, nearest);
            }
            if (end_a - ta > 1) out.push_back(worst);
            ta = end_a;
            tb = end_b;
        }
    }
    std::ranges::sort(out);
    return out;
}

// docs/graphics.md, "Smoothed ground: curved edges".
constexpr float kMostOffCurve = 0.25f;

TEST_CASE("the smoothed ground stays near its curve") {
    for (const Zone& z : {hill_zone(), hump_zone()}) {
        const auto off = distances_to_curve(z, {}, 0.002f);
        REQUIRE(off.size() > 30);
        MESSAGE("off the curve: median ", off[off.size() / 2], ", worst ", off.back(), " units");
        CHECK(off.back() <= kMostOffCurve);
        CHECK(off[off.size() / 2] <= 0.15f);
    }
    // With many segments a side the stitching must not tie an edge to one inner point.
    const auto fine = distances_to_curve(hill_zone(), cut_options(4.0f, 0.03f), 0.002f);
    MESSAGE("off the curve with up to 8 segments a side: worst ", fine.back(), " units");
    CHECK(fine.back() <= 0.15f);
}

// Drawn triangles at any level that face away from the terrain triangle they were cut from. Not those of a terrain
// triangle without an area: it faces no way and is drawn as it is.
std::size_t turned_over(const Zone& z) {
    std::size_t turned = 0;
    for (std::size_t m = 0; m < z.draw_terrain.size(); ++m) {
        Mesh drawn;
        drawn.vertices = z.draw_terrain[m].vertices;
        const auto count = [&](const std::vector<std::uint32_t>& indices, const std::vector<std::uint32_t>& source) {
            drawn.indices = indices;
            for (std::size_t t = 0; t < source.size(); ++t) {
                const glm::vec3 flat = front(z.terrain[m], source[t] * 3);
                if (glm::length(flat) > 1e-4f && !(glm::dot(front(drawn, t * 3), flat) > 0.0f)) ++turned;
            }
        };
        count(z.draw_terrain[m].indices, z.draw_terrain_source[m]);
        for (const Zone::GroundLevel& level : z.draw_terrain_levels[m]) count(level.indices, level.source);
    }
    return turned;
}

TEST_CASE("no triangle is turned over, thin ones included") {
    for (const GroundRefineOptions& o : kCuts) {
        CAPTURE(o.tolerance);
        for (const float wide : {20.0f, 2.0f, 0.2f}) {
            CAPTURE(wide);
            // The hill's middle row, drawn out to squares 20 long and `wide` wide.
            Zone z;
            Mesh m, unused;
            heightfield(m, unused, 8, 20.0f, [](float x, float) { return hill(x, 80.0f); }, 99);
            for (auto& v : m.vertices) v.position.y *= wide / 20.0f;
            z.terrain.push_back(m);
            const auto s = refine_ground(z, o);
            CHECK(s.triangles > s.ground_triangles);
            CHECK(turned_over(z) == 0);
        }
        for (Zone z : {hill_zone(), hump_zone()}) {
            refine_ground(z, o);
            CHECK(turned_over(z) == 0);
        }
    }
}

TEST_CASE("the land round a zone is the same with smoothed ground and without") {
    Zone flat;
    Mesh ground, unused;
    // Gentle hills over more level ground than the land needs.
    const auto rolling = [](float x, float y) { return 12.0f * std::sin(x / 60.0f) * std::cos(y / 70.0f); };
    heightfield(ground, unused, 40, 20.0f, rolling, 99);
    flat.terrain.push_back(ground);
    flat.bounds_min = {0.0f, 0.0f, -12.0f};
    flat.bounds_max = {800.0f, 800.0f, 12.0f};
    Zone smooth = flat;
    REQUIRE(refine_ground(smooth).curved_edges > 0);
    const auto a = render::ZoneRenderer::prepare(flat, {}, 8), b = render::ZoneRenderer::prepare(smooth, {}, 8);
    REQUIRE(a);
    REQUIRE(b);
    const auto land = render::ZoneRenderer::prepared_land(*a), again = render::ZoneRenderer::prepared_land(*b);
    REQUIRE(land.build);
    REQUIRE(again.build);
    CHECK(land.triangles > 0);
    CHECK(land.triangles == again.triangles);
    CHECK(land.build->field.zmin == again.build->field.zmin);
    CHECK(land.build->field.zmax == again.build->field.zmax);
    CHECK(land.build->field.edge == again.build->field.edge);
    CHECK(land.build->field.land.ground == again.build->field.land.ground);
    CHECK(land.build->field.land.relief == again.build->field.land.relief);
    CHECK(land.build->ground.density == again.build->ground.density);
    CHECK(land.build->ground.color == again.build->ground.color);
}

TEST_CASE("EQG meshes and zones without ground are left alone") {
    Zone z = hill_zone();
    refine_ground(z);
    z.terrain[0].front_ccw = true;
    const auto s = refine_ground(z);
    CHECK(s.ground_triangles == 0);
    CHECK(z.draw_terrain.empty());
    CHECK(z.draw_terrain_source.empty());
    CHECK(z.draw_terrain_levels.empty());
    CHECK(z.draw_terrain_error.empty());
}

TEST_CASE("qeytoqrg's smoothed ground has no cracks" * doctest::skip(!hailstone::test::game_dir())) {
    Zone z = load_classic_zone(*hailstone::test::game_dir(), "qeytoqrg");
    const auto s = refine_ground(z);
    MESSAGE("qeytoqrg: ", s.ground_triangles, " ground triangles drawn as ", s.triangles, ", ", s.curved_edges,
            " curved edges, at most ", s.max_offset, " units off");
    CHECK(s.ground_triangles > 1000);
    CHECK(s.triangles > s.ground_triangles);
    CHECK(s.max_offset <= 1.0f + 1e-3f);
    // Every edge the refinement made inside a triangle is shared; the cracks would be curved edges used once.
    std::size_t once = 0, total = 0;
    for (const auto& [edge, count] : drawn_edges(z)) {
        ++total;
        if (count == 1) ++once;
    }
    // The terrain's own open edges (its border, seams with cut-outs and walls) stay, as in the file.
    Zone flat = load_classic_zone(*hailstone::test::game_dir(), "qeytoqrg");
    flat.draw_terrain = flat.terrain;
    std::size_t flat_once = 0;
    for (const auto& [edge, count] : drawn_edges(flat))
        if (count == 1) ++flat_once;
    MESSAGE("edges used once: ", once, " of ", total, " (", flat_once, " in the file)");
    CHECK(once <= flat_once);
}

TEST_CASE("round trunks curves bark between facets and keeps both ends of the trunk fixed") {
    Zone z;
    auto& m = z.terrain.emplace_back();
    m.materials = {material("KBark")};
    for (int i = 0; i < 6; ++i) {
        const float angle = glm::radians(60.0f * static_cast<float>(i));
        for (float h : {0.f, 10.f}) {
            Vertex v;
            v.normal = {std::cos(angle), std::sin(angle), 0};
            v.position = 4.0f * v.normal + glm::vec3(0, 0, h);
            m.vertices.push_back(v);
        }
    }
    for (std::uint32_t a = 0; a < 12; a += 2) {
        const auto b = (a + 2) % 12;
        m.indices.insert(m.indices.end(), {a, a + 1, b, b, a + 1, b + 1});
    }
    m.parts.emplace_back().index_count = 36;
    bool rounded = false;
    SUBCASE("wooden walls keep their sharp corners") { m.materials[0] = material("wood"); }
    SUBCASE("animated bark stays flat") { m.materials[0].frames.push_back("bark2.bmp"); }
    SUBCASE("single frame bark") { rounded = true; }
    CHECK(refine_ground(z).triangles == 12);
    const auto before = drawn_edges(z);
    const auto stats = refine_ground(z, {.round_trunks = true});
    if (!rounded) {
        CHECK(stats.triangles == 12);
        return;
    }
    CHECK(stats.curved_edges == 6);
    CHECK(stats.max_offset > 0.1f);
    CHECK(stats.max_offset <= 1.f);
    CHECK(m.vertices.size() == 12);
    const auto after = drawn_edges(z);
    for (const auto& [edge, count] : before)
        if (count == 1) CHECK(after.contains(edge));
    for (const auto& [edge, count] : after)
        if (count == 1) CHECK(before.contains(edge));
}

TEST_CASE("wall bevels share their seam across meshes and leave collision and the outer boundary intact") {
    Zone z;
    const glm::vec3 a(0, 0, 0), b(0, 0, 10);
    auto wall = [&](glm::vec3 p, glm::vec3 q, glm::vec3 r, glm::vec3 normal) {
        Mesh& m = z.terrain.emplace_back();
        m.materials = {material("stone")};
        for (const auto& pos : {p, q, r}) {
            Vertex v;
            v.position = pos;
            v.normal = normal;
            v.uv = {pos.x + pos.y, pos.z};
            m.vertices.push_back(v);
        }
        m.indices = {0, 1, 2};
        m.parts.emplace_back().index_count = 3;
    };
    wall(a, b, {-10, 0, 0}, {0, 1, 0});
    wall(b, a, {0, -10, 0}, {1, 0, 0});
    GroundRefineOptions options;
    options.wall_bevels = true;
    SUBCASE("concave corner") {
        for (auto& m : z.terrain) {
            std::swap(m.indices[0], m.indices[1]);
            for (auto& v : m.vertices) v.normal = -v.normal;
        }
        CHECK(refine_ground(z, options).beveled_edges == 0);
    }
    SUBCASE("thin wall, masked wall or third incident face") {
        SUBCASE("thin") { z.terrain[1].vertices[2].position.y = -0.5f; }
        SUBCASE("masked") { z.terrain[1].materials[0].blend = BlendMode::Masked; }
        SUBCASE("non-manifold") { wall(a, b, {-3, 0, 0}, {0, 1, 0}); }
        CHECK(refine_ground(z, options).beveled_edges == 0);
    }
    SUBCASE("a narrow post gets the same smaller inset on both faces") {
        z.terrain[1].vertices[2].position.y = -1.f;
        const auto stats = refine_ground(z, options);
        REQUIRE(stats.beveled_edges == 1);
        CHECK(stats.max_offset == doctest::Approx(0.0325).epsilon(0.0001));
        std::size_t boundary = 0;
        for (const auto& [edge, count] : drawn_edges(z))
            if (count == 1) ++boundary;
        CHECK(boundary == 4);
    }
    SUBCASE("convex corner") {
        CHECK(refine_ground(z).triangles == 2);
        const auto original = drawn_edges(z);
        const auto stats = refine_ground(z, options);
        REQUIRE(stats.beveled_edges == 1);
        CHECK(stats.triangles == 14);
        CHECK(stats.max_offset == doctest::Approx(0.065).epsilon(0.0001));
        // The movement ray still meets the original plane, even inside the beveled strip.
        const auto hit = game::CollisionMesh::build(z).first_hit({-0.06f, 1, 5}, {-0.06f, -1, 5}, true);
        REQUIRE(hit);
        CHECK(hit->t == doctest::Approx(0.5f));
        const auto drawn = drawn_edges(z);
        for (const auto& [edge, count] : drawn) {
            REQUIRE(count <= 2);
            if (count == 1) REQUIRE(original.contains(edge));
        }
        for (const auto& [edge, count] : original)
            if (count == 1) REQUIRE(drawn.contains(edge));
        for (std::size_t j = 0; j < 2; ++j) {
            const auto& m = z.draw_terrain[j];
            CHECK(z.terrain[j].vertices.size() == 3);
            CHECK(z.terrain[j].indices.size() == 3);
            REQUIRE(m.parts[0].index_count == 21);
            CHECK(z.draw_terrain_source[j] == std::vector<std::uint32_t>(7, 0));
            for (std::size_t i = 0; i < m.indices.size(); i += 3)
                CHECK(glm::dot(front(m, i), z.terrain[j].vertices[0].normal) > 0.0f);
            for (const auto& v : m.vertices) {
                CHECK(v.uv.y == doctest::Approx(v.position.z));
                CHECK(glm::length(v.normal) == doctest::Approx(1.0f));
            }
        }
        CHECK(refine_ground(z).triangles == 2);
        CHECK(drawn_edges(z) == original);
    }
}

TEST_CASE("North Qeynos wall bevels preserve mesh boundaries" * doctest::skip(!hailstone::test::game_dir())) {
    if (!test::game_file("qeynos2.s3d")) return;
    Zone z = load_classic_zone(*test::game_dir(), "qeynos2");
    const auto base = refine_ground(z);
    const auto original = drawn_edges(z);
    const auto revised = refine_ground(z, {.wall_bevels = true});
    REQUIRE(revised.beveled_edges > 0);
    CHECK(revised.triangles == base.triangles + 12 * revised.beveled_edges);
    const auto beveled = drawn_edges(z);
    std::size_t gaps = 0;
    for (const auto& [edge, count] : beveled)
        if (count == 1 && !original.contains(edge)) ++gaps;
    CHECK(gaps == 0);
}

TEST_CASE("Greater Faydark trunk curves and post bevels keep the existing mesh boundaries" *
          doctest::skip(!hailstone::test::game_dir())) {
    if (!test::game_file("gfaydark.s3d")) return;
    Zone z = load_classic_zone(*test::game_dir(), "gfaydark");
    const auto base = refine_ground(z);
    auto original = drawn_edges(z);
    std::erase_if(original, [](const auto& entry) { return entry.second != 1; });
    const auto revised = refine_ground(z, {.wall_bevels = true, .round_trunks = true});
    CHECK(revised.beveled_edges > 0);
    CHECK(revised.curved_edges > base.curved_edges);
    CHECK(revised.max_offset <= 1.001f);
    auto updated = drawn_edges(z);
    std::erase_if(updated, [](const auto& entry) { return entry.second != 1; });
    CHECK((updated == original));
}

TEST_CASE("qeytoqrg's smoothed ground has no cracks between levels" * doctest::skip(!hailstone::test::game_dir())) {
    Zone z = load_classic_zone(*hailstone::test::game_dir(), "qeytoqrg");
    const auto s = refine_ground(z);
    MESSAGE("qeytoqrg levels: ", s.triangles, ", ", s.coarse_triangles[0], ", ", s.coarse_triangles[1]);
    CHECK(s.coarse_triangles[0] < s.triangles);
    CHECK(s.coarse_triangles[1] < s.coarse_triangles[0]);
    auto once = [](const Zone& drawn) {
        std::size_t n = 0;
        for (const auto& [edge, count] : drawn_edges(drawn))
            if (count == 1) ++n;
        return n;
    };
    Zone flat = load_classic_zone(*hailstone::test::game_dir(), "qeytoqrg");
    flat.draw_terrain = flat.terrain;
    const std::size_t flat_once = once(flat);
    for (std::uint32_t seed : {1u, 2u, 3u}) {
        const auto mixed = mixed_levels(z, [seed](const ZoneCell& cell) {
            const std::uint32_t h = (static_cast<std::uint32_t>(cell.x) * 73856093u) ^
                                    (static_cast<std::uint32_t>(cell.y) * 19349663u) ^ (seed * 83492791u);
            return static_cast<int>(h % 3u);
        });
        CHECK(once(mixed) <= flat_once);
    }
}

TEST_CASE("large zones' smoothed ground stays near its curve" * doctest::skip(!hailstone::test::game_dir())) {
    // Every so many meshes only: the much finer cut to measure against takes many times the memory.
    constexpr std::size_t kOneIn = 100;
    for (const std::string name : {"jaggedpine", "umbral"}) {
        CAPTURE(name);
        if (!hailstone::test::game_file(name + ".s3d")) continue;
        const Zone whole = load_classic_zone(*hailstone::test::game_dir(), name);
        Zone some;
        for (std::size_t m = 0; m < whole.terrain.size(); m += kOneIn) some.terrain.push_back(whole.terrain[m]);
        const auto off = distances_to_curve(some, {}, 0.005f);
        REQUIRE(off.size() > 100);
        const auto at = [&](double share) {
            return off[static_cast<std::size_t>(share * static_cast<double>(off.size() - 1))];
        };
        MESSAGE(name, ": ", off.size(), " cut triangles, off the curve by ", at(0.5), " (half), ", at(0.9), " (90 %), ",
                at(0.99), " (99 %), ", off.back(), " (all)");
        CHECK(off.back() <= kMostOffCurve);
    }
}

TEST_CASE("large zones' smoothed ground has no cracks at any level" * doctest::skip(!hailstone::test::game_dir())) {
    using Point = std::array<std::int32_t, 3>;
    using Edges = std::vector<std::pair<Point, Point>>;
    // Every triangle's edges, by their ends on the weld's grid of 1/128 unit, sorted.
    const auto all_edges = [](const std::vector<Mesh>& meshes) {
        Edges edges;
        const auto point = [](const glm::vec3& p) {
            const auto on_grid = [](float v) {
                return static_cast<std::int32_t>(std::lround(static_cast<double>(v) * 128.0));
            };
            return Point{on_grid(p.x), on_grid(p.y), on_grid(p.z)};
        };
        for (const Mesh& m : meshes)
            for (std::size_t i = 0; i + 3 <= m.indices.size(); i += 3)
                for (std::size_t k = 0; k < 3; ++k) {
                    const Point a = point(m.vertices[m.indices[i + k]].position),
                                b = point(m.vertices[m.indices[i + (k + 1) % 3]].position);
                    if (a != b) edges.push_back(std::minmax(a, b));
                }
        std::ranges::sort(edges);
        return edges;
    };
    // The edges that one triangle uses. Not those more than two triangles share in the file: where something stands on
    // an edge between two ground triangles, the ground curves away together and leaves the other's straight edge alone.
    const auto open_edges = [](const Edges& edges, const Edges& file) {
        std::size_t once = 0;
        for (std::size_t i = 0, last; i < edges.size(); i = last) {
            last = i + 1;
            while (last < edges.size() && edges[last] == edges[i]) ++last;
            if (last - i == 1 && std::ranges::equal_range(file, edges[i]).size() <= 2) ++once;
        }
        return once;
    };
    for (const std::string name : {"jaggedpine", "umbral"}) {
        CAPTURE(name);
        if (!hailstone::test::game_file(name + ".s3d")) continue;
        Zone z = load_classic_zone(*hailstone::test::game_dir(), name);
        const auto s = refine_ground(z);
        const Edges file = all_edges(z.terrain);
        const std::size_t in_file = open_edges(file, file), at_level0 = open_edges(all_edges(z.draw_terrain), file);
        const std::size_t mixed = open_edges(all_edges(mixed_levels(z, [](const ZoneCell& cell) {
            return static_cast<int>((static_cast<std::uint32_t>(cell.x) * 73856093u ^
                                     static_cast<std::uint32_t>(cell.y) * 19349663u) % 3u);
        }).draw_terrain), file);
        const std::size_t turned = turned_over(z);
        MESSAGE(name, ": ", s.ground_triangles, " ground triangles drawn as ", s.triangles, ", ", s.coarse_triangles[0],
                " and ", s.coarse_triangles[1], "; edges used once ", in_file, " in the file, ", at_level0,
                " drawn, ", mixed, " with mixed levels; ", turned, " triangles turned over");
        CHECK(at_level0 <= in_file);
        CHECK(mixed <= in_file);
        // A very thin triangle's curve can swing past its own edge, whatever the cut.
        CHECK(turned * 1000 <= s.triangles + s.coarse_triangles[0] + s.coarse_triangles[1]);
    }
}
