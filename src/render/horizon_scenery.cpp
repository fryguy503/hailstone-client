#include "render/horizon_scenery.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace hailstone::render {

namespace {

using glm::vec2;
using glm::vec3;
using glm::vec4;

struct Builder {
    HorizonScenery& out;
    vec4 motion{0, 0, 0, -1};
    void face(vec3 a, vec3 b, vec3 c, vec3 color) { out.faces.push_back({a, b, c, color, motion}); }
    void quad(vec3 a, vec3 b, vec3 c, vec3 d, vec3 color) {
        face(a, b, c, color);
        face(a, c, d, color);
    }

    // Tapered walls, foundations, hulls and roofs. Foot and crown are half-extents.
    void block(vec3 p, vec2 foot, vec2 crown, float height, vec3 color) {
        const vec3 q = p + vec3(0, 0, height);
        const vec2 corners[] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (int i = 0; i < 4; ++i) {
            const vec2 a = corners[i], b = corners[(i + 1) % 4];
            quad(p + vec3(a * foot, 0), p + vec3(b * foot, 0), q + vec3(b * crown, 0), q + vec3(a * crown, 0), color);
        }
        quad(q + vec3(corners[0] * crown, 0), q + vec3(corners[1] * crown, 0),
             q + vec3(corners[2] * crown, 0), q + vec3(corners[3] * crown, 0), color);
    }

    void rock(vec3 p, float radius, float height, float angle) {
        const vec3 top = p + vec3(0.34f * radius, -0.15f * radius, height);
        auto edge = [&](int i) {
            const float a = angle + static_cast<float>(i % 6) * 1.04719755f;
            return vec3(std::cos(a), std::sin(a), 0) * radius * (i % 2 ? 0.84f : 1.0f);
        };
        for (int i = 0; i < 6; ++i) {
            const vec3 a = edge(i), b = edge(i + 1);
            auto shoulder = [&](vec3 v) {
                return p + v * 0.78f + vec3(0, 0, height * (0.57f + 0.3f * v.x / radius));
            };
            quad(p + a - vec3(0, 0, radius), p + b - vec3(0, 0, radius),
                 shoulder(b), shoulder(a), vec3(-1));
            face(shoulder(a), shoulder(b), top, vec3(-1));
        }
        ++out.rocks;
    }

    enum class Building { Cottage, Mill, Tower };
    void building(vec3 p, Building kind) {
        const vec3 plaster(0.72f, 0.60f, 0.43f), wood(0.30f, 0.20f, 0.13f), tile(0.48f, 0.24f, 0.14f);
        if (kind == Building::Cottage) {
            block(p - vec3(0, 0, 12), {19, 12}, {19, 12}, 27, plaster);
            block(p + vec3(0, 0, 15), {22, 14}, {19, 0.6f}, 12, tile);
            block(p + vec3(12, 4, 16), vec2(2), vec2(2), 16, wood);
            block(p + vec3(0, -12, -3), {3, 0.4f}, {3, 0.4f}, 14, wood);
            for (float x : {-12.0f, 12.0f})
                block(p + vec3(x, -12, 6), {2.5f, 0.4f}, {2.5f, 0.4f}, 5, wood);
            return;
        }
        block(p - vec3(0, 0, 16), vec2(15), vec2(10), 65, plaster);
        block(p + vec3(0, 0, 49), vec2(15), vec2(15), 8, wood);
        block(p + vec3(0, 0, 57), vec2(17), vec2(1), 19, tile);
        if (kind != Building::Mill) return;
        const vec3 hub = p + vec3(0, -17, 46);
        motion = vec4(hub, -3.0f);
        for (int i = 0; i < 4; ++i) {
            const vec3 arm = i < 2 ? vec3(1, 0, 0) : vec3(0, 0, 1);
            const vec3 tip = hub + arm * (i % 2 ? 36.0f : -36.0f);
            const vec3 width = vec3(arm.z, 0, -arm.x) * 3.0f;
            quad(hub - width * 0.25f, tip - width, tip + width, hub + width * 0.25f, vec3(0.92f, 0.82f, 0.62f));
        }
        motion = vec4(0, 0, 0, -1);
    }

    void ship(vec3 p, vec2 heading, float phase) {
        motion = vec4(heading * 185.0f, phase, -2.0f);
        const vec3 wood(0.27f, 0.16f, 0.10f), canvas(0.93f, 0.83f, 0.64f);
        const vec2 size = glm::abs(heading) * 28.0f + vec2(10);
        block(p - vec3(0, 0, 4), size * 0.72f, size, 15, wood);
        const vec3 deck = p + vec3(0, 0, 11), along(heading, 0), up(0, 0, 1);
        block(deck, vec2(1), vec2(0.6f), 61, wood);
        face(deck + up * 57.0f, deck - along * 30.0f + up * 5.0f, deck + up * 8.0f, canvas);
        face(deck + up * 49.0f, deck + up * 5.0f, deck + along * 34.0f + up * 3.0f, canvas * 0.85f);
        const vec3 across(-heading.y, heading.x, 0);
        const vec3 yard = deck + along * 1.5f + up * 51.0f, foot = yard + along * 4.0f - up * 26.0f;
        quad(yard - across * 12.0f, yard + across * 12.0f, foot + across * 16.0f, foot - across * 16.0f, canvas);
        motion = vec4(0, 0, 0, -1);
        ++out.ships;
    }
};

// Send runoff down the steepest descending triangle edge. Processing high to low accumulates each
// catchment in one pass, without loops at flat spots. The water follows the rendered ground exactly.
void drainage(HorizonScenery& out, const HorizonMesh& mesh, const std::vector<float>& distance) {
    const auto n = distance.size();
    std::vector<std::uint32_t> next(n), order;
    std::iota(next.begin(), next.end(), 0u);
    std::vector<float> grade(n), flow(n, 1.0f);
    auto eligible = [&](std::uint32_t i) { return distance[i] >= 400.0f && distance[i] <= 4600.0f; };
    for (std::uint32_t i = 0; i < n; ++i)
        if (eligible(i)) order.push_back(i);
    for (std::size_t t = 0; t < mesh.ground.size(); t += 3) {
        for (std::size_t k = 0; k < 3; ++k) {
            auto i = mesh.ground[t + k], j = mesh.ground[t + (k + 1) % 3];
            if (!eligible(i) || !eligible(j)) continue;
            if (mesh.positions[i].z < mesh.positions[j].z) std::swap(i, j);
            const vec3 d = mesh.positions[i] - mesh.positions[j];
            const float slope = d.z / std::max(1.0f, glm::length(vec2(d)));
            if (slope > grade[i]) {
                grade[i] = slope;
                next[i] = j;
            }
        }
    }
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
        const float za = mesh.positions[a].z, zb = mesh.positions[b].z;
        return za == zb ? a < b : za > zb;
    });
    // Keep one long channel in each of a few separated valleys. Painting every tributary
    // makes whole slopes look flooded at the mesh's resolution. Prefer nearby cascades.
    std::vector<std::uint32_t> upstream(n);
    auto steepest = grade;
    std::vector<unsigned> length(n);
    std::vector<std::uint32_t> mouths;
    for (auto i : order) {
        const auto j = next[i];
        if (i == j) {
            if (flow[i] >= 24 && length[i] >= 8) mouths.push_back(i);
            continue;
        }
        flow[j] += flow[i];
        if (length[i] + 1 > length[j]) {
            upstream[j] = i;
            length[j] = length[i] + 1;
            steepest[j] = std::max(grade[j], steepest[i]);
        }
    }
    auto score = [&](auto i) {
        return (static_cast<float>(length[i]) + 60.0f * steepest[i]) / (500.0f + distance[i]);
    };
    std::stable_sort(mouths.begin(), mouths.end(), [&](auto a, auto b) { return score(a) > score(b); });
    std::vector<vec2> chosen;
    for (auto mouth : mouths) {
        const vec2 p(mesh.positions[mouth]);
        if (std::any_of(chosen.begin(), chosen.end(), [&](vec2 q) { return glm::distance(p, q) < 720; })) continue;
        chosen.push_back(p);
        auto i = mouth;
        for (unsigned k = 0; k <= length[mouth]; ++k) {
            out.surface[i].x = 0.64f + 0.32f * glm::smoothstep(1.0f, 50.0f, flow[i]);
            const auto j = next[i];
            const float spray = glm::smoothstep(0.26f, 0.56f, grade[i]);
            out.surface[i].y = std::max(out.surface[i].y, spray);
            out.surface[j].y = std::max(out.surface[j].y, spray);
            i = upstream[i];
        }
        if (chosen.size() == 24) break;
    }
}

} // namespace

void join_horizon_water(const HorizonField& g, std::span<const HorizonTriangle> triangles, HorizonMesh& mesh) {
    if (!g.valid() || mesh.water.empty()) return;
    // A wet centre keeps the sea out of a whole square, but the original water can stop a few units
    // short of the next grid line. Slide the shared sea vertices to that edge, leaving the bed alone.
    std::vector<std::uint32_t> water(g.xs.size() * g.ys.size());
    for (std::size_t v = water.size(); v < mesh.positions.size(); ++v) {
        const auto i = g.mesh_square(vec2(mesh.positions[v]));
        if (i >= 0) water[static_cast<std::size_t>(i)] = static_cast<std::uint32_t>(v);
    }
    auto join = [&](vec3 a, vec3 b, int axis) {
        const int along = 1 - axis;
        if (a[axis] != b[axis] || a[along] == b[along] || a.z != b.z || std::abs(a.z - g.water_level) > 1) return;
        if (a[along] > b[along]) std::swap(a, b);
        const auto& lines = along == 0 ? g.xs : g.ys;
        const auto& cross = axis == 0 ? g.xs : g.ys;
        const auto edge = std::lower_bound(cross.begin(), cross.end(), a[axis] - g.cell * 0.5f);
        if (edge == cross.end() || std::abs(*edge - a[axis]) > g.cell * 0.5f || *edge == a[axis]) return;
        const float sign = *edge < a[axis] ? 1.0f : -1.0f;
        for (auto it = std::lower_bound(lines.begin(), lines.end(), a[along]); it != lines.end() && *it <= b[along]; ++it) {
            vec2 p;
            p[axis] = *edge;
            p[along] = *it;
            const auto index = g.mesh_square(p);
            if (index < 0) continue;
            const auto v = water[static_cast<std::size_t>(index)];
            if (!v) continue;
            float extra = 0;
            p[axis] = *edge - sign * g.cell * 0.5f;
            const auto sea = g.square(p, extra);
            p[axis] = *edge + sign * g.cell * 0.5f;
            const auto wet = g.square(p, extra);
            if (!g.open[sea] || g.sea[sea] < 0.5f || !g.wet[wet] || g.dry[wet]) continue;
            auto& q = mesh.positions[v];
            // Two faces and interior triangle edges can coincide here. Keep the outermost one.
            if (q[axis] == *edge || sign * (a[axis] - q[axis]) < 0.0f) q[axis] = a[axis];
        }
    };
    for (const auto& t : triangles) {
        if (!t.liquid) continue;
        for (int axis : {0, 1}) {
            join(t.a, t.b, axis);
            join(t.b, t.c, axis);
            join(t.c, t.a, axis);
        }
    }
}

bool HorizonScenery::clear_of_trees(const HorizonField& field, glm::vec2 p) const {
    for (const auto& c : clearings)
        if (glm::distance(p, c) < 185.0f) return true;
    const auto square = field.mesh_square(p);
    if (square < 0) return false;
    const auto v = static_cast<std::size_t>(square);
    for (auto corner : {v, v + 1, v + field.xs.size(), v + field.xs.size() + 1})
        if (corner < surface.size() && surface[corner].x > 0.0f) return true;
    return false;
}

HorizonScenery horizon_scenery(const HorizonField& g, const HorizonMesh& mesh, Landscape style, bool draw_sea) {
    HorizonScenery out;
    const std::size_t n = g.xs.size() * g.ys.size();
    if (!g.valid() || mesh.positions.size() < n || mesh.normals.size() < n || mesh.ground.empty()) return out;
    out.surface.resize(n, vec4(0));
    std::vector<float> distance(n);
    const bool wet = style != Landscape::Desert && style != Landscape::Volcanic;
    const bool farm = style == Landscape::Plains;
    const bool inhabited = farm || style == Landscape::City || style == Landscape::Forest;
    const float snowline = style == Landscape::Snow ? 180.0f : style == Landscape::Alpine ? 1050.0f : 1800.0f;
    auto outside = [&](vec2 p, bool sea) {
        float extra = 0;
        const auto i = g.square(p, extra);
        if (extra == 0 && (!g.open[i] || std::isfinite(g.under[i]))) return 0.0f;
        if (sea ? g.sea[i] < 0.95f : g.sea[i] > 0.02f) return 0.0f;
        return std::max(0.0f, g.dist[i] - 0.5f) * g.cell + extra;
    };
    std::vector<std::size_t> candidates;
    for (std::size_t i = 0; i < n; ++i) {
        const vec3 p = mesh.positions[i];
        const float d = outside(vec2(p), false);
        distance[i] = d;
        if (d > 0.0f) {
            const float up = mesh.normals[i].z;
            if (wet) out.surface[i].z = glm::smoothstep(snowline, snowline + 320.0f, p.z - g.land.ground) *
                                        glm::smoothstep(0.35f, 0.85f, up) * glm::smoothstep(250.0f, 800.0f, d);
            out.surface[i].w = (1.0f - glm::smoothstep(230.0f, 540.0f, d)) * (1.0f - glm::smoothstep(0.7f, 0.98f, up));
        }
        if ((d > 90 && d < 1400) || (draw_sea && !mesh.water.empty() && outside(vec2(p), true) > 0))
            candidates.push_back(i);
    }
    if (wet) drainage(out, mesh, distance);

    // Visit scattered sites in a repeatable order so the caps do not favour one edge of the grid.
    std::uint32_t seed = static_cast<std::uint32_t>(g.land.seed * 10.0f) + 173u;
    auto random = [&] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    };
    Builder build{out};
    std::vector<vec2> harbors;
    for (std::size_t left = candidates.size(); left > 0; --left) {
        const auto pick = static_cast<std::size_t>(random() * static_cast<float>(left));
        const auto i = candidates[pick];
        candidates[pick] = candidates[left - 1];
        const vec3 p = mesh.positions[i];
        const vec2 xy(p);
        const float d = distance[i];
        if (d == 0.0f) {
            if (out.ships >= 3 || style == Landscape::Volcanic) continue;
            const float offshore = outside(xy, true);
            if (offshore < 600 || offshore > 1150) continue;
            if (std::any_of(harbors.begin(), harbors.end(), [&](vec2 q) { return glm::distance(q, xy) < 1700; })) continue;
            // Sail along the coast where possible, testing the entire course including the bow.
            vec2 axes[] = {{1, 0}, {0, 1}};
            auto change = [&](vec2 axis) {
                return std::abs(outside(xy + axis * 128.0f, true) - outside(xy - axis * 128.0f, true));
            };
            if (change(axes[0]) > change(axes[1])) std::swap(axes[0], axes[1]);
            for (const vec2 axis : axes) {
                bool safe = true;
                for (int k = -5; k <= 5; ++k) {
                    const vec2 q = xy + static_cast<float>(k * 45) * axis;
                    const auto height = horizon_surface(g, mesh, q);
                    if (outside(q, true) < 500 || !height || *height > g.water_level - 15.0f) safe = false;
                }
                if (!safe) continue;
                build.ship(vec3(xy, g.water_level), axis, random() * 6.28f);
                harbors.push_back(xy);
                break;
            }
        } else if (d < 305 && out.rocks < 360 && random() < 0.085f + 0.3f * out.surface[i].w) {
            for (int k = 0; k < 3 && out.rocks < 360; ++k) {
                const float angle = random() * 6.28f;
                const vec2 q = xy + vec2(std::cos(angle), std::sin(angle)) * (24.0f * static_cast<float>(k));
                const auto z = horizon_surface(g, mesh, q);
                if (!z || outside(q, false) < 85) continue;
                const float radius = (18.0f + 22.0f * random()) / static_cast<float>(k + 1);
                build.rock(vec3(q, *z), radius, radius * (0.44f + 0.68f * random()), angle);
            }
        } else if (inhabited && d > 550 && d < 1250 && out.clearings.size() < 6 &&
                   mesh.normals[i].z > 0.985f && !out.clear_of_trees(g, xy)) {
            if (std::any_of(out.clearings.begin(), out.clearings.end(),
                            [&](vec2 q) { return glm::distance(q, xy) < 1900.0f; })) continue;
            const bool mill = farm && out.clearings.size() % 2 == 0;
            build.building(p, mill ? Builder::Building::Mill : Builder::Building::Tower);
            if (farm) {
                for (const vec2 offset : {vec2(53, 15), vec2(-42, -37)}) {
                    const vec2 q = xy + offset;
                    const auto z = horizon_surface(g, mesh, q);
                    if (z && std::abs(*z - p.z) < 9.0f && !out.clear_of_trees(g, q))
                        build.building(vec3(q, *z), Builder::Building::Cottage);
                }
            }
            out.clearings.push_back(xy);
        }
    }
    return out;
}

} // namespace hailstone::render
