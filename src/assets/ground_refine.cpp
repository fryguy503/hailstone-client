#include "assets/ground_refine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <span>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>

#include "assets/zone_cell.h"
#include "core/log.h"
#include "core/profile.h"
#include "core/worker_pool.h"
#include "platform/process.h"

#include "core/ascii_case.h"

namespace hailstone::assets {

namespace {

// Past this many units from the origin a vertex is a damaged mesh's (as assets/zone_flora.cpp takes it).
constexpr float kMaxCoord = 100000.0f;

bool sane(const glm::vec3& p) {
    return std::abs(p.x) <= kMaxCoord && std::abs(p.y) <= kMaxCoord && std::abs(p.z) <= kMaxCoord; // NaN fails
}

bool is_ground(const Mesh& mesh, const MeshPart& part) {
    if (mesh.front_ccw || mesh.heightmap_terrain || !part.solid || part.material >= mesh.materials.size()) return false;
    const Material& m = mesh.materials[part.material];
    return m.blend == BlendMode::Opaque && m.eqg_shader == EqgShader::None;
}

// Corners are welded on a 1/128-unit grid: the same corner in two region meshes, each placed by its own centre, may
// differ in its last bits.
struct WeldKey {
    std::int64_t x = 0, y = 0, z = 0;
    bool operator==(const WeldKey&) const = default;
};
struct WeldHash {
    std::size_t operator()(const WeldKey& k) const {
        std::uint64_t h = static_cast<std::uint64_t>(k.x) * 0x9e3779b97f4a7c15ull;
        h ^= static_cast<std::uint64_t>(k.y) + 0x7f4a7c159e3779b9ull + (h << 6) + (h >> 2);
        h ^= static_cast<std::uint64_t>(k.z) + 0x94d049bb133111ebull + (h << 6) + (h >> 2);
        return static_cast<std::size_t>(h);
    }
};
WeldKey weld_key(const glm::vec3& p) {
    auto q = [](float v) { return static_cast<std::int64_t>(std::llround(static_cast<double>(v) * 128.0)); };
    return {q(p.x), q(p.y), q(p.z)};
}

struct Face {
    std::uint32_t mesh = 0, first = 0; // the triangle's first index in terrain[mesh]
    std::uint32_t w[3] = {};           // welded corners
    bool trunk = false;
    glm::vec3 n{0.0f};                 // the lit side's unit normal
    ZoneCell cell;                     // of the flat centroid
};

// One edge of the ground, from its lower welded corner to its higher: the curve's two inner control points.
struct Edge {
    glm::vec3 c0{0.0f}, c1{0.0f}; // nearer the lower corner, nearer the higher
    std::uint32_t segments = 1;
    bool curved = false;
    bool locked = false;    // between two cells: level 0's segments at every level
};

// A face corner (face * 3 + k) stands for the edge from it to the face's next corner: one use of that edge.
struct EdgeUse {
    std::uint32_t high = 0;   // the edge's higher welded corner
    std::uint32_t corner = 0; // the face corner
};
std::uint32_t next_corner(std::uint32_t corner) { return corner % 3 == 2 ? corner - 2 : corner + 1; }

// The least segment count of 1, 2, 3, 4, 6, 8, 12, 16 and so on that is at least v, or `cap`, one of them.
std::uint32_t segments_at_least(float v, std::uint32_t cap) {
    for (std::uint32_t n = 1; n < cap; n *= 2) {
        if (static_cast<float>(n) >= v) return n;
        const std::uint32_t between = n + n / 2; // 3, 6, 12
        if (n > 1 && between < cap && static_cast<float>(between) >= v) return between;
    }
    return cap;
}

glm::vec3 bezier(const glm::vec3& p0, const glm::vec3& c0, const glm::vec3& c1, const glm::vec3& p1, float t) {
    const float s = 1.0f - t;
    return s * s * s * p0 + 3.0f * s * s * t * c0 + 3.0f * s * t * t * c1 + t * t * t * p1;
}

std::uint32_t lerp_color(std::uint32_t a, std::uint32_t b, std::uint32_t c, float wa, float wb, float wc) {
    std::uint32_t out = 0;
    for (int k = 0; k < 4; ++k) {
        const int shift = 8 * k;
        const float v = wa * static_cast<float>((a >> shift) & 0xffu) + wb * static_cast<float>((b >> shift) & 0xffu) +
                        wc * static_cast<float>((c >> shift) & 0xffu);
        out |= static_cast<std::uint32_t>(std::clamp(std::lround(v), 0L, 255L)) << shift;
    }
    return out;
}

float distance_to_plane(const glm::vec3& p, const glm::vec3& a, const glm::vec3& n) { return std::abs(glm::dot(p - a, n)); }

// GroundRefineOptions::max_segments goes no higher.
constexpr std::uint32_t kMostSegments = 64;

// How much a thread takes at a time: meshes (a zone has thousands of small ones), faces, welded corners.
constexpr std::size_t kMeshesATurn = 16;
constexpr std::size_t kFacesATurn = 4096;
constexpr std::size_t kCornersATurn = 4096;

// No vertex.
constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

// Adds vertices to one drawn mesh, those alike in every byte once: a table of their places by hash, which one thread
// uses again for each of its meshes.
class SharedVertices {
public:
    void start(std::vector<Vertex>& vertices) {
        vertices_ = &vertices;
        slots_.assign(kFirstSlots, {});
        used_ = 0;
    }
    std::uint32_t add(const Vertex& v) {
        if ((used_ + 1) * 2 > slots_.size()) grow();
        const std::uint32_t h = hash(v);
        std::size_t s = h & (slots_.size() - 1);
        for (; slots_[s].at != kNone; s = (s + 1) & (slots_.size() - 1))
            if (slots_[s].hash == h && std::memcmp(&(*vertices_)[slots_[s].at], &v, sizeof v) == 0) return slots_[s].at;
        slots_[s] = {h, static_cast<std::uint32_t>(vertices_->size())};
        ++used_;
        vertices_->push_back(v);
        return slots_[s].at;
    }

private:
    static constexpr std::size_t kFirstSlots = 1024; // a power of two, as every size after it
    struct Slot {
        std::uint32_t hash = 0, at = kNone;
    };
    static std::uint32_t hash(const Vertex& v) {
        std::array<std::uint64_t, sizeof(Vertex) / sizeof(std::uint64_t)> words;
        // No padding between the ten floats and the two colours: every byte is the vertex's.
        static_assert(sizeof words == sizeof v && sizeof v == 10 * sizeof(float) + 2 * sizeof(std::uint32_t));
        std::memcpy(words.data(), &v, sizeof v);
        std::uint64_t h = 0;
        for (const std::uint64_t w : words) {
            h = (h ^ w) * 0x9e3779b97f4a7c15ull;
            h ^= h >> 32;
        }
        return static_cast<std::uint32_t>(h);
    }
    void grow() {
        const std::vector<Slot> old = std::exchange(slots_, std::vector<Slot>(slots_.size() * 2));
        for (const Slot& o : old) {
            if (o.at == kNone) continue;
            std::size_t s = o.hash & (slots_.size() - 1);
            while (slots_[s].at != kNone) s = (s + 1) & (slots_.size() - 1);
            slots_[s] = o;
        }
    }

    std::vector<Vertex>* vertices_ = nullptr;
    std::vector<Slot> slots_;
    std::size_t used_ = 0;
};

// A side's segments at a level, from its count at level 0: as they are, half as many (3 makes 2), one.
std::uint32_t segments_at(std::uint32_t segments, std::size_t level) {
    if (level == 0) return segments;
    return level == 1 ? (segments + 1) / 2 : 1;
}

// One source triangle's points at level 0, as indices into its drawn mesh's vertices. A coarser level uses part of
// them: its own samples and grid points are among level 0's.
struct Cut {
    std::uint32_t segments = 1;                    // S, a side
    std::array<std::vector<std::uint32_t>, 3> rim; // edge k's samples from corner k to k + 1, both included
    std::array<bool, 3> from_low{};                // edge k's corner k is its lower welded corner
    // For S > 2 the points whose weights (out of S) are all at least 1, a grid of S - 3 segments a side; for S = 2 the
    // centre alone, or nothing where all three sides have two segments; for S = 1 nothing.
    std::vector<std::uint32_t> inner;
    std::vector<std::uint32_t> points; // all of them, each once
};

// What a thread keeps from mesh to mesh, for its memory.
struct CutScratch {
    Cut cut;
    SharedVertices shared;
    std::vector<std::uint32_t> own; // per vertex of the file's mesh: its place in the drawn one, or kNone
};

std::uint32_t grid_side(std::uint32_t segments) { return segments > 2 ? segments - 3 : 0; }

// A triangle's segment counts at one level.
struct LevelCut {
    std::uint32_t segments = 1;
    std::array<std::uint32_t, 3> edge{1, 1, 1};
    bool one_triangle() const { return segments == 1 && edge[0] == 1 && edge[1] == 1 && edge[2] == 1; }
};

LevelCut level_cut(std::uint32_t segments, const std::array<const Edge*, 3>& edges, std::size_t level) {
    LevelCut out;
    out.segments = segments_at(segments, level);
    for (std::size_t k = 0; k < 3; ++k)
        out.edge[k] = edges[k]->locked ? edges[k]->segments : segments_at(edges[k]->segments, level);
    return out;
}

// Places along a side that are this close count as equal, so that rounding does not choose between two cuts.
constexpr float kSamePlace = 1e-5f;

// Appends one source triangle at one level. Places are fractions of a side, on a triangle with equal sides.
void emit_cut(const Cut& cut, const LevelCut& level, std::uint32_t tri, std::vector<std::uint32_t>& indices,
              std::vector<std::uint32_t>& source, std::size_t& count) {
    auto emit = [&](std::uint32_t i0, std::uint32_t i1, std::uint32_t i2) {
        if (i0 == i1 || i1 == i2 || i0 == i2) return;
        indices.insert(indices.end(), {i0, i1, i2});
        source.push_back(tri);
        ++count;
    };
    const std::array<std::uint32_t, 3>& m = level.edge;
    // Sample r of edge k at this level: every few of level 0's, counted from the edge's lower corner, so that both of
    // its triangles take the same ones where the last step is shorter (3 segments make 2).
    auto rim_index = [&](std::size_t k, std::uint32_t r) {
        const auto full = static_cast<std::uint32_t>(cut.rim[k].size() - 1);
        const std::uint32_t step = (full + m[k] - 1) / m[k];
        return cut.from_low[k] ? std::min(full, r * step) : full - std::min(full, (m[k] - r) * step);
    };
    auto rim = [&](std::size_t k, std::uint32_t r) { return cut.rim[k][rim_index(k, r)]; };
    auto along = [&](std::size_t k, std::uint32_t r) {
        return static_cast<float>(rim_index(k, r)) / static_cast<float>(cut.rim[k].size() - 1);
    };
    if (level.one_triangle()) {
        emit(rim(0, 0), rim(1, 0), rim(2, 0));
        return;
    }
    if (cut.inner.empty() || (level.segments <= 2 && m[0] == 2 && m[1] == 2 && m[2] == 2)) {
        // No point inside: the corners and the middles of the sides that have one.
        const auto middles = std::ranges::count(m, 2u);
        for (std::size_t k = 0; k < 3; ++k) {
            const std::size_t k1 = (k + 1) % 3, k2 = (k + 2) % 3;
            if (middles == 3) {
                emit(rim(k, 0), rim(k, 1), rim(k2, 1));
            } else if (middles == 2 && m[k2] == 1) {
                emit(rim(k, 1), rim(k1, 0), rim(k1, 1));
                emit(rim(k, 0), rim(k, 1), rim(k1, 1));
                emit(rim(k, 0), rim(k1, 1), rim(k2, 0));
            } else if (middles == 1 && m[k] == 2) {
                emit(rim(k, 0), rim(k, 1), rim(k2, 0));
                emit(rim(k, 1), rim(k1, 0), rim(k2, 0));
            }
        }
        if (middles == 3) emit(rim(0, 1), rim(1, 1), rim(2, 1));
        return;
    }
    // The inside: a grid of q segments a side. From 4 segments on, every step-th point of level 0's; under that, one
    // point, level 0's nearest the middle, which the rim fans to.
    const bool grid = level.segments >= 4;
    const std::uint32_t S = cut.segments, stride = grid_side(S) + 1;
    const std::uint32_t q = grid ? grid_side(level.segments) : 0;
    const std::uint32_t step = grid ? S / level.segments : 1;
    const std::uint32_t lone_b = (S + 1) / 3, lone_c = S / 3; // the lone point's weights on corners 1 and 2, for S > 2
    auto inner = [&](std::uint32_t b, std::uint32_t c) {
        if (grid) return cut.inner[static_cast<std::size_t>((c + 1) * step - 1) * stride + (b + 1) * step - 1];
        if (S == 2) return cut.inner[0];
        return cut.inner[static_cast<std::size_t>(lone_c - 1) * stride + lone_b - 1];
    };
    for (std::uint32_t c = 0; c < q; ++c)
        for (std::uint32_t b = 0; b + c < q; ++b) {
            emit(inner(b, c), inner(b + 1, c), inner(b, c + 1));
            if (b + c + 2 <= q) emit(inner(b + 1, c), inner(b + 1, c + 1), inner(b, c + 1));
        }
    // The inner grid's side along edge k, in the edge's direction.
    auto side = [&](std::size_t k, std::uint32_t j) {
        if (k == 0) return inner(j, 0);
        if (k == 1) return inner(q - j, j);
        return inner(0, q - j);
    };
    // Each corner's four points, the corner, the first samples on its two sides and the inner point nearest it, make
    // two triangles: cut between the samples where that is the shorter way and leaves the inner point beyond the cut.
    std::array<bool, 3> between{};
    // The weights of the inner point nearest a corner on the other two corners: a grid's points all have the same.
    std::array<float, 3> weight;
    weight.fill(1.0f / static_cast<float>(grid ? level.segments : 3));
    if (!grid && S > 3)
        weight = {static_cast<float>(S - lone_b - lone_c) / static_cast<float>(S),
                  static_cast<float>(lone_b) / static_cast<float>(S),
                  static_cast<float>(lone_c) / static_cast<float>(S)};
    for (std::size_t k = 0; k < 3; ++k) {
        const std::size_t before = (k + 2) % 3;
        if (m[k] < 2 || m[before] < 2) continue;
        const float x = weight[(k + 1) % 3], y = weight[before];
        const float a = along(k, 1), b = 1.0f - along(before, m[before] - 1);
        between[k] = x / a + y / b > 1.0f + kSamePlace && a * a + b * b - a * b < x * x + y * y + x * y - kSamePlace;
        if (!between[k]) continue;
        emit(rim(k, 0), rim(k, 1), rim(before, m[before] - 1));
        emit(rim(k, 1), side(k, 0), rim(before, m[before] - 1));
    }
    // Each edge's strip between its rim and the inner grid's side along it, less what the corners took: every segment
    // of the one goes to the nearest point of the other.
    for (std::size_t k = 0; k < 3; ++k) {
        const std::uint32_t end = between[(k + 1) % 3] ? m[k] - 1 : m[k];
        auto apart = [&](std::uint32_t r, std::uint32_t j) {
            const float inside = (static_cast<float>(j) + 1.5f) / static_cast<float>(level.segments);
            return std::abs(along(k, r) - inside);
        };
        std::uint32_t r = between[k] ? 1 : 0, j = 0;
        while (r < end || j < q) {
            if (j == q || (r < end && apart(r + 1, j) <= apart(r, j + 1) + kSamePlace)) {
                emit(rim(k, r), rim(k, r + 1), side(k, j));
                ++r;
            } else {
                emit(rim(k, r), side(k, j + 1), side(k, j));
                ++j;
            }
        }
    }
}

// The distance from p to the triangle abc (Ericson, Real-Time Collision Detection 5.1.5). In doubles: on a thin
// triangle float's cancellation picks the wrong region and reports units too much.
float triangle_distance(const glm::dvec3& p, const glm::dvec3& a, const glm::dvec3& b, const glm::dvec3& c) {
    const glm::dvec3 ab = b - a, ac = c - a, ap = p - a;
    auto length_of = [](const glm::dvec3& d) { return static_cast<float>(glm::length(d)); };
    const double d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
    if (d1 <= 0.0 && d2 <= 0.0) return length_of(ap);
    const glm::dvec3 bp = p - b;
    const double d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
    if (d3 >= 0.0 && d4 <= d3) return length_of(bp);
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) return length_of(ap - ab * (d1 / (d1 - d3)));
    const glm::dvec3 cp = p - c;
    const double d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
    if (d6 >= 0.0 && d5 <= d6) return length_of(cp);
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) return length_of(ap - ac * (d2 / (d2 - d6)));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0.0 && d4 - d3 >= 0.0 && d5 - d6 >= 0.0)
        return length_of(bp - (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6))));
    const double inv = 1.0 / (va + vb + vc);
    return length_of(ap - ab * (vb * inv) - ac * (vc * inv));
}

// How far level 0 lies off a level over one source triangle: the largest distance from one of its level 0 vertices
// (`points`) to the nearest of the level's triangles (`triangles`, their indices). A vertex that can no longer raise
// the result stops searching.
float level_distance(const std::vector<Vertex>& vertices, std::span<const std::uint32_t> points,
                     std::span<const std::uint32_t> triangles) {
    float worst = 0.0f;
    for (const std::uint32_t at : points) {
        // The level's own vertices lie on it.
        if (std::ranges::find(triangles, at) != triangles.end()) continue;
        float nearest = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i + 3 <= triangles.size() && nearest > worst; i += 3)
            nearest = std::min(nearest, triangle_distance(vertices[at].position, vertices[triangles[i]].position,
                                                          vertices[triangles[i + 1]].position,
                                                          vertices[triangles[i + 2]].position));
        worst = std::max(worst, nearest);
    }
    return worst;
}

} // namespace

void release_drawn_ground(Zone& zone) {
    if (zone.draw_terrain.empty()) return;
    const core::profile::Zone timed("free smoothed ground");
    const auto before = platform::resident_memory().value_or(0) >> 20;
    const auto start = std::chrono::steady_clock::now();
    // Swapped, not cleared: clear() and `= {}` keep the storage.
    decltype(zone.draw_terrain){}.swap(zone.draw_terrain);
    decltype(zone.draw_terrain_source){}.swap(zone.draw_terrain_source);
    decltype(zone.draw_terrain_levels){}.swap(zone.draw_terrain_levels);
    decltype(zone.draw_terrain_error){}.swap(zone.draw_terrain_error);
    zone.draw_terrain_released = true;
    platform::return_free_memory(); // the meshes are thousands of blocks too small to go back by themselves
    const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
    log::info("smoothed ground freed in {:.0f} ms: {} MiB resident, {} before", took.count(),
              platform::resident_memory().value_or(0) >> 20, before);
}

void require_drawn_ground(const Zone& zone) {
    if (!zone.draw_terrain_released) return;
    throw std::logic_error(zone.name + ": the smoothed ground was read after its release");
}

GroundRefineStats refine_ground(Zone& zone, const GroundRefineOptions& options) {
    const core::profile::Zone timed("smooth ground");
    GroundRefineStats stats;
    zone.draw_terrain.clear();
    zone.draw_terrain_source.clear();
    zone.draw_terrain_levels.clear();
    zone.draw_terrain_error.clear();
    zone.draw_terrain_released = false;
    const std::uint32_t max_segments =
        segments_at_least(static_cast<float>(std::max(1u, options.max_segments)), kMostSegments);

    // The ground's faces, and their corners welded by position.
    std::vector<Face> faces;
    std::vector<glm::vec3> welded;
    std::unordered_map<WeldKey, std::uint32_t, WeldHash> weld;
    std::vector<std::vector<std::int32_t>> face_of(zone.terrain.size()); // per triangle: its face, or -1
    for (std::size_t mi = 0; mi < zone.terrain.size(); ++mi) {
        const Mesh& mesh = zone.terrain[mi];
        face_of[mi].assign(mesh.indices.size() / 3, -1);
        for (const MeshPart& part : mesh.parts) {
            if (!is_ground(mesh, part)) continue;
            const auto& frames = mesh.materials[part.material].frames;
            const bool bark = options.round_trunks && frames.size() == 1 && iglob("*bark*", frames.front());
            const std::size_t end = std::min<std::size_t>(std::size_t{part.first_index} + part.index_count, mesh.indices.size());
            for (std::size_t i = part.first_index; i + 3 <= end; i += 3) {
                const Vertex* v[3];
                bool ok = true;
                for (int k = 0; k < 3 && ok; ++k) {
                    const std::uint32_t at = mesh.indices[i + static_cast<std::size_t>(k)];
                    ok = at < mesh.vertices.size() && sane(mesh.vertices[at].position);
                    if (ok) v[k] = &mesh.vertices[at];
                }
                if (!ok) continue;
                glm::vec3 n = glm::cross(v[1]->position - v[0]->position, v[2]->position - v[0]->position);
                const float len = glm::length(n);
                if (!(len > 1e-4f)) continue;
                n /= len;
                // The lit side, from the file's vertex normals (as the flora takes it); by the winding when they are
                // no help (WLD triangles are clockwise from the front).
                const float side = glm::dot(n, v[0]->normal + v[1]->normal + v[2]->normal);
                if (side < 0.0f || (side == 0.0f && !mesh.front_ccw)) n = -n;
                Face f;
                f.mesh = static_cast<std::uint32_t>(mi);
                f.first = static_cast<std::uint32_t>(i);
                f.n = n;
                f.trunk = bark && std::abs(n.z) < 0.35f;
                for (int k = 0; k < 3; ++k) {
                    auto [it, added] = weld.try_emplace(weld_key(v[k]->position), static_cast<std::uint32_t>(welded.size()));
                    if (added) welded.push_back(v[k]->position);
                    f.w[k] = it->second;
                }
                if (f.w[0] == f.w[1] || f.w[1] == f.w[2] || f.w[0] == f.w[2]) continue; // collapsed by the weld
                f.cell = zone_cell(v[0]->position, v[1]->position, v[2]->position); // the file's, not the welded
                face_of[mi][i / 3] = static_cast<std::int32_t>(faces.size());
                faces.push_back(f);
            }
        }
    }
    if (faces.empty()) return stats;
    stats.ground_triangles = faces.size();

    // The faces round each welded corner, in face order (so two corners that average the same faces add them in the
    // same order and get the same bits).
    std::vector<std::uint32_t> start(welded.size() + 1, 0), around(faces.size() * 3);
    for (const Face& f : faces)
        for (std::uint32_t w : f.w) ++start[w + 1];
    for (std::size_t i = 1; i < start.size(); ++i) start[i] += start[i - 1];
    {
        std::vector<std::uint32_t> fill(start.begin(), start.end() - 1);
        for (std::uint32_t fi = 0; fi < faces.size(); ++fi)
            for (std::uint32_t w : faces[fi].w) around[fill[w]++] = fi;
    }
    auto corner_angle = [&](const Face& f, std::uint32_t w) {
        int k = 0;
        while (f.w[k] != w) ++k;
        const glm::vec3& p = welded[w];
        const glm::vec3 a = glm::normalize(welded[f.w[(k + 1) % 3]] - p), b = glm::normalize(welded[f.w[(k + 2) % 3]] - p);
        return std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f));
    };
    const float crease_cos = std::cos(glm::radians(std::clamp(options.crease_degrees, 0.0f, 180.0f)));
    // Five-sided trunks turn 72 degrees between facets. Keep caps, platforms and other materials
    // at the usual crease threshold. Shared edge subdivision still requires matching normals.
    const float trunk_cos = std::min(crease_cos, std::cos(glm::radians(78.0f)));
    // The threads share the faces, then the edges, then the meshes: each writes only its own and reads what is done.
    core::WorkerPool pool(std::clamp(std::thread::hardware_concurrency() / 2, 1u, std::max(1u, options.threads)) - 1);
    std::vector<glm::vec3> corner_n(faces.size() * 3);
    pool.parallel_for(faces.size(), kFacesATurn, [&](std::size_t begin, std::size_t end) {
        for (std::size_t fi = begin; fi < end; ++fi)
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t w = faces[fi].w[k];
                glm::vec3 sum(0.0f);
                for (std::uint32_t j = start[w]; j < start[w + 1]; ++j) {
                    const Face& g = faces[around[j]];
                    const float threshold = faces[fi].trunk && g.trunk ? trunk_cos : crease_cos;
                    if (glm::dot(g.n, faces[fi].n) >= threshold) sum += corner_angle(g, w) * g.n;
                }
                const float len = glm::length(sum);
                corner_n[fi * 3 + static_cast<std::size_t>(k)] = len > 1e-6f ? sum / len : faces[fi].n;
            }
    });

    // The edges' uses, those of one lower welded corner together (from first_use[corner] on).
    const auto corners = static_cast<std::uint32_t>(faces.size() * 3);
    auto welded_at = [&](std::uint32_t corner) { return faces[corner / 3].w[corner % 3]; };
    std::vector<std::uint32_t> first_use(welded.size() + 1, 0);
    for (std::uint32_t c = 0; c < corners; ++c) ++first_use[std::min(welded_at(c), welded_at(next_corner(c))) + 1];
    for (std::size_t i = 1; i < first_use.size(); ++i) first_use[i] += first_use[i - 1];
    std::vector<EdgeUse> uses(corners);
    {
        std::vector<std::uint32_t> fill(first_use.begin(), first_use.end() - 1);
        for (std::uint32_t c = 0; c < corners; ++c) {
            const auto [low, high] = std::minmax({welded_at(c), welded_at(next_corner(c))});
            uses[fill[low]++] = {high, c};
        }
    }
    auto normal_at = [&](std::uint32_t fi, std::uint32_t w) {
        int k = 0;
        while (faces[fi].w[k] != w) ++k;
        return corner_n[fi * 3 + static_cast<std::size_t>(k)];
    };
    const float tolerance = std::max(options.tolerance, 1e-4f);
    const float max_offset = std::max(options.max_offset, 0.0f);
    // The edge between two welded corners from its uses, in face order: curved where exactly two ground faces meet on
    // it and agree on both corners' normals.
    auto make_edge = [&](std::uint32_t lo, std::uint32_t hi, std::span<const EdgeUse> on) {
        const glm::vec3 &p0 = welded[lo], &p1 = welded[hi];
        Edge e;
        e.c0 = (2.0f * p0 + p1) / 3.0f;
        e.c1 = (p0 + 2.0f * p1) / 3.0f;
        if (on.size() != 2) return e;
        const std::uint32_t f0 = on[0].corner / 3, f1 = on[1].corner / 3;
        e.locked = faces[f0].cell != faces[f1].cell;
        const glm::vec3 n0 = normal_at(f0, lo), n1 = normal_at(f0, hi);
        if (n0 != normal_at(f1, lo) || n1 != normal_at(f1, hi)) return e;
        // PN triangle edge control points: each third point pulled onto its corner's tangent plane.
        glm::vec3 d0 = -glm::dot(p1 - p0, n0) / 3.0f * n0, d1 = -glm::dot(p0 - p1, n1) / 3.0f * n1;
        // The curve lies within max(|d0|, |d1|) of the chord (its weights 3t(1-t)^2 + 3t^2(1-t) <= 3/4).
        const float d = std::max(glm::length(d0), glm::length(d1));
        if (d > max_offset && d > 0.0f) {
            d0 *= max_offset / d;
            d1 *= max_offset / d;
        }
        const float deviation = 0.75f * std::max(glm::length(d0), glm::length(d1));
        if (deviation > tolerance) {
            e.c0 += d0;
            e.c1 += d1;
            e.curved = true;
            // A chord of a segment 1/n long cuts the curve by about deviation / n^2.
            e.segments = segments_at_least(std::sqrt(deviation / tolerance), max_segments);
        }
        return e;
    };
    std::vector<Edge> edges(corners);            // each edge at the place of its first use
    std::vector<std::uint32_t> edge_of(corners); // per face corner: its edge's place in `edges`
    std::atomic<std::size_t> curved_edges{0};
    pool.parallel_for(welded.size(), kCornersATurn, [&](std::size_t begin, std::size_t end) {
        std::size_t curved = 0;
        for (std::size_t lo = begin; lo < end; ++lo) {
            const std::span<EdgeUse> mine = std::span(uses).subspan(first_use[lo], first_use[lo + 1] - first_use[lo]);
            std::ranges::sort(mine, {}, [](const EdgeUse& u) { return std::pair(u.high, u.corner); });
            for (std::size_t i = 0, last; i < mine.size(); i = last) {
                last = i + 1;
                while (last < mine.size() && mine[last].high == mine[i].high) ++last;
                const auto place = static_cast<std::uint32_t>(first_use[lo] + i);
                edges[place] = make_edge(static_cast<std::uint32_t>(lo), mine[i].high, mine.subspan(i, last - i));
                curved += edges[place].curved ? 1 : 0;
                for (const EdgeUse& u : mine.subspan(i, last - i)) edge_of[u.corner] = place;
            }
        }
        curved_edges += curved;
    });
    stats.curved_edges = curved_edges;
    decltype(uses){}.swap(uses);

    // A vertical triangle can have at most one vertical edge. Keep its ends fixed so the floor, roof and
    // adjacent triangles need no matching cuts. Both sides must be flat and wide enough for the same bevel.
    struct WallBevel {
        int k;
        glm::vec3 normal;
        float rail_weight, apex_t, inset;
    };
    std::unordered_map<std::uint32_t, WallBevel> bevels;
    constexpr float rail_width = 0.18f, end_fraction = 0.1f, inset = 0.065f;
    if (options.wall_bevels && max_offset >= inset) {
        // The corners on each edge: a bevel needs exactly two, taken in face order.
        struct Sides {
            std::uint32_t count = 0, corner[2]{};
        };
        std::vector<Sides> sides_of(corners);
        for (std::uint32_t c = 0; c < corners; ++c) {
            Sides& at = sides_of[edge_of[c]];
            if (at.count < 2) at.corner[at.count] = c;
            ++at.count;
        }
        for (const Sides& on : sides_of) {
            if (on.count != 2) continue;
            const std::uint32_t face_at[2]{on.corner[0] / 3, on.corner[1] / 3};
            const int k_at[2]{static_cast<int>(on.corner[0] % 3), static_cast<int>(on.corner[1] % 3)};
            const auto [lo, hi] = std::minmax({welded_at(on.corner[0]), welded_at(next_corner(on.corner[0]))});
            const glm::vec3 ab = welded[hi] - welded[lo];
            if (ab.x != 0.0f || ab.y != 0.0f || std::abs(ab.z) < 2.0f) continue;
            const Face &first = faces[face_at[0]], &second = faces[face_at[1]];
            const float cosine = glm::dot(first.n, second.n);
            if (std::abs(cosine) > 0.4f || first.w[k_at[0]] == second.w[k_at[1]]) continue;
            if (std::abs(first.n.z) > 0.001f || std::abs(second.n.z) > 0.001f) continue;
            const glm::vec3 normal = glm::normalize(first.n + second.n);
            WallBevel pair[2]{};
            // Use the narrower face to size both sides of a post. Leave very thin trim alone.
            float width = rail_width;
            for (int side = 0; side < 2; ++side) {
                const auto& face = faces[face_at[side]];
                const auto opposite = face.w[(k_at[side] + 2) % 3];
                width = std::min(width, 0.09f * glm::length(glm::vec2(welded[opposite] - welded[lo])));
            }
            if (width < 0.05f) continue;
            bool fits = true;
            for (int side = 0; side < 2; ++side) {
                const auto index = face_at[side];
                const Face& face = faces[index];
                for (int j = 0; j < 3; ++j) {
                    if (glm::dot(normal_at(index, face.w[j]), face.n) < 0.9999f ||
                        edges[edge_of[index * 3 + static_cast<std::uint32_t>(j)]].curved) fits = false;
                }
                const int k = k_at[side];
                const glm::vec3 ac = welded[face.w[(k + 2) % 3]] - welded[face.w[k]];
                // The opposite vertex must be behind the other wall. Reject inside corners and thin slivers.
                const glm::vec3 along = welded[face.w[(k + 1) % 3]] - welded[face.w[k]];
                if (glm::dot(ac, faces[face_at[1 - side]].n) >= -width ||
                    glm::dot(glm::cross(along, ac), face.n) >= 0.0f) {
                    fits = false;
                    break;
                }
                const float fraction = width / glm::length(glm::vec2(ac));
                const float apex = ac.z / along.z;
                // Both rail samples must lie strictly inside ABC (positive barycentric weights).
                if (!(fraction * std::max(apex, 1.0f - apex) < end_fraction * 0.95f)) fits = false;
                pair[side] = {k, normal, fraction, apex, inset * (width / rail_width)};
            }
            if (!fits) continue;
            for (int side = 0; side < 2; ++side) bevels.emplace(face_at[side], pair[side]);
            ++stats.beveled_edges;
        }
    }

    // Each terrain mesh again, its ground triangles cut up.
    zone.draw_terrain.resize(zone.terrain.size());
    zone.draw_terrain_source.resize(zone.terrain.size());
    if (options.levels) {
        zone.draw_terrain_levels.resize(zone.terrain.size());
        zone.draw_terrain_error.resize(zone.terrain.size());
    }
    // One terrain mesh: it writes only that mesh's own vectors and reads the rest, so threads can share the meshes.
    auto cut_mesh = [&](std::size_t mi, CutScratch& scratch, GroundRefineStats& tally) {
        Cut& cut = scratch.cut;
        const Mesh& mesh = zone.terrain[mi];
        Mesh& out = zone.draw_terrain[mi];
        auto& source = zone.draw_terrain_source[mi];
        out.name = mesh.name;
        out.materials = mesh.materials;
        out.front_ccw = mesh.front_ccw;
        out.heightmap_terrain = mesh.heightmap_terrain;
        scratch.shared.start(out.vertices);
        scratch.own.assign(mesh.vertices.size(), kNone);
        // Vertex `index` of the file's, taken over the first time a triangle left alone uses it. A damaged index stays
        // out of range.
        auto own_vertex = [&](std::uint32_t index) {
            if (index >= mesh.vertices.size()) return kNone;
            std::uint32_t& at = scratch.own[index];
            if (at == kNone) {
                at = static_cast<std::uint32_t>(out.vertices.size());
                out.vertices.push_back(mesh.vertices[index]);
            }
            return at;
        };
        out.indices.reserve(mesh.indices.size());
        source.reserve(mesh.indices.size() / 3);
        auto* levels = options.levels ? &zone.draw_terrain_levels[mi] : nullptr;
        auto* error = options.levels ? &zone.draw_terrain_error[mi] : nullptr;
        if (error) error->assign(mesh.indices.size() / 3, {});
        for (const MeshPart& part : mesh.parts) {
            MeshPart np = part;
            np.first_index = static_cast<std::uint32_t>(out.indices.size());
            if (levels)
                for (Zone::GroundLevel& level : *levels) {
                    MeshPart lp = part;
                    lp.first_index = static_cast<std::uint32_t>(level.indices.size());
                    level.parts.push_back(lp);
                }
            const std::size_t end = std::min<std::size_t>(std::size_t{part.first_index} + part.index_count, mesh.indices.size());
            for (std::size_t i = part.first_index; i + 3 <= end; i += 3) {
                const auto tri = static_cast<std::uint32_t>(i / 3);
                const std::int32_t fi = face_of[mi][tri];
                if (fi < 0) { // left alone: the same at every level
                    const std::array<std::uint32_t, 3> own{own_vertex(mesh.indices[i]), own_vertex(mesh.indices[i + 1]),
                                                           own_vertex(mesh.indices[i + 2])};
                    out.indices.insert(out.indices.end(), own.begin(), own.end());
                    source.push_back(tri);
                    if (levels)
                        for (Zone::GroundLevel& level : *levels) {
                            level.indices.insert(level.indices.end(), own.begin(), own.end());
                            level.source.push_back(tri);
                        }
                    continue;
                }
                const Face& f = faces[static_cast<std::size_t>(fi)];
                const Vertex* v[3];
                for (int k = 0; k < 3; ++k) v[k] = &mesh.vertices[mesh.indices[i + static_cast<std::size_t>(k)]];
                const glm::vec3* n = &corner_n[static_cast<std::size_t>(fi) * 3];
                // The edges in the triangle's order, corner k to k + 1, with their control points that way round.
                std::array<const Edge*, 3> e{};
                glm::vec3 c[3][2];
                std::uint32_t segments = 1;
                for (int k = 0; k < 3; ++k) {
                    const std::uint32_t a = f.w[k], b = f.w[(k + 1) % 3];
                    e[k] = &edges[edge_of[static_cast<std::size_t>(fi) * 3 + static_cast<std::size_t>(k)]];
                    cut.from_low[static_cast<std::size_t>(k)] = a < b;
                    c[k][0] = a < b ? e[k]->c0 : e[k]->c1;
                    c[k][1] = a < b ? e[k]->c1 : e[k]->c0;
                    segments = std::max(segments, e[k]->segments);
                }
                const glm::vec3 P[3] = {welded[f.w[0]], welded[f.w[1]], welded[f.w[2]]};
                // The PN centre point: the edges' control points' mean, moved half as far again from the corners'.
                const glm::vec3 mid = (c[0][0] + c[0][1] + c[1][0] + c[1][1] + c[2][0] + c[2][1]) / 6.0f;
                const glm::vec3 centre = mid + (mid - (P[0] + P[1] + P[2]) / 3.0f) * 0.5f;
                const float bulge = distance_to_plane(centre, P[0], f.n);
                if (bulge > tolerance)
                    segments = std::max(segments, segments_at_least(std::sqrt(bulge / tolerance), max_segments));
                const auto bevel_it = bevels.empty() ? bevels.end() : bevels.find(static_cast<std::uint32_t>(fi));
                cut.segments = segments;
                for (auto& rim : cut.rim) rim.clear();
                cut.inner.clear();
                cut.points.clear();
                // The corner or sample `nv`: the vertex a neighbour made, where it is the same in every byte.
                auto add_vertex = [&](const Vertex& nv) {
                    cut.points.push_back(scratch.shared.add(nv));
                    return cut.points.back();
                };
                // The triangle at level 0 from the points in `cut`, and at the coarser levels from a part of them.
                auto emit_levels = [&] {
                    emit_cut(cut, level_cut(segments, e, 0), tri, out.indices, source, tally.triangles);
                    if (!levels) return;
                    for (std::size_t l = 0; l < Zone::kCoarseGround; ++l) {
                        const LevelCut coarse = level_cut(segments, e, l + 1);
                        Zone::GroundLevel& level = (*levels)[l];
                        const std::size_t from = level.indices.size();
                        emit_cut(cut, coarse, tri, level.indices, level.source, tally.coarse_triangles[l]);
                        (*error)[tri][l] =
                            level_distance(out.vertices, cut.points, std::span(level.indices).subspan(from));
                    }
                };
                if (segments == 1 && bevel_it == bevels.end()) { // flat: the file's own triangle, with the smoothed normals
                    std::uint32_t corner[3];
                    for (int k = 0; k < 3; ++k) {
                        Vertex nv = *v[k];
                        nv.position = P[k];
                        nv.normal = n[k];
                        corner[k] = add_vertex(nv);
                    }
                    for (int k = 0; k < 3; ++k) cut.rim[static_cast<std::size_t>(k)] = {corner[k], corner[(k + 1) % 3]};
                    emit_levels();
                    continue;
                }
                const std::uint32_t S = segments;
                auto make_vertex = [&](float wa, float wb, float wc, const glm::vec3& pos,
                                       const glm::vec3* normal = nullptr) {
                    Vertex nv;
                    nv.position = pos;
                    const glm::vec3 nn = wa * n[0] + wb * n[1] + wc * n[2];
                    const float len = glm::length(nn);
                    nv.normal = normal ? *normal : len > 1e-6f ? nn / len : f.n;
                    nv.uv = wa * v[0]->uv + wb * v[1]->uv + wc * v[2]->uv;
                    nv.uv2 = wa * v[0]->uv2 + wb * v[1]->uv2 + wc * v[2]->uv2;
                    nv.color = lerp_color(v[0]->color, v[1]->color, v[2]->color, wa, wb, wc);
                    nv.color2 = lerp_color(v[0]->color2, v[1]->color2, v[2]->color2, wa, wb, wc);
                    const glm::vec3 flat = wa * P[0] + wb * P[1] + wc * P[2];
                    tally.max_offset = std::max(tally.max_offset, glm::length(pos - flat));
                    return add_vertex(nv);
                };
                // The PN patch at weights (u, s, t) on corners 0, 1, 2.
                auto patch = [&](float u, float s, float t) {
                    return u * u * u * P[0] + s * s * s * P[1] + t * t * t * P[2] +
                           3.0f * (u * u * s * c[0][0] + u * s * s * c[0][1] + s * s * t * c[1][0] + s * t * t * c[1][1] +
                                   t * t * u * c[2][0] + t * u * u * c[2][1]) +
                           6.0f * u * s * t * centre;
                };
                if (bevel_it != bevels.end()) {
                    const WallBevel& bevel = bevel_it->second;
                    const int a = bevel.k, b = (a + 1) % 3, apex = (a + 2) % 3;
                    const auto corner = [&](int j) {
                        return make_vertex(j == 0 ? 1.f : 0.f, j == 1 ? 1.f : 0.f, j == 2 ? 1.f : 0.f, P[j]);
                    };
                    const auto ia = corner(a);
                    const auto ib = corner(b);
                    const auto ic = corner(apex);
                    std::uint32_t seam[2], rail[2];
                    for (int j = 0; j < 2; ++j) {
                        const float t = j == 0 ? end_fraction : 1.0f - end_fraction;
                        float w[3]{};
                        w[a] = j == 0 ? 1.0f - end_fraction : end_fraction;
                        w[b] = t;
                        // Both faces evaluate the seam in the same order, even with fused multiply-add.
                        const int lo = f.w[a] < f.w[b] ? a : b, hi = lo == a ? b : a;
                        const glm::vec3 pos = w[lo] * P[lo] + w[hi] * P[hi] - bevel.inset * bevel.normal;
                        seam[j] = make_vertex(w[0], w[1], w[2], pos, &bevel.normal);
                        w[apex] = bevel.rail_weight;
                        w[b] -= w[apex] * bevel.apex_t;
                        w[a] = 1.0f - w[b] - w[apex];
                        rail[j] = make_vertex(w[0], w[1], w[2], w[0] * P[0] + w[1] * P[1] + w[2] * P[2]);
                    }
                    // The same triangles at every level: a bevelled wall is flat, with nothing to coarsen.
                    auto emit_bevel = [&](std::vector<std::uint32_t>& indices, std::vector<std::uint32_t>& from,
                                          std::size_t& count) {
                        const std::uint32_t tris[][3] = {
                            {ia, seam[0], rail[0]},      {seam[0], seam[1], rail[1]}, {seam[0], rail[1], rail[0]},
                            {seam[1], ib, rail[1]},      {ia, rail[0], ic},           {rail[0], rail[1], ic},
                            {rail[1], ib, ic}};
                        for (const auto& t : tris) {
                            if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) continue;
                            indices.insert(indices.end(), std::begin(t), std::end(t));
                            from.push_back(tri);
                            ++count;
                        }
                    };
                    emit_bevel(out.indices, source, tally.triangles);
                    if (levels)
                        for (std::size_t l = 0; l < Zone::kCoarseGround; ++l)
                            emit_bevel((*levels)[l].indices, (*levels)[l].source, tally.coarse_triangles[l]);
                    continue;
                }
                // The rim: the corners and each edge's own samples, corner k to k + 1. A sample is counted and
                // evaluated from the edge's lower welded corner, so the triangle on its other side makes the same
                // points bit for bit.
                std::uint32_t corner[3];
                for (int k = 0; k < 3; ++k)
                    corner[k] = make_vertex(k == 0 ? 1.0f : 0.0f, k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f, P[k]);
                for (int k = 0; k < 3; ++k) {
                    const int k1 = (k + 1) % 3;
                    auto& rim = cut.rim[static_cast<std::size_t>(k)];
                    const bool from_k = cut.from_low[static_cast<std::size_t>(k)];
                    const int lo_k = from_k ? k : k1, hi_k = from_k ? k1 : k;
                    const Edge& ed = *e[k];
                    const std::uint32_t m = ed.segments;
                    rim.push_back(corner[k]);
                    for (std::uint32_t r = 1; r < m; ++r) {
                        const std::uint32_t sample = from_k ? r : m - r;
                        const float tt = static_cast<float>(sample) / static_cast<float>(m);
                        float w[3] = {0.0f, 0.0f, 0.0f};
                        w[lo_k] = 1.0f - tt;
                        w[hi_k] = tt;
                        rim.push_back(make_vertex(w[0], w[1], w[2], bezier(P[lo_k], ed.c0, ed.c1, P[hi_k], tt)));
                    }
                    rim.push_back(corner[k1]);
                }
                // The inside: a grid of q segments a side over the points whose weights (out of S) are all at least
                // 1; for S = 2, the centre alone, which no level uses where all sides have two segments.
                const std::uint32_t q = grid_side(S);
                const float inv = 1.0f / static_cast<float>(S);
                const bool no_centre =
                    S == 2 && std::ranges::all_of(e, [](const Edge* edge) { return edge->segments == 2; });
                if (!no_centre) cut.inner.assign(static_cast<std::size_t>(q + 1) * (q + 1), 0);
                if (no_centre) {
                    // Four triangles between the corners and the sides' middles.
                } else if (S == 2) {
                    const float third = 1.0f / 3.0f;
                    cut.inner[0] = make_vertex(third, third, third, patch(third, third, third));
                } else {
                    for (std::uint32_t cc = 0; cc <= q; ++cc)
                        for (std::uint32_t b = 0; b + cc <= q; ++b) {
                            const float u = static_cast<float>(q - b - cc + 1) * inv, s = static_cast<float>(b + 1) * inv,
                                        t = static_cast<float>(cc + 1) * inv;
                            const std::size_t at = static_cast<std::size_t>(cc) * (q + 1) + b;
                            cut.inner[at] = make_vertex(u, s, t, patch(u, s, t));
                        }
                }
                emit_levels();
            }
            np.index_count = static_cast<std::uint32_t>(out.indices.size()) - np.first_index;
            out.parts.push_back(np);
            if (levels)
                for (Zone::GroundLevel& level : *levels) {
                    MeshPart& lp = level.parts.back();
                    lp.index_count = static_cast<std::uint32_t>(level.indices.size()) - lp.first_index;
                }
        }
        // These grew unreserved; the zone keeps them until the load is done.
        out.vertices.shrink_to_fit();
        out.indices.shrink_to_fit();
        source.shrink_to_fit();
        if (levels)
            for (Zone::GroundLevel& level : *levels) {
                level.indices.shrink_to_fit();
                level.source.shrink_to_fit();
            }
    };
    std::mutex sum;
    pool.parallel_for(zone.terrain.size(), kMeshesATurn, [&](std::size_t begin, std::size_t end) {
        CutScratch scratch;
        GroundRefineStats tally;
        for (std::size_t mi = begin; mi < end; ++mi) cut_mesh(mi, scratch, tally);
        const std::lock_guard lock(sum);
        stats.triangles += tally.triangles;
        for (std::size_t l = 0; l < Zone::kCoarseGround; ++l) stats.coarse_triangles[l] += tally.coarse_triangles[l];
        stats.max_offset = std::max(stats.max_offset, tally.max_offset);
    });
    if (options.levels)
        log::debug("smoothed ground levels: {} triangles at level 0, {} at level 1, {} at level 2", stats.triangles,
                   stats.coarse_triangles[0], stats.coarse_triangles[1]);
    return stats;
}

} // namespace hailstone::assets
