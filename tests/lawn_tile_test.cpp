// A grown lawn tile's bounds (render/lawn_tile.h) and skipping tiles wholly outside the view
// (render/flora_selection.cpp): the same grass is drawn whether the skip is off or on.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/eqg.h"
#include "assets/flora.h"
#include "assets/model.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/game_dir.h"
#include "game_files.h"
#include "render/culling.h"
#include "render/flora_rules.h"
#include "render/flora_selection.h"
#include "render/lawn_tile.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kHalfSpan = 360.0f; // terrain [-360, 360]: six tiles of 128 each way
constexpr int kCells = 6;
constexpr float kCell = 2.0f * kHalfSpan / static_cast<float>(kCells);
constexpr int kCameraCount = 200;
constexpr float kFovNarrow = 63.0f, kFovWide = 119.0f;
constexpr float kAspectWide = 1.78f, kAspectNarrow = 0.6f;

eqg::FloraDefinition definition(const std::string& name, float size) {
    eqg::FloraDefinition d;
    d.name = name;
    d.texture = name + ".dds";
    d.min_width = d.max_width = size;
    d.min_height = d.max_height = size;
    return d;
}

struct Plane {
    float ax = 0.0f, ay = 0.0f;
    float z(float x, float y) const { return ax * x + ay * y; }
    float z(glm::vec2 p) const { return z(p.x, p.y); }
};

// A ground mesh of six 120-unit squares each way over [-360, 360]^2, textured grass and rising along `plane`.
Mesh lawn_ground(const Plane& plane) {
    Mesh m;
    m.name = "lawn_ground";
    const glm::vec3 normal = glm::normalize(glm::vec3(-plane.ax, -plane.ay, 1.0f));
    for (int iy = 0; iy <= kCells; ++iy)
        for (int ix = 0; ix <= kCells; ++ix) {
            Vertex v;
            const float x = -kHalfSpan + static_cast<float>(ix) * kCell;
            const float y = -kHalfSpan + static_cast<float>(iy) * kCell;
            v.position = {x, y, plane.z(x, y)};
            v.normal = normal;
            v.color = 0xff808080u;
            m.vertices.push_back(v);
        }
    const auto at = [](int ix, int iy) {
        return static_cast<std::uint32_t>(iy * (kCells + 1) + ix);
    };
    for (int iy = 0; iy < kCells; ++iy)
        for (int ix = 0; ix < kCells; ++ix) {
            const std::uint32_t a = at(ix, iy), b = at(ix + 1, iy), c = at(ix + 1, iy + 1), d = at(ix, iy + 1);
            m.indices.insert(m.indices.end(), {a, b, c, a, c, d});
        }
    Material mat;
    mat.frames = {"grass.bmp"};
    m.materials.push_back(mat);
    m.parts.push_back({0, static_cast<std::uint32_t>(m.indices.size()), 0, true});
    return m;
}

// A zone whose lawn grows tile by tile, with a flower kind for the pictured plants beside it.
Zone grass_zone(const Plane& plane, bool native_world) {
    Zone zone;
    zone.name = "lawn_tile";
    zone.native_world = native_world;
    zone.terrain.push_back(lawn_ground(plane));
    auto rules = parse_zone_flora_rules("ground grass* 0.5 flower lawn\n");
    auto grower = std::make_shared<const ZoneFloraGrower>(
        zone, rules, std::vector<eqg::FloraDefinition>{definition("flower", 2.0f)}, GroundTextures{});
    zone.flora = ZoneFlora{};
    zone.flora.definitions = grower->definitions();
    zone.flora.tile_size = kZoneFloraTile;
    for (const auto& corner : grower->tiles()) zone.flora.tiles.push_back({corner, 0, 0});
    zone.flora.grower = std::move(grower);
    return zone;
}

struct Camera {
    glm::vec3 eye;
    glm::mat4 view_proj;
};

Camera look_camera(const glm::vec3& eye, float yaw, float pitch, float fov_deg, float aspect) {
    const glm::vec3 dir{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    const glm::mat4 view = glm::lookAtRH(eye, eye + dir, glm::vec3(0.0f, 0.0f, 1.0f));
    const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(fov_deg), aspect, 0.1f, 12000.0f);
    return {eye, proj * view};
}

// A fixed series of cameras: round the zone, up and down, in the grass, under and high above it, on and just
// beside tile edges, and one whose neighbouring tile is just outside the side of the view.
std::vector<Camera> camera_series(const Plane& plane) {
    std::vector<Camera> cams;
    cams.reserve(kCameraCount);
    const auto fov_of = [](std::size_t i) { return i % 2 == 0 ? kFovNarrow : kFovWide; };
    const auto aspect_of = [](std::size_t i) { return i % 3 == 0 ? kAspectNarrow : kAspectWide; };
    const auto add = [&](const glm::vec3& eye, float yaw, float pitch, float fov, float aspect) {
        cams.push_back(look_camera(eye, yaw, pitch, fov, aspect));
    };
    const float edges[] = {-256.0f, -128.0f, 0.0f, 128.0f, 256.0f};
    for (int k = 0; k < 10; ++k) {
        const float x = edges[k % 5] + (k / 5 == 0 ? 0.0f : 0.25f);
        const float y = -300.0f + 60.0f * static_cast<float>(k);
        add({x, y, plane.z(x, y) + 2.0f}, 0.7f * static_cast<float>(k), k % 2 == 0 ? 0.0f : -0.5f, fov_of(k),
            aspect_of(k));
    }
    {
        // The tile [128, 256] x [256, 360] just outside the left side of a narrow view along +x: its feet are
        // outside the frustum, but the bounds of its patches near y 256 reach in.
        const float tan_half = std::tan(glm::radians(kFovNarrow) * 0.5f) * kAspectNarrow;
        const float y = 254.6f - tan_half * 254.4f;
        add({0.0f, y, plane.z(0.0f, y) + 1.0f}, 0.0f, 0.0f, kFovNarrow, kAspectNarrow);
    }
    for (int k = 0; k < 6; ++k) {
        const float x = -250.0f + 100.0f * static_cast<float>(k), y = 40.0f * static_cast<float>(k % 3) - 30.0f;
        add({x, y, plane.z(x, y) + 1.0f}, 1.1f * static_cast<float>(k), -0.6f + 0.25f * static_cast<float>(k),
            fov_of(k), aspect_of(k));
    }
    for (int k = 0; k < 6; ++k) {
        const float x = -280.0f + 90.0f * static_cast<float>(k), y = -160.0f + 60.0f * static_cast<float>(k);
        add({x, y, plane.z(x, y) - 5.0f}, 0.9f * static_cast<float>(k) + 0.4f,
            k % 2 == 0 ? 0.6f : -0.3f, fov_of(k + 1), aspect_of(k + 1));
    }
    for (int k = 0; k < 6; ++k) {
        const float x = -200.0f + 80.0f * static_cast<float>(k), y = 100.0f - 50.0f * static_cast<float>(k);
        add({x, y, plane.z(x, y) + 100.0f}, 0.8f * static_cast<float>(k), -0.7f + 0.2f * static_cast<float>(k),
            fov_of(k), aspect_of(k + 2));
    }
    const std::size_t fixed = cams.size();
    const float heights[] = {1.0f, 2.0f, 5.0f, 15.0f, 40.0f, 100.0f, -5.0f, 25.0f};
    for (std::size_t i = fixed; i < kCameraCount; ++i) {
        const float turn = 2.0f * kPi * static_cast<float>(i - fixed) / static_cast<float>(kCameraCount - fixed);
        const float radius = 12.0f + 760.0f * static_cast<float>((i * 37) % 101) / 100.0f;
        const float x = radius * std::cos(turn), y = radius * std::sin(turn);
        const float pitch = -1.05f + 1.95f * static_cast<float>((i * 53) % 101) / 100.0f;
        add({x, y, plane.z(x, y) + heights[i % 8]}, turn + kPi + 0.6f * std::sin(static_cast<float>(i)), pitch,
            fov_of(i), aspect_of(i));
    }
    return cams;
}

render::FloraSelection::Selected settled_select(render::FloraSelection& selection, const Zone& zone,
                                                const Camera& camera, std::span<render::FloraPlant> out,
                                                bool coverage, bool lawn) {
    const auto pick = [&] {
        return selection.select(camera.view_proj, camera.eye, coverage, lawn, out, false);
    };
    auto picked = pick();
    for (std::size_t i = 0; selection.growing() && i <= zone.flora.tiles.size() + 4; ++i) {
        selection.wait_idle();
        picked = pick();
    }
    REQUIRE(selection.growing() == 0);
    return picked;
}

// selects with counting off, then on: the same output has to come out, byte for byte.
render::FloraSelection::Selected expect_same(render::FloraSelection& selection, const Zone& zone,
                                             const Camera& camera, std::span<render::FloraPlant> off_out,
                                             std::span<render::FloraPlant> on_out, bool coverage, bool lawn) {
    selection.set_counting(false);
    const auto off = settled_select(selection, zone, camera, off_out, coverage, lawn);
    selection.set_counting(true);
    const auto on = selection.select(camera.view_proj, camera.eye, coverage, lawn, on_out, false);
    CHECK(on.total == off.total);
    CHECK(on.plants == off.plants);
    CHECK(on.lawn_first == off.lawn_first);
    CHECK(on.lawn_count == off.lawn_count);
    CHECK(std::memcmp(off_out.data(), on_out.data(),
                      std::min(on.total, off.total) * sizeof(render::FloraPlant)) == 0);
    selection.set_counting(false);
    return off;
}

// Counts tiles whose bare feet lie outside the view but whose lawn still has drawn patches.
class TightTracker {
public:
    explicit TightTracker(const Zone& zone) {
        for (std::size_t t = 0; t < zone.flora.tiles.size(); ++t) {
            std::vector<FloraInstance> grown, lawn;
            zone.flora.grower->grow(t, grown);
            for (const auto& p : grown)
                if (p.definition == kLawnDefinition) lawn.push_back(p);
            feet_.push_back(render::lawn_tile_reach(lawn));
            const glm::vec2 lo = zone.flora.tiles[t].min;
            tiles_[{tile_axis(lo.x), tile_axis(lo.y)}] = t;
        }
    }
    void count(const render::FloraSelection::Selected& picked, std::span<const render::FloraPlant> out,
               const glm::mat4& view_proj) {
        const render::Frustum frustum = render::frustum_from(view_proj);
        std::set<std::size_t> drawn;
        for (std::uint32_t i = picked.plants; i < picked.total; ++i) {
            const glm::vec3 pos = out[i].position_turn;
            const auto it = tiles_.find({tile_axis(pos.x), tile_axis(pos.y)});
            if (it != tiles_.end()) drawn.insert(it->second);
        }
        for (const std::size_t t : drawn)
            if (feet_[t].any && !render::box_in_frustum(frustum, feet_[t].feet)) ++hits_;
    }
    int hits() const { return hits_; }

private:
    static int tile_axis(float v) { return static_cast<int>(std::floor(v / kZoneFloraTile)); }
    std::vector<render::LawnTileReach> feet_;
    std::map<std::pair<int, int>, std::size_t> tiles_;
    int hits_ = 0;
};

float terrain_height(const Zone& zone, glm::vec2 at, bool& found) {
    float best = -std::numeric_limits<float>::infinity();
    found = false;
    for (const Mesh& mesh : zone.terrain) {
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const glm::vec3& a = mesh.vertices[mesh.indices[i]].position;
            const glm::vec3& b = mesh.vertices[mesh.indices[i + 1]].position;
            const glm::vec3& c = mesh.vertices[mesh.indices[i + 2]].position;
            const float denom = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
            if (std::abs(denom) < 1e-6f) continue;
            const float u = ((b.y - c.y) * (at.x - c.x) + (c.x - b.x) * (at.y - c.y)) / denom;
            const float v = ((c.y - a.y) * (at.x - c.x) + (a.x - c.x) * (at.y - c.y)) / denom;
            const float w = 1.0f - u - v;
            constexpr float kEps = 1e-4f;
            if (u < -kEps || v < -kEps || w < -kEps) continue;
            const float z = u * a.z + v * b.z + w * c.z;
            if (!found || z > best) {
                best = z;
                found = true;
            }
        }
    }
    return best;
}

} // namespace

TEST_CASE("lawn tile: skipping tiles outside the view draws the same grass") {
    const Plane flat, sloped{0.12f, -0.10f};
    const Zone flat_stock = grass_zone(flat, false);
    const Zone sloped_stock = grass_zone(sloped, false);
    const Zone flat_native = grass_zone(flat, true);
    const std::size_t capacity = render::FloraSelection::kMaxPlants;
    std::vector<render::FloraPlant> off_out(capacity), on_out(capacity);
    constexpr std::size_t kSmall = 64;
    std::vector<render::FloraPlant> small_off(kSmall), small_on(kSmall);

    const auto run = [&](const Zone& zone, const Plane& plane,
                         const std::function<void(render::FloraSelection&)>& configure, bool lawn,
                         std::span<render::FloraPlant> off, std::span<render::FloraPlant> on,
                         TightTracker* tracker, bool* hit_capacity) {
        render::FloraSelection selection(zone);
        configure(selection);
        const auto cams = camera_series(plane);
        for (std::size_t i = 0; i < cams.size(); ++i) {
            const bool coverage = i % 2 == 0;
            const auto picked = expect_same(selection, zone, cams[i], off, on, coverage, lawn);
            if (tracker) tracker->count(picked, off, cams[i].view_proj);
            if (hit_capacity && picked.total == off.size()) *hit_capacity = true;
        }
    };
    const auto far_1200 = [](render::FloraSelection& s) { s.set_far_end(1200.0f); };

    TightTracker tracker(flat_stock);
    run(flat_stock, flat, far_1200, true, off_out, on_out, &tracker, nullptr);
    CHECK(tracker.hits() > 0); // otherwise the series is no proof that the tight feet box would drop grass

    run(sloped_stock, sloped, far_1200, true, off_out, on_out, nullptr, nullptr);
    run(flat_native, flat, far_1200, true, off_out, on_out, nullptr, nullptr);
    run(flat_stock, flat, [&](render::FloraSelection& s) {
        far_1200(s);
        s.set_length(2.0f, 2.0f);
    }, true, off_out, on_out, nullptr, nullptr);
    run(flat_stock, flat, [&](render::FloraSelection& s) {
        far_1200(s);
        s.set_player(glm::vec3(0.0f, 0.0f, flat.z(0.0f, 0.0f)));
        s.set_zoom(150.0f, 1.0f);
    }, true, off_out, on_out, nullptr, nullptr);
    run(flat_stock, flat, [](render::FloraSelection& s) { s.set_far_end(400.0f); }, true, off_out, on_out, nullptr,
        nullptr);
    run(flat_stock, flat, [](render::FloraSelection& s) { s.set_far_end(2400.0f); }, true, off_out, on_out, nullptr,
        nullptr);
    run(flat_stock, flat, [&](render::FloraSelection& s) {
        far_1200(s);
        s.set_tuning({.wide_at = render::kLawnNever});
    }, true, off_out, on_out, nullptr, nullptr);
    bool hit_capacity = false;
    run(flat_stock, flat, far_1200, true, small_off, small_on, nullptr, &hit_capacity);
    CHECK(hit_capacity);
    run(flat_stock, flat, far_1200, false, off_out, on_out, nullptr, nullptr);
}

TEST_CASE("lawn tile: the bounds contain every patch's bounds, and the bare feet do not") {
    const Plane planes[] = {{}, {0.12f, -0.10f}};
    const float wide_ats[] = {render::kFloraReach, render::kLawnNever, 280.0f};
    const float longest_shares[] = {1.0f, 2.0f}; // the zone's own height, and up to 200 % (Close/Far Grass Length)
    for (const Plane& plane : planes) {
        for (const bool native_world : {false, true}) {
            const Zone zone = grass_zone(plane, native_world);
            render::FloraSelection selection(zone);
            const float blade = selection.lawn_widest() * kLawnCell;
            for (std::size_t t = 0; t < zone.flora.tiles.size(); ++t) {
                std::vector<FloraInstance> grown, lawn;
                zone.flora.grower->grow(t, grown);
                for (const auto& p : grown) {
                    if (p.definition != kLawnDefinition) continue;
                    CHECK(p.width > 0.0f);
                    CHECK(p.height > 0.0f);
                    CHECK(p.cover >= 0.0f);
                    CHECK(p.cover <= 1.0f);
                    CHECK(std::isfinite(p.height));
                    CHECK(std::isfinite(p.width));
                    CHECK(std::isfinite(p.cover));
                    lawn.push_back(p);
                }
                const render::LawnTileReach reach = render::lawn_tile_reach(lawn);
                if (!reach.any) continue;
                bool feet_miss = false;
                for (const auto& p : lawn) {
                    const float off = glm::distance(p.position, glm::vec3(0.0f));
                    const float span = render::lawn_patch_side(render::lawn_patch_stride(glm::vec2(p.position)), off,
                                                               render::kFloraReach);
                    const float side = native_world
                                           ? p.width * (1.0f + (span / kLawnCell - 1.0f) * p.cover)
                                           : span * (p.width / kLawnCell);
                    const render::Box box = render::lawn_patch_bounds(p, side, blade);
                    if (box.min.x < reach.feet.min.x || box.min.y < reach.feet.min.y || box.min.z < reach.feet.min.z ||
                        box.max.x > reach.feet.max.x || box.max.y > reach.feet.max.y || box.max.z > reach.feet.max.z)
                        feet_miss = true;
                }
                CHECK(feet_miss);
                const glm::vec2 centre = zone.flora.tiles[t].min + glm::vec2(kZoneFloraTile * 0.5f);
                const float base = plane.z(centre);
                std::vector<glm::vec3> froms;
                froms.push_back({centre.x, centre.y, base});
                for (const float d : {5.0f, 80.0f, 400.0f, 1200.0f, 2400.0f}) {
                    froms.push_back({centre.x + d, centre.y, base});
                    froms.push_back({centre.x - 0.3f * d, centre.y + 0.4f * d, base + 0.25f * d});
                }
                for (const glm::vec3& from : froms) {
                    for (const float wide_at : wide_ats) {
                        for (const float longest : longest_shares) {
                            const render::Box total =
                                render::lawn_tile_bounds(reach, from, wide_at, blade, longest);
                            for (const auto& p : lawn) {
                                const float off = glm::distance(p.position, from);
                                const float span = render::lawn_patch_side(render::lawn_patch_stride(glm::vec2(p.position)),
                                                                           off, wide_at);
                                const float side = native_world
                                                       ? p.width * (1.0f + (span / kLawnCell - 1.0f) * p.cover)
                                                       : span * (p.width / kLawnCell);
                                const render::Box box = render::lawn_patch_bounds(p, side, blade, longest);
                                CHECK(total.min.x <= box.min.x);
                                CHECK(total.min.y <= box.min.y);
                                CHECK(total.min.z <= box.min.z);
                                CHECK(total.max.x >= box.max.x);
                                CHECK(total.max.y >= box.max.y);
                                CHECK(total.max.z >= box.max.z);
                            }
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("lawn tile: South Karana draws the same grass with counting on and off (game files)") {
    const GameDir* game = test::game_dir();
    if (!game || !game->exists("southkarana.s3d")) return;
    Zone zone = load_zone(*game, "southkarana");
    REQUIRE(add_zone_flora(*game, zone, HAILSTONE_SOURCE_DIR "/flora", true) > 0);
    REQUIRE(zone.flora.grower);
    const glm::vec2 at(-6689.0f, 1027.0f);
    bool found = false;
    const float ground = terrain_height(zone, at, found);
    REQUIRE(found);
    const glm::vec3 eye(at.x, at.y, ground + 6.0f);
    render::FloraSelection selection(zone);
    selection.set_far_end(1200.0f);
    selection.set_density({0.25f, 0.25f});
    std::vector<render::FloraPlant> off_out(render::FloraSelection::kMaxPlants);
    std::vector<render::FloraPlant> on_out(render::FloraSelection::kMaxPlants);
    std::set<std::pair<int, int>> in_view;
    std::size_t most = 0;
    constexpr int kDirections = 24;
    for (int k = 0; k < kDirections; ++k) {
        const float yaw = 2.0f * kPi * static_cast<float>(k) / static_cast<float>(kDirections);
        const Camera camera = look_camera(eye, yaw, -0.2f, kFovWide, 1.87f);
        const auto picked = expect_same(selection, zone, camera, off_out, on_out, true, true);
        std::set<std::pair<int, int>> here;
        for (std::uint32_t i = picked.plants; i < picked.total; ++i) {
            const glm::vec3 pos = off_out[i].position_turn;
            here.insert({static_cast<int>(std::floor(pos.x / kZoneFloraTile)),
                         static_cast<int>(std::floor(pos.y / kZoneFloraTile))});
        }
        in_view.insert(here.begin(), here.end());
        most = std::max(most, here.size());
    }
    MESSAGE("southkarana: " << zone.flora.tiles.size() << " tiles, " << in_view.size()
                             << " in view (up to " << most << " in one direction)");
    CHECK(!zone.flora.tiles.empty());
    CHECK(!in_view.empty());
}
