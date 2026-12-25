#include "assets/zone_flora.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <sstream>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "assets/flora.h"
#include "assets/ground_refine.h"
#include "assets/pfs.h"
#include "assets/texture.h"
#include "assets/zone.h"
#include "assets/zone_fires.h"
#include "core/ascii_case.h"
#include "core/float_chars.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/profile.h"

namespace hailstone::assets {

namespace {

std::vector<std::string_view> words(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        std::size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '\r') ++i;
        if (i > start) out.push_back(line.substr(start, i - start));
    }
    return out;
}

bool number(std::string_view s, float& out) {
    float v = 0.0f;
    auto r = float_from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

// The file name of a material's texture: a frame renamed "<archive>/<file>" (wld_zone.cpp use_own_textures) is
// <file>.
std::string_view texture_of(const Material& m) {
    if (m.frames.empty()) return {};
    std::string_view f = m.frames.front();
    if (auto slash = f.find_last_of('/'); slash != std::string_view::npos) f = f.substr(slash + 1);
    return f;
}

float unit(MsvcRand& rand) { return static_cast<float>(rand()) / 32767.0f; }

// The zone's terrain seen from below: whether any of its triangles lies over a point (a dungeon's ceiling, a roof, a
// bridge, an overhang), and the placed objects' opaque surfaces low over it (a crate, a tent; CoverGrid::kObjectReach),
// so grass still grows under a tree's crown; not the surfaces never drawn (BlendMode::Invisible: the outdoor zones'
// collision ceiling some 750 units up and their invisible cloud layers) or that only glow (Additive).
bool casts_cover(const Material& m) { return m.blend != BlendMode::Invisible && m.blend != BlendMode::Additive; }

// A vertex past this many units from the origin is a damaged mesh's, not ground: the classic and EQG zones lie
// within some +-20,000 units. Such a triangle (or a non-finite one) neither grows plants nor covers any; it would
// otherwise reach the float-to-int casts below as NaN or split into a million pieces.
constexpr float kMaxFloraCoord = 100000.0f;

bool sane_position(const glm::vec3& p) {
    return std::abs(p.x) <= kMaxFloraCoord && std::abs(p.y) <= kMaxFloraCoord && std::abs(p.z) <= kMaxFloraCoord;
}

// The terrain as drawn: the smoothed ground's (assets/ground_refine.h) when the zone has it.
const std::vector<Mesh>& drawn_terrain(const Zone& zone) {
    require_drawn_ground(zone);
    return zone.draw_terrain.size() == zone.terrain.size() ? zone.draw_terrain : zone.terrain;
}

// Whether plants may grow on a surface of this blend: solid ground, opaque or cut out. Not on one that is never drawn
// (the invisible collision floors and ceilings), nor on a translucent one (the classic water and its falls).
bool grows_on(BlendMode blend) { return blend == BlendMode::Opaque || blend == BlendMode::Masked; }

// The unit normal of the triangle a b c, on the side its vertex normals name (the lit side), whatever the winding, and
// twice its area in `len`; nullopt for a triangle that has no area or is steeper than `min_up` (the cosine).
std::optional<glm::vec3> level_normal(const Vertex& a, const Vertex& b, const Vertex& c, float min_up, float& len) {
    if (!sane_position(a.position) || !sane_position(b.position) || !sane_position(c.position)) return std::nullopt;
    glm::vec3 n = glm::cross(b.position - a.position, c.position - a.position);
    len = glm::length(n);
    if (!(len > 1e-6f)) return std::nullopt;
    n /= len;
    if (glm::dot(n, a.normal + b.normal + c.normal) < 0.0f) n = -n;
    if (n.z < min_up) return std::nullopt;
    return n;
}

// Appends a part's triangles (3 corners each), through `transform` when given; one with an index out of range is left
// out.
void part_triangles(const Mesh& mesh, const MeshPart& part, const glm::mat4* transform, std::vector<glm::vec3>& out) {
    const std::size_t end = std::min<std::size_t>(std::size_t{part.first_index} + part.index_count, mesh.indices.size());
    for (std::size_t i = part.first_index; i + 3 <= end; i += 3) {
        const std::uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        if (a >= mesh.vertices.size() || b >= mesh.vertices.size() || c >= mesh.vertices.size()) continue;
        for (const std::uint32_t v : {a, b, c}) {
            const glm::vec3& at = mesh.vertices[v].position;
            out.push_back(transform ? glm::vec3(*transform * glm::vec4(at, 1.0f)) : at);
        }
    }
}

// Where each vertex of a mesh stands in a shared list of corners: put there the first time a kept triangle uses it.
class MeshCorners {
public:
    void start(std::size_t vertices) { place_.assign(vertices, kNone); }
    // `make()` appends the corner and returns its number.
    template <class Make>
    std::uint32_t at(std::uint32_t vertex, Make&& make) {
        std::uint32_t& place = place_[vertex];
        if (place == kNone) place = make();
        return place;
    }

private:
    static constexpr std::uint32_t kNone = 0xffffffffu;
    std::vector<std::uint32_t> place_;
};

// The drawn ground at a spot: its height and its rise per unit east and north.
struct GroundHit {
    float z = 0.0f;
    glm::vec2 slope{0.0f};
};

class CoverGrid {
public:
    CoverGrid(const Zone& zone, float terrain_reach) : terrain_reach_(terrain_reach) {
        glm::vec2 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
        // Keeps a triangle whose corners are not refused by the tests below, getting their numbers from `corner`.
        auto push = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, bool object, bool ground,
                        auto&& corner) {
            if (!sane_position(a) || !sane_position(b) || !sane_position(c)) return; // NaN too
            const float area2 = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            if (std::abs(area2) < 1e-4f) return; // a wall seen from above covers nothing
            if (corners_.size() + 3 > kCornerMask) return;
            const std::array<std::uint32_t, 3> at = corner();
            Tri t;
            t.corner[0] = at[0] | (object ? kObjectBit : 0u) | (ground ? kGroundBit : 0u);
            t.corner[1] = at[1];
            t.corner[2] = at[2];
            tris_.push_back(t);
            for (const auto& q : {a, b, c}) {
                lo = glm::min(lo, glm::vec2(q));
                hi = glm::max(hi, glm::vec2(q));
            }
        };
        // The drawn ground, which the plants stand on: the flat terrain lies up to the smoothing's offset over it.
        // Within `terrain_reach` over a spot (ZoneFloraRules::terrain_cover).
        const std::vector<Mesh>& terrain = drawn_terrain(zone);
        std::size_t tri_count = 0;
        for (const auto& mesh : terrain)
            for (const auto& part : mesh.parts) {
                if (part.material >= mesh.materials.size() || !casts_cover(mesh.materials[part.material])) continue;
                tri_count += std::min<std::size_t>(part.index_count, mesh.indices.size()) / 3;
            }
        tris_.reserve(tri_count);
        auto own_corner = [&](const glm::vec3& p) {
            corners_.push_back(p);
            return static_cast<std::uint32_t>(corners_.size() - 1);
        };
        for (const auto& mesh : terrain) {
            MeshCorners shared;
            shared.start(mesh.vertices.size());
            for (const auto& part : mesh.parts) {
                if (part.material >= mesh.materials.size()) continue;
                const Material& m = mesh.materials[part.material];
                if (!casts_cover(m)) continue;
                const std::size_t end =
                    std::min<std::size_t>(std::size_t{part.first_index} + part.index_count, mesh.indices.size());
                for (std::size_t i = part.first_index; i + 3 <= end; i += 3) {
                    const std::uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
                    if (a >= mesh.vertices.size() || b >= mesh.vertices.size() || c >= mesh.vertices.size()) continue;
                    const glm::vec3 &pa = mesh.vertices[a].position, &pb = mesh.vertices[b].position,
                                    &pc = mesh.vertices[c].position;
                    push(pa, pb, pc, false, grows_on(m.blend), [&] {
                        return std::array<std::uint32_t, 3>{
                            shared.at(a, [&] { return own_corner(pa); }),
                            shared.at(b, [&] { return own_corner(pb); }),
                            shared.at(c, [&] { return own_corner(pc); })};
                    });
                }
            }
        }
        std::vector<glm::vec3> drawn, surfaces, cover;
        // The placed objects as drawn (append_object_cover): a small, low fire its whole footprint, anything else its
        // opaque surfaces within kObjectReach over the ground, so a tree's canopy and its cut-out leaves leave the
        // grass under it; a plant none.
        // Each actor's mesh and kind, looked up once: a zone places the same tree or rock hundreds of times.
        struct Actor {
            const Mesh* mesh = nullptr;
            bool plant = false, fire = false;
        };
        std::unordered_map<std::string_view, Actor> actors;
        for (const auto& placement : zone.placements) {
            auto [known, fresh] = actors.try_emplace(placement.actor);
            Actor& actor = known->second;
            if (fresh) {
                if (auto found = zone.draw_objects.find(placement.actor); found != zone.draw_objects.end())
                    actor.mesh = &found->second;
                else if (auto obj = zone.objects.find(placement.actor); obj != zone.objects.end())
                    actor.mesh = &obj->second;
                if (actor.mesh) {
                    actor.plant = is_plant(placement.actor, *actor.mesh);
                    actor.fire = !actor.plant && is_fire_object(placement.actor, *actor.mesh);
                }
            }
            if (!actor.mesh || actor.plant) continue; // the grass grows under a bush, a sapling
            drawn.clear();
            surfaces.clear();
            cover.clear();
            if (actor.fire) cover_triangles(*actor.mesh, &placement.transform, false, drawn); // only for its size
            cover_triangles(*actor.mesh, &placement.transform, true, surfaces);
            append_object_cover(drawn, surfaces, actor.fire, cover);
            for (std::size_t i = 0; i + 3 <= cover.size(); i += 3) {
                const glm::vec3 &a = cover[i], &b = cover[i + 1], &c = cover[i + 2];
                push(a, b, c, true, false, [&] {
                    return std::array<std::uint32_t, 3>{own_corner(a), own_corner(b), own_corner(c)};
                });
            }
        }
        if (tris_.empty()) return;
        origin_ = lo;
        nx_ = std::min<std::int32_t>(static_cast<std::int32_t>((hi.x - lo.x) / kCell) + 1, 4096);
        ny_ = std::min<std::int32_t>(static_cast<std::int32_t>((hi.y - lo.y) / kCell) + 1, 4096);
        struct Span {
            std::int32_t x0, x1, y0, y1;
        };
        auto span_of = [&](const Tri& t) {
            const Seen s = seen(t);
            glm::vec2 a = glm::min(glm::min(glm::vec2(s.a), glm::vec2(s.b)), glm::vec2(s.c));
            glm::vec2 b = glm::max(glm::max(glm::vec2(s.a), glm::vec2(s.b)), glm::vec2(s.c));
            return Span{cell(a.x - origin_.x, nx_), cell(b.x - origin_.x, nx_), cell(a.y - origin_.y, ny_),
                        cell(b.y - origin_.y, ny_)};
        };
        // A triangle over more than kBigCells cells (a sea floor across the zone) is kept apart and tested at every
        // point, as collision.cpp's big_; the cells hold at most kMaxRefs references in all. A triangle past either
        // bound (a damaged mesh's, or a zone far larger than any yet) is no cover, so plants may grow under it; nor
        // does a coarser level's plant find it as its ground (ground_at), which is why dropped ground warns.
        std::vector<std::uint32_t> counts(static_cast<std::size_t>(nx_) * static_cast<std::size_t>(ny_) + 1, 0);
        std::vector<std::uint8_t> where(tris_.size(), 0); // 0 the grid, 1 big_, 2 dropped
        std::uint64_t total = 0;
        std::size_t dropped = 0, dropped_ground = 0;
        for (std::size_t i = 0; i < tris_.size(); ++i) {
            const Span s = span_of(tris_[i]);
            const std::uint64_t cells = std::uint64_t(s.x1 - s.x0 + 1) * std::uint64_t(s.y1 - s.y0 + 1);
            if (cells > kBigCells) {
                if (big_.size() < kMaxBig) {
                    big_.push_back(static_cast<std::uint32_t>(i));
                    where[i] = 1;
                } else {
                    where[i] = 2;
                    ++dropped;
                    if (seen(tris_[i]).ground) ++dropped_ground;
                }
                continue;
            }
            if (total + cells > kMaxRefs) {
                where[i] = 2;
                ++dropped;
                if (seen(tris_[i]).ground) ++dropped_ground;
                continue;
            }
            total += cells;
            for (std::int32_t y = s.y0; y <= s.y1; ++y)
                for (std::int32_t x = s.x0; x <= s.x1; ++x) ++counts[index_of(x, y) + 1];
        }
        if (dropped > 0) log::debug("{}: zone flora: {} triangles too large to tell cover by", zone.name, dropped);
        if (dropped_ground > 0)
            log::warn("{}: zone flora: {} triangles of the ground too many to look up: grass may be missing there",
                      zone.name, dropped_ground);
        for (std::size_t c = 1; c < counts.size(); ++c) counts[c] += counts[c - 1]; // at most kMaxRefs: no wrap
        start_ = counts;
        index_.resize(counts.back());
        for (std::uint32_t i = 0; i < tris_.size(); ++i) {
            if (where[i] != 0) continue;
            const Span s = span_of(tris_[i]);
            for (std::int32_t y = s.y0; y <= s.y1; ++y)
                for (std::int32_t x = s.x0; x <= s.x1; ++x) index_[counts[index_of(x, y)]++] = i;
        }
    }

    // Whether a triangle lies over `p` (straight up) by more than its clearance and within its reach (and within
    // `below`): the terrain's when `terrain`, the placed objects' when `objects`.
    bool covered(const glm::vec3& p, bool terrain = true, bool objects = true,
                 float below = std::numeric_limits<float>::infinity()) const {
        if (tris_.empty()) return false;
        const auto counts = [&](const Tri& t) {
            const Seen s = seen(t);
            return (s.object ? objects : terrain) &&
                   covers_from_above(s.a, s.b, s.c, p, s.object ? kObjectClearance : kClearance,
                                     std::min(s.object ? kObjectReach : terrain_reach_, below));
        };
        const std::size_t c = index_of(cell(p.x - origin_.x, nx_), cell(p.y - origin_.y, ny_));
        for (std::uint32_t k = start_[c]; k < start_[c + 1]; ++k)
            if (counts(tris_[index_[k]])) return true;
        for (std::uint32_t t : big_)
            if (counts(tris_[t])) return true;
        return false;
    }

    // The drawn ground that grows plants at `p`'s spot, no more than `margin` above or below `p`, and of several the
    // nearest its height: not a bridge, a cave's floor or an overhang farther off. `min_up`: the cosine of the steepest
    // ground that grows plants (either side up: told here, for the few triangles hit, not for all at load).
    std::optional<GroundHit> ground_at(const glm::vec3& p, float margin, float min_up) const {
        std::optional<GroundHit> best;
        if (tris_.empty()) return best;
        float gap = margin;
        const auto test = [&](const Tri& t) {
            const Seen s = seen(t);
            if (!s.ground) return;
            const glm::vec3 &a = s.a, &b = s.b, &c = s.c;
            if (std::min({a.z, b.z, c.z}) - p.z > gap || p.z - std::max({a.z, b.z, c.z}) > gap) return;
            const float d = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            const float u = ((p.x - a.x) * (c.y - a.y) - (c.x - a.x) * (p.y - a.y)) / d;
            const float v = ((b.x - a.x) * (p.y - a.y) - (p.x - a.x) * (b.y - a.y)) / d;
            // A spot on an edge two triangles share is in one of them at least, whatever the rounding.
            if (u < -kOnEdge || v < -kOnEdge || u + v > 1.0f + kOnEdge) return;
            const float z = a.z + (b.z - a.z) * u + (c.z - a.z) * v;
            if (std::abs(z - p.z) > gap) return;
            const glm::vec3 n = glm::cross(b - a, c - a);
            if (std::abs(n.z) < min_up * glm::length(n)) return;
            gap = std::abs(z - p.z);
            best = GroundHit{z, std::abs(n.z) > 1e-6f ? glm::vec2(-n.x / n.z, -n.y / n.z) : glm::vec2(0.0f)};
        };
        const std::size_t cell_at = index_of(cell(p.x - origin_.x, nx_), cell(p.y - origin_.y, ny_));
        for (std::uint32_t k = start_[cell_at]; k < start_[cell_at + 1]; ++k) test(tris_[index_[k]]);
        for (std::uint32_t t : big_) test(tris_[t]);
        return best;
    }

private:
    static constexpr float kCell = 64.0f;
    static constexpr float kOnEdge = 1e-3f; // of a triangle's side (barycentric)
    // The ground's own triangle, and a decal on it, are not cover; a floor laid a unit over the grass (Plane of
    // Knowledge's brick tiles over its KATTAGRASSBLUR) is.
    static constexpr float kClearance = 0.25f;
    static constexpr float kObjectReach = kObjectCoverReach, kObjectClearance = kObjectCoverClearance;
    static constexpr std::uint64_t kBigCells = 1024;      // 2,048 units a side
    static constexpr std::size_t kMaxBig = 256;
    static constexpr std::uint64_t kMaxRefs = 1u << 24;  // 64 MB of references
    static constexpr std::uint32_t kObjectBit = 1u << 31;
    static constexpr std::uint32_t kGroundBit = 1u << 30; // the drawn ground's, of a surface that grows plants
    static constexpr std::uint32_t kCornerMask = kGroundBit - 1;
    // A triangle by the numbers of its corners in corners_; the flags in corner[0]: an object's (or its footprint's)
    // and the drawn ground's.
    struct Tri {
        std::uint32_t corner[3];
    };
    static_assert(sizeof(Tri) == 12);
    struct Seen {
        const glm::vec3 &a, &b, &c;
        bool object, ground;
    };
    Seen seen(const Tri& t) const {
        return Seen{corners_[t.corner[0] & kCornerMask], corners_[t.corner[1]], corners_[t.corner[2]],
                    (t.corner[0] & kObjectBit) != 0, (t.corner[0] & kGroundBit) != 0};
    }
    // The cell of offset `d` along an axis of `n` cells, clamped; a NaN is cell 0. Clamped as a float first: a float
    // out of int32's range cast to it is undefined.
    static std::int32_t cell(float d, std::int32_t n) {
        const float c = std::floor(d / kCell);
        if (!(c > 0.0f)) return 0;
        if (c >= static_cast<float>(n - 1)) return n - 1;
        return static_cast<std::int32_t>(c);
    }
    std::size_t index_of(std::int32_t x, std::int32_t y) const {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(x);
    }
    std::vector<Tri> tris_;
    std::vector<glm::vec3> corners_;
    float terrain_reach_ = 0.0f;
    glm::vec2 origin_{0.0f};
    std::int32_t nx_ = 0, ny_ = 0;
    std::vector<std::uint32_t> start_, index_, big_;
};

// A triangle's own sequence (Hailstone's own seed, so it grows the same plants at every load).
std::uint32_t triangle_seed(std::size_t mesh, std::size_t triangle) {
    return static_cast<std::uint32_t>(mesh) * 2654435761u ^ static_cast<std::uint32_t>(triangle) * 40503u ^
           0x5bd1e995u;
}
} // namespace

namespace {

// Reads `text`'s lines into `rules` in order; an include reads the named file's in its place.
void parse_into(ZoneFloraRules& rules, std::string_view text, std::vector<std::string>* errors,
                const ZoneFloraInclude& include, int depth, int& includes, std::string_view source) {
    std::size_t line_no = 0;
    auto fail = [&](std::string_view why) {
        if (errors)
            errors->push_back((source.empty() ? std::string() : std::string(source) + " ") + "line " +
                              std::to_string(line_no) + ": " + std::string(why));
    };
    while (!text.empty()) {
        ++line_no;
        std::size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (auto hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
        auto w = words(line);
        if (w.empty()) continue;
        if (iequals(w[0], "include") && w.size() == 2) {
            if (depth >= kMaxFloraIncludeDepth) { fail("include: nested too deep"); continue; }
            if (includes >= kMaxFloraIncludes) { fail("include: too many includes"); continue; }
            ++includes;
            std::optional<std::string> other = include ? include(w[1]) : std::nullopt;
            if (!other) { fail("include: no rules named " + std::string(w[1])); continue; }
            parse_into(rules, *other, errors, include, depth + 1, includes, w[1]);
        } else if (iequals(w[0], "donor") && w.size() == 2) {
            std::string donor = lower(w[1]);
            if (std::find(rules.donors.begin(), rules.donors.end(), donor) == rules.donors.end())
                rules.donors.push_back(std::move(donor));
        } else if (iequals(w[0], "max_slope") && w.size() == 2) {
            float v = 0.0f;
            if (!number(w[1], v)) { fail("max_slope: not a number"); continue; }
            rules.max_slope = std::clamp(v, 0.0f, 90.0f);
        } else if (iequals(w[0], "scale") && w.size() == 3) {
            float a = 0.0f, b = 0.0f;
            if (!number(w[1], a) || !number(w[2], b) || a <= 0.0f || b < a) { fail("scale: needs 0 < min <= max"); continue; }
            rules.min_scale = std::min(a, 100.0f);
            rules.max_scale = std::min(b, 100.0f);
        } else if (iequals(w[0], "lawn_height") && w.size() == 3) {
            float a = 0.0f, b = 0.0f;
            if (!number(w[1], a) || !number(w[2], b) || a <= 0.0f || b < a) { fail("lawn_height: needs 0 < min <= max"); continue; }
            rules.lawn_min = std::min(a, 50.0f);
            rules.lawn_max = std::min(b, 50.0f);
        } else if (iequals(w[0], "ground") && w.size() >= 3) {
            ZoneFloraRules::Ground g;
            g.texture = std::string(w[1]);
            if (!number(w[2], g.density) || g.density < 0.0f) { fail("ground: the density is not a number >= 0"); continue; }
            g.density = std::min(g.density, 1000.0f);
            bool ok = true;
            for (std::size_t i = 3; i < w.size(); ++i) {
                ZoneFloraRules::Kind k;
                std::string_view s = w[i];
                if (iequals(s, "+green") || iequals(s, "+greenish")) {
                    g.green_only = true;
                    g.greenish = iequals(s, "+greenish");
                    continue;
                }
                if (iequals(s, "lawn")) {
                    g.lawn = true;
                    continue;
                }
                if (auto colon = s.find(':'); colon != std::string_view::npos) {
                    if (!number(s.substr(colon + 1), k.weight) || k.weight < 0.0f) { ok = false; break; }
                    s = s.substr(0, colon);
                }
                k.definition = std::string(s);
                g.kinds.push_back(std::move(k));
            }
            if (!ok) { fail("ground: a kind's weight is not a number >= 0"); continue; }
            if (g.kinds.empty() && g.density > 0.0f) { fail("ground: a density but no kinds"); continue; }
            rules.ground.push_back(std::move(g));
        } else {
            fail("not understood");
        }
    }
}

} // namespace

ZoneFloraRules parse_zone_flora_rules(std::string_view text, std::vector<std::string>* errors,
                                      const ZoneFloraInclude& include) {
    ZoneFloraRules rules;
    int includes = 0;
    parse_into(rules, text, errors, include, 0, includes, {});
    return rules;
}

bool is_greenish_texel(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    const int R = r, G = g, B = b;
    return G >= 24 && G * 100 > R * 100 && G * 100 > B * 115;
}

bool is_green_texel(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    // Green clearly over red (not the olive of mud and moss-dark rock) and well over blue (not the classic water's
    // teal), and bright enough to tell (not a dungeon's near-black stone).
    const int R = r, G = g, B = b;
    return G >= 32 && G * 100 > R * 106 && G * 100 > B * 125;
}

struct ZoneFloraGrower::Data {
    struct Corner {
        glm::vec3 p;
        glm::vec2 uv;
    };
    static_assert(sizeof(Corner) == 20);
    // A piece by the numbers of its corners in `corners`, with its seed, size, margin, rule and texture.
    struct Stored {
        std::uint32_t corner[3];
        std::uint32_t seed;
        float area, margin;
        std::uint16_t texture, rule;
    };
    static_assert(sizeof(Stored) == 28);
    // A ground rule's kinds as definition indices with their running weight.
    struct Pick {
        std::vector<std::pair<float, std::uint32_t>> cumulative;
        float total = 0.0f;
    };
    ZoneFloraRules rules;
    std::vector<eqg::FloraDefinition> definitions;
    std::vector<Pick> picks;
    // A ground texture as +green and the tint read it: level 0 scaled down to at most kSampleSize a side, as
    // 0x00BBGGRR; empty when it could not be read.
    struct Ground {
        std::vector<std::uint32_t> rgb;
        std::uint32_t width = 0, height = 0;
        std::optional<std::uint32_t> at(glm::vec2 uv) const {
            if (rgb.empty()) return std::nullopt;
            auto wrap = [](float f, std::uint32_t n) {
                if (!std::isfinite(f)) return 0u; // a damaged mesh's UV: the cast below would be undefined
                const float t = f - std::floor(f);
                return std::min(static_cast<std::uint32_t>(t * static_cast<float>(n)), n - 1);
            };
            return rgb[std::size_t{wrap(uv.y, height)} * width + wrap(uv.x, width)];
        }
    };
    static constexpr std::uint32_t kSampleSize = 128;
    std::vector<std::string> textures;
    std::vector<Ground> grounds; // by texture
    std::vector<Corner> corners;
    std::vector<Stored> pieces;
    // Put together from the two.
    Piece piece(std::size_t i) const {
        const Stored& s = pieces[i];
        Piece out;
        for (int k = 0; k < 3; ++k) {
            out.p[k] = corners[s.corner[k]].p;
            out.uv[k] = corners[s.corner[k]].uv;
        }
        out.seed = s.seed;
        out.texture = s.texture;
        out.rule = s.rule;
        out.area = s.area;
        out.margin = s.margin;
        return out;
    }
    std::size_t level = 0;
    float min_up = 0.0f; // the cosine of rules.max_slope
    mutable std::atomic<std::size_t> snapped{0}, missed{0}; // FloraGroundTally
    std::size_t zone_pieces = 0; // the land's pieces follow the zone's, in the bins too
    std::vector<glm::vec2> tiles;
    std::vector<std::uint32_t> tile_start, tile_tris; // tile t's triangles: tile_tris[tile_start[t] .. tile_start[t+1])
    ZoneRegions regions;
    std::optional<CoverGrid> cover;
};

namespace {

// A triangle larger than a quarter tile is split into four (by its edges' midpoints), again until it is not: a tile
// then walks only the plants of the ground near it, not every plant of a sea floor's one triangle across the zone.
constexpr float kMaxGrowArea = kZoneFloraTile * kZoneFloraTile / 4.0f;
constexpr int kMaxSplits = 10; // 4^10 pieces at most, for a damaged mesh's triangle across the world
// The most tiles one piece is binned into (its bounds with the lawn's margin): a piece is at most kMaxGrowArea, so
// only a sliver comes near (a diagonal one 2,000 units long touches some 256); past this, only a damaged mesh's.
constexpr std::uint64_t kMaxPieceTiles = 1024;
// The most references the grower's tiles hold in all: 64 MB, some ten times the densest zone's pieces (kMaxFloraPieces
// at a few tiles each).
constexpr std::uint64_t kMaxBinRefs = std::uint64_t{1} << 24;

// How many pieces add_split makes of a triangle of `area`.
std::size_t split_count(float area) {
    std::size_t n = 1;
    for (int depth = 0; area > kMaxGrowArea && depth < kMaxSplits; ++depth) {
        area *= 0.25f;
        n *= 4;
    }
    return n;
}

void add_split(std::vector<ZoneFloraGrower::Data::Corner>& corners, std::vector<ZoneFloraGrower::Data::Stored>& out,
               const ZoneFloraGrower::Data::Stored& t, int depth, std::size_t limit) {
    if (out.size() >= limit) return;
    if (t.area <= kMaxGrowArea || depth >= kMaxSplits) {
        out.push_back(t);
        return;
    }
    // Copied out first: adding the midpoints moves `corners`.
    const ZoneFloraGrower::Data::Corner c[3] = {corners[t.corner[0]], corners[t.corner[1]], corners[t.corner[2]]};
    ZoneFloraGrower::Data::Corner mid[3];
    for (int k = 0; k < 3; ++k) {
        mid[k].p = (c[k].p + c[(k + 1) % 3].p) * 0.5f;
        mid[k].uv = (c[k].uv + c[(k + 1) % 3].uv) * 0.5f;
    }
    std::uint32_t m[3];
    for (int k = 0; k < 3; ++k) {
        corners.push_back(mid[k]);
        m[k] = static_cast<std::uint32_t>(corners.size() - 1);
    }
    // Corners k, mid k, mid k-1; and the middle one.
    const std::uint32_t cc[4][3] = {
        {t.corner[0], m[0], m[2]}, {m[0], t.corner[1], m[1]}, {m[2], m[1], t.corner[2]}, {m[0], m[1], m[2]}};
    for (std::uint32_t k = 0; k < 4; ++k) {
        ZoneFloraGrower::Data::Stored q = t;
        for (int j = 0; j < 3; ++j) q.corner[j] = cc[k][j];
        q.area = t.area * 0.25f;
        q.seed = (t.seed ^ 0x9e3779b9u) * 2654435761u + k * 40503u + 1u;
        add_split(corners, out, q, depth + 1, limit);
    }
}

// A steeper drawn ground than this widens a piece's margin no further (max_slope may ask for walls).
constexpr float kMinMarginUp = 0.5f;

// Calls `each(mesh number, triangle number, piece, rule and texture, its vertices)` for every triangle of `level` of
// the drawn terrain that may grow plants, in mesh order, until it returns false: level 0 is the ground as drawn, 1 and
// 2 the smoothed ground's coarser levels (which the zone must then have). The piece has no seed or corners yet.
// `ground_of` gives a texture's rule and index when its ground may grow plants.
template <class GroundOf, class Each>
void for_each_ground(const Zone& zone, std::size_t level, float min_up, GroundOf&& ground_of, Each&& each) {
    const std::vector<Mesh>& drawn = drawn_terrain(zone);
    const float tolerance = GroundRefineOptions{}.tolerance;
    for (std::size_t mi = 0; mi < drawn.size(); ++mi) {
        const Mesh& mesh = drawn[mi];
        const Zone::GroundLevel* coarse = level ? &zone.draw_terrain_levels[mi][level - 1] : nullptr;
        const std::vector<std::uint32_t>& indices = coarse ? coarse->indices : mesh.indices;
        for (const auto& part : coarse ? coarse->parts : mesh.parts) {
            if (part.material >= mesh.materials.size() || !grows_on(mesh.materials[part.material].blend)) continue;
            const auto growing = ground_of(lower(texture_of(mesh.materials[part.material])));
            if (!growing) continue;
            const std::uint32_t end = std::min<std::uint32_t>(part.first_index + part.index_count,
                                                              static_cast<std::uint32_t>(indices.size()));
            for (std::uint32_t i = part.first_index; i + 3 <= end; i += 3) {
                const std::uint32_t ia = indices[i], ib = indices[i + 1], ic = indices[i + 2];
                if (ia >= mesh.vertices.size() || ib >= mesh.vertices.size() || ic >= mesh.vertices.size()) continue;
                const Vertex &a = mesh.vertices[ia], &b = mesh.vertices[ib], &c = mesh.vertices[ic];
                float len = 0.0f;
                const std::optional<glm::vec3> n = level_normal(a, b, c, min_up, len);
                if (!n) continue;
                ZoneFloraGrower::Data::Stored t{};
                t.rule = static_cast<std::uint16_t>(growing->first);
                t.texture = static_cast<std::uint16_t>(growing->second);
                t.area = len * 0.5f;
                if (coarse) {
                    // The level's error is a distance; the margin is up and down.
                    float error = 0.0f;
                    const std::size_t k = i / 3;
                    if (k < coarse->source.size() && coarse->source[k] < zone.draw_terrain_error[mi].size())
                        error = zone.draw_terrain_error[mi][coarse->source[k]][level - 1];
                    t.margin = (error + tolerance) / std::max(n->z, kMinMarginUp);
                }
                const std::array<std::uint32_t, 3> at{ia, ib, ic};
                if (!each(mi, std::size_t{i / 3}, t, at)) return;
            }
        }
    }
}

// The coarser levels the zone's ground has.
std::size_t coarse_levels(const Zone& zone) {
    const bool all = zone.draw_terrain.size() == zone.terrain.size() &&
                     zone.draw_terrain_levels.size() == zone.terrain.size() &&
                     zone.draw_terrain_error.size() == zone.terrain.size();
    return all ? Zone::kCoarseGround : 0;
}

} // namespace

void cover_triangles(const Mesh& mesh, const glm::mat4* transform, bool opaque_only, std::vector<glm::vec3>& out) {
    for (const auto& part : mesh.parts) {
        if (part.material >= mesh.materials.size()) continue;
        const Material& m = mesh.materials[part.material];
        if (!casts_cover(m) || (opaque_only && m.blend != BlendMode::Opaque)) continue;
        part_triangles(mesh, part, transform, out);
    }
}

bool covers_from_above(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& at, float clearance,
                       float reach) {
    // Barycentric in the plane; the height there.
    const float d = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (!(std::abs(d) >= 1e-4f)) return false; // a wall seen from above covers nothing
    const float u = ((at.x - a.x) * (c.y - a.y) - (c.x - a.x) * (at.y - a.y)) / d;
    const float v = ((b.x - a.x) * (at.y - a.y) - (at.x - a.x) * (b.y - a.y)) / d;
    if (u < 0.0f || v < 0.0f || u + v > 1.0f) return false;
    const float z = a.z + (b.z - a.z) * u + (c.z - a.z) * v;
    return z > at.z + clearance && z - at.z <= reach;
}

bool CoverDisc::covers(const glm::vec3& at) const {
    const glm::vec2 d = glm::vec2(at) - glm::vec2(feet);
    return glm::dot(d, d) <= radius * radius && std::abs(at.z - feet.z) <= kCoverDiscHeight;
}

CoverDisc campfire_cover(const glm::vec3& feet, float size) {
    const float r = std::isfinite(size) ? std::clamp(size, kCoverDiscMin, kCoverDiscMax) : kCoverDiscMin;
    return {feet, r + kFootprintMargin};
}

bool is_plant(std::string_view actor, const Mesh& mesh) {
    static constexpr std::string_view kWords[] = {
        "tree", "pine", "palm", "bush", "shrub", "plant", "fern", "grass", "leaf", "leav", "flower", "vine", "reed",
        "willow", "oak", "branch", "weed", "cactus", "hedge", "frond", "ivy", "foliage", "sapling", "cattail",
        "bamboo", "birch", "maple", "cedar", "spruce", "kelp", "seaweed", "bramble", "thorn"};
    auto named = [](std::string_view s) {
        const std::string l = lower(s);
        for (std::string_view w : kWords)
            if (l.find(w) != std::string::npos) return true;
        return false;
    };
    bool masked = false, match = named(actor);
    for (const auto& m : mesh.materials) {
        masked |= m.blend == BlendMode::Masked;
        if (!match) match = named(m.name) || std::any_of(m.frames.begin(), m.frames.end(), named);
    }
    return masked && match;
}

bool is_fire_object(std::string_view actor, const Mesh& mesh) {
    auto named = [](std::string_view s) {
        const std::string l = lower(s);
        return l.find("fire") != std::string::npos || l.find("camp") != std::string::npos ||
               l.find("coal") != std::string::npos;
    };
    if (named(actor)) return true;
    for (const auto& m : mesh.materials)
        if (flame_material_hue(m) != FlameHue::None || named(m.name) ||
            std::any_of(m.frames.begin(), m.frames.end(), named))
            return true;
    return false;
}

void append_object_cover(std::span<const glm::vec3> drawn, std::span<const glm::vec3> surfaces, bool fire,
                         std::vector<glm::vec3>& out) {
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    bool any = false;
    for (const auto& q : drawn) {
        if (!sane_position(q)) continue;
        lo = glm::min(lo, q);
        hi = glm::max(hi, q);
        any = true;
    }
    if (any && fire && hi.z - lo.z <= kObjectCoverReach) {
        const glm::vec2 c = (glm::vec2(lo) + glm::vec2(hi)) * 0.5f;
        float r2 = 0.0f;
        for (const auto& q : drawn)
            if (sane_position(q)) r2 = std::max(r2, glm::dot(glm::vec2(q) - c, glm::vec2(q) - c));
        const float r = std::sqrt(r2);
        if (r <= kSmallObjectRadius) {
            // Its footprint, a disc over its top (a flat one's a unit over its base, so it is over the ground): a
            // polygon round the circle, its edges' middles on it.
            const float step = 2.0f * std::numbers::pi_v<float> / static_cast<float>(kFootprintSides);
            const float side = (r + kFootprintMargin) / std::cos(step * 0.5f), z = std::max(hi.z, lo.z + 1.0f);
            const glm::vec3 centre(c, z);
            for (int k = 0; k < kFootprintSides; ++k) {
                const float a0 = step * static_cast<float>(k), a1 = step * static_cast<float>(k + 1);
                out.push_back(centre);
                out.emplace_back(c + side * glm::vec2(std::cos(a0), std::sin(a0)), z);
                out.emplace_back(c + side * glm::vec2(std::cos(a1), std::sin(a1)), z);
            }
            return;
        }
    }
    for (std::size_t i = 0; i + 3 <= surfaces.size(); i += 3) {
        const glm::vec3 &a = surfaces[i], &b = surfaces[i + 1], &c = surfaces[i + 2];
        if (std::abs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) < 1e-4f) continue; // a wall
        out.insert(out.end(), {a, b, c});
    }
}

ObjectCoverTris::ObjectCoverTris(const std::vector<glm::vec3>& tris, glm::vec2 lo, glm::vec2 hi) : lo_(lo) {
    if (!(hi.x > lo.x && hi.y > lo.y)) return;
    nx_ = std::clamp(static_cast<std::int32_t>(std::ceil((hi.x - lo.x) / kCell)), 1, kMaxSide);
    ny_ = std::clamp(static_cast<std::int32_t>(std::ceil((hi.y - lo.y) / kCell)), 1, kMaxSide);
    const auto cell = [](float d, std::int32_t n) -> std::int32_t {
        const float c = std::floor(d / kCell);
        if (!(c > 0.0f)) return 0;
        return c >= static_cast<float>(n - 1) ? n - 1 : static_cast<std::int32_t>(c);
    };
    struct Span {
        std::int32_t x0, x1, y0, y1;
    };
    std::vector<Span> spans;
    for (std::size_t i = 0; i + 3 <= tris.size(); i += 3) {
        const glm::vec3 &a = tris[i], &b = tris[i + 1], &c = tris[i + 2];
        if (!sane_position(a) || !sane_position(b) || !sane_position(c)) continue;
        const glm::vec2 tlo = glm::min(glm::min(glm::vec2(a), glm::vec2(b)), glm::vec2(c));
        const glm::vec2 thi = glm::max(glm::max(glm::vec2(a), glm::vec2(b)), glm::vec2(c));
        if (thi.x < lo.x || thi.y < lo.y || tlo.x > hi.x || tlo.y > hi.y) continue;
        tris_.insert(tris_.end(), {a, b, c});
        spans.push_back(
            {cell(tlo.x - lo.x, nx_), cell(thi.x - lo.x, nx_), cell(tlo.y - lo.y, ny_), cell(thi.y - lo.y, ny_)});
    }
    std::vector<std::uint32_t> counts(static_cast<std::size_t>(nx_) * static_cast<std::size_t>(ny_) + 1, 0);
    const auto at = [&](std::int32_t x, std::int32_t y) {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(x);
    };
    for (const Span& sp : spans)
        for (std::int32_t y = sp.y0; y <= sp.y1; ++y)
            for (std::int32_t x = sp.x0; x <= sp.x1; ++x) ++counts[at(x, y) + 1];
    for (std::size_t c = 1; c < counts.size(); ++c) counts[c] += counts[c - 1];
    start_ = counts;
    index_.resize(counts.back());
    for (std::uint32_t t = 0; t < spans.size(); ++t)
        for (std::int32_t y = spans[t].y0; y <= spans[t].y1; ++y)
            for (std::int32_t x = spans[t].x0; x <= spans[t].x1; ++x) index_[counts[at(x, y)]++] = t;
}

bool ObjectCoverTris::covered(const glm::vec3& at) const {
    if (tris_.empty()) return false;
    const glm::vec2 d = glm::vec2(at) - lo_;
    if (!(d.x >= 0.0f && d.y >= 0.0f)) return false;
    const float fx = std::floor(d.x / kCell), fy = std::floor(d.y / kCell);
    if (!(fx < static_cast<float>(nx_) && fy < static_cast<float>(ny_))) return false;
    const std::size_t c =
        static_cast<std::size_t>(fy) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(fx);
    for (std::uint32_t k = start_[c]; k < start_[c + 1]; ++k) {
        const std::size_t t = std::size_t{index_[k]} * 3;
        if (covers_from_above(tris_[t], tris_[t + 1], tris_[t + 2], at, kObjectCoverClearance, kObjectCoverReach))
            return true;
    }
    return false;
}

ZoneFloraGrower::ZoneFloraGrower(const Zone& zone, const ZoneFloraRules& rules,
                                 std::vector<eqg::FloraDefinition> definitions, const GroundTextures& textures,
                                 const FloraExtraGround* extra, FloraLimits limits)
    : d_(std::make_unique<Data>()) {
    Data& d = *d_;
    d.rules = rules;
    d.definitions = std::move(definitions);
    d.picks.resize(rules.ground.size());
    for (std::size_t g = 0; g < rules.ground.size(); ++g)
        for (const auto& k : rules.ground[g].kinds) {
            auto it = std::find_if(d.definitions.begin(), d.definitions.end(), [&](const eqg::FloraDefinition& def) {
                return flora_kind_matches(k.definition, def.name);
            });
            if (it == d.definitions.end()) {
                log::debug("{}: zone flora: no definition {}", zone.name, k.definition);
                continue;
            }
            if (k.weight <= 0.0f) continue;
            d.picks[g].total += k.weight;
            d.picks[g].cumulative.emplace_back(d.picks[g].total, static_cast<std::uint32_t>(it - d.definitions.begin()));
        }

    // The triangles that may grow plants: their texture's rule grows some, level enough, on a drawn surface.
    const float min_up = std::cos(glm::radians(rules.max_slope));
    d.min_up = min_up;
    std::unordered_map<std::string, int> rule_by_texture; // lower-case texture -> ground rule (-1 none)
    std::unordered_map<std::string, std::uint32_t> texture_index;
    std::vector<bool> barren; // by texture: +green finds (almost) no grass in it, so its ground grows nothing
    // A texture read once, scaled down, and how much of it +green (or +greenish) takes.
    auto read_ground = [&](const std::string& tex, const ZoneFloraRules::Ground& rule) {
        Data::Ground g;
        std::optional<Image> image = textures ? textures(tex) : std::nullopt;
        std::size_t green = 0;
        if (image && image->format == PixelFormat::RGBA8 && !image->mips.empty() && image->width > 0 && image->height > 0 &&
            image->mips[0].size() >= std::size_t{image->width} * image->height * 4) {
            g.width = std::min(image->width, Data::kSampleSize);
            g.height = std::min(image->height, Data::kSampleSize);
            g.rgb.resize(std::size_t{g.width} * g.height);
            const auto& px = image->mips[0];
            for (std::uint32_t y = 0; y < g.height; ++y)
                for (std::uint32_t x = 0; x < g.width; ++x) {
                    const std::size_t sx = std::size_t{x} * image->width / g.width, sy = std::size_t{y} * image->height / g.height;
                    const std::size_t at = (sy * image->width + sx) * 4;
                    const auto r = static_cast<std::uint8_t>(px[at]), gr = static_cast<std::uint8_t>(px[at + 1]),
                               b = static_cast<std::uint8_t>(px[at + 2]);
                    g.rgb[std::size_t{y} * g.width + x] = std::uint32_t{r} | std::uint32_t{gr} << 8 | std::uint32_t{b} << 16;
                    if (rule.greenish ? is_greenish_texel(r, gr, b) : is_green_texel(r, gr, b)) ++green;
                }
        }
        // +green on a texture that cannot be read, or that holds next to no grass, grows nothing there.
        const bool none = rule.green_only && (g.rgb.empty() || static_cast<float>(green) <
                                                                   kMinGreenShare * static_cast<float>(g.rgb.size()));
        return std::pair<Data::Ground, bool>(std::move(g), none);
    };
    // A ground texture's rule and index, when its ground may grow plants (its rule grows some, +green finds grass in it).
    auto ground_of = [&](const std::string& tex) -> std::optional<std::pair<std::uint32_t, std::uint32_t>> {
        if (tex.empty()) return std::nullopt;
        auto found = rule_by_texture.find(tex);
        if (found == rule_by_texture.end()) {
            int rule = -1;
            for (std::size_t g = 0; g < rules.ground.size() && rule < 0; ++g)
                if (iglob(rules.ground[g].texture, tex)) rule = static_cast<int>(g);
            found = rule_by_texture.emplace(tex, rule).first;
        }
        if (found->second < 0) return std::nullopt;
        const auto rule = static_cast<std::uint32_t>(found->second);
        const auto& ground_rule = rules.ground[rule];
        if (!ground_rule.lawn && (ground_rule.density <= 0.0f || d.picks[rule].total <= 0.0f)) return std::nullopt;
        auto [ti, added] = texture_index.emplace(tex, static_cast<std::uint32_t>(d.textures.size()));
        if (added) {
            d.textures.push_back(tex);
            auto [ground, none] = read_ground(tex, rules.ground[rule]);
            d.grounds.push_back(std::move(ground));
            barren.push_back(none);
        }
        if (barren[ti->second]) return std::nullopt;
        if (rule > 0xffffu || ti->second > 0xffffu) return std::nullopt;
        return std::pair<std::uint32_t, std::uint32_t>(rule, ti->second);
    };
    // The extra ground (the land near the zone's edge), as the zone's own of its texture; seeded as a mesh past the
    // zone's last. Cut up first: its share is held back from the zone's.
    const std::vector<Mesh>& drawn = drawn_terrain(zone);
    std::vector<Data::Stored> land;
    std::vector<Data::Corner> land_corners;
    if (extra && !extra->empty())
        if (const auto growing = ground_of(lower(extra->texture))) {
            const auto [rule, texture] = *growing;
            for (std::size_t i = 0; i + 3 <= extra->triangles.size(); i += 3) {
                const glm::vec3 &a = extra->triangles[i], &b = extra->triangles[i + 1], &c = extra->triangles[i + 2];
                if (!sane_position(a) || !sane_position(b) || !sane_position(c)) continue;
                glm::vec3 n = glm::cross(b - a, c - a);
                const float len = glm::length(n);
                if (!(len > 1e-6f)) continue;
                if (std::abs(n.z) / len < min_up) continue;
                Data::Stored t{};
                const std::uint32_t first = static_cast<std::uint32_t>(land_corners.size());
                t.corner[0] = first;
                t.corner[1] = first + 1;
                t.corner[2] = first + 2;
                for (const glm::vec3& q : {a, b, c}) land_corners.push_back({q, glm::vec2(q) * extra->density});
                t.seed = triangle_seed(drawn.size(), i / 3);
                t.texture = static_cast<std::uint16_t>(texture);
                t.rule = static_cast<std::uint16_t>(rule);
                t.area = len * 0.5f;
                add_split(land_corners, land, t, 0, limits.pieces);
            }
        }
    // The zone's own, on the ground as drawn (the smoothed ground's, assets/ground_refine.h, when the zone has it) or,
    // when that makes too many pieces, on the finest of its coarser levels that fits.
    const std::size_t room = limits.pieces - std::min({land.size(), limits.land, limits.pieces});
    const std::size_t coarsest = coarse_levels(zone);
    MeshCorners zone_corners;
    std::size_t mesh_at = std::numeric_limits<std::size_t>::max();
    const auto add_corners = [&](std::size_t mi, Data::Stored& t, const std::array<std::uint32_t, 3>& at) {
        if (mi != mesh_at) {
            mesh_at = mi;
            zone_corners.start(drawn[mi].vertices.size());
        }
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t v = at[k];
            const glm::vec3 position = drawn[mi].vertices[v].position;
            const glm::vec2 uv = drawn[mi].vertices[v].uv;
            t.corner[k] = zone_corners.at(v, [&] {
                d.corners.push_back({position, uv});
                return static_cast<std::uint32_t>(d.corners.size() - 1);
            });
        }
    };
    // Each level is built as if it fits, and given up at the first triangle past the room: a zone that fits, most of
    // them, is walked once.
    bool fits = false;
    for (std::size_t level = 0; level <= coarsest && !fits; ++level) {
        d.level = level;
        std::vector<Data::Stored>{}.swap(d.pieces);
        std::vector<Data::Corner>{}.swap(d.corners);
        mesh_at = std::numeric_limits<std::size_t>::max();
        fits = true;
        for_each_ground(zone, level, min_up, ground_of,
                        [&](std::size_t mi, std::size_t triangle, Data::Stored t,
                            const std::array<std::uint32_t, 3>& at) {
                            fits = d.pieces.size() + split_count(t.area) <= room;
                            if (!fits) return false;
                            t.seed = triangle_seed(mi, triangle);
                            add_corners(mi, t, at);
                            add_split(d.corners, d.pieces, t, 0, room);
                            return true;
                        });
    }
    // Even the coarsest is too many: every mesh gives its share of triangles, so the grass is thinner all over instead
    // of ending at a line.
    if (!fits) {
        std::size_t count = 0;
        for_each_ground(zone, d.level, min_up, ground_of,
                        [&](std::size_t, std::size_t, const Data::Stored& t, const std::array<std::uint32_t, 3>&) {
                            count += split_count(t.area);
                            return true;
                        });
        log::warn("{}: zone flora: {} pieces of ground at level {}, room for {}: the grass grows thinner", zone.name,
                  count, d.level, room);
        const double share = static_cast<double>(room) / static_cast<double>(count);
        double quota = 0.0, taken = 0.0;
        std::vector<Data::Stored>{}.swap(d.pieces);
        std::vector<Data::Corner>{}.swap(d.corners);
        mesh_at = std::numeric_limits<std::size_t>::max();
        for_each_ground(zone, d.level, min_up, ground_of,
                        [&](std::size_t mi, std::size_t triangle, Data::Stored t,
                            const std::array<std::uint32_t, 3>& at) {
                            const auto n = static_cast<double>(split_count(t.area));
                            quota += n * share;
                            if (taken >= quota) return true;
                            taken += n;
                            t.seed = triangle_seed(mi, triangle);
                            add_corners(mi, t, at);
                            add_split(d.corners, d.pieces, t, 0, room);
                            return true;
                        });
    }
    // Only extend an existing lawn. A zone with no eligible ground stays bare.
    if (d.pieces.empty()) return;
    d.zone_pieces = d.pieces.size();
    const std::size_t keep = std::min(land.size(), limits.pieces - d.pieces.size());
    const std::uint32_t land_at = static_cast<std::uint32_t>(d.corners.size());
    for (std::size_t i = 0; i < keep; ++i) {
        Data::Stored s = land[i];
        for (int k = 0; k < 3; ++k) s.corner[k] += land_at;
        d.pieces.push_back(s);
    }
    d.corners.insert(d.corners.end(), land_corners.begin(), land_corners.end());
    // Binned by the tiles their bounds touch (a plant belongs to the tile its foot is in). The pieces' corners are
    // within kMaxFloraCoord, so the tile numbers fit an int32.
    // The split bounds a piece's area, not its extent: a long sliver (a damaged mesh's, kMaxFloraCoord long) would
    // touch millions of tiles. As CoverGrid: a piece over kMaxPieceTiles tiles grows nothing, and the bins hold at
    // most kMaxBinRefs references in all (the pieces past it grow nothing).
    auto tile_of = [](float v) { return static_cast<std::int32_t>(std::floor(v / kZoneFloraTile)); };
    std::map<std::pair<std::int32_t, std::int32_t>, std::vector<std::uint32_t>> bins;
    std::uint64_t refs = 0;
    for (std::uint32_t i = 0; i < d.pieces.size(); ++i) {
        const Piece t = d.piece(i);
        // A margin more: a tile grows the lawn of the squares round it too (soften_lawn_edges).
        const float margin = kLawnCell * static_cast<float>(kLawnEdgeCells);
        const glm::vec2 lo = glm::min(glm::min(glm::vec2(t.p[0]), glm::vec2(t.p[1])), glm::vec2(t.p[2])) - margin;
        const glm::vec2 hi = glm::max(glm::max(glm::vec2(t.p[0]), glm::vec2(t.p[1])), glm::vec2(t.p[2])) + margin;
        const std::int32_t x0 = tile_of(lo.x), x1 = tile_of(hi.x), y0 = tile_of(lo.y), y1 = tile_of(hi.y);
        const std::uint64_t cells = std::uint64_t(x1 - x0 + 1) * std::uint64_t(y1 - y0 + 1);
        if (cells > kMaxPieceTiles) continue;
        if (refs + cells > kMaxBinRefs) {
            log::warn("{}: zone flora: the tiles are full, {} pieces of ground grow nothing", zone.name,
                      d.pieces.size() - i);
            break;
        }
        refs += cells;
        for (std::int32_t y = y0; y <= y1; ++y)
            for (std::int32_t x = x0; x <= x1; ++x) bins[{x, y}].push_back(i);
    }
    d.tile_start.push_back(0);
    for (const auto& [k, list] : bins) {
        d.tiles.emplace_back(static_cast<float>(k.first) * kZoneFloraTile, static_cast<float>(k.second) * kZoneFloraTile);
        d.tile_tris.insert(d.tile_tris.end(), list.begin(), list.end());
        d.tile_start.push_back(static_cast<std::uint32_t>(d.tile_tris.size()));
    }
    d.regions = zone.regions;
    d.cover.emplace(zone, rules.terrain_cover);
}

ZoneFloraGrower::~ZoneFloraGrower() = default;

const std::vector<eqg::FloraDefinition>& ZoneFloraGrower::definitions() const { return d_->definitions; }
const std::vector<glm::vec2>& ZoneFloraGrower::tiles() const { return d_->tiles; }
std::size_t ZoneFloraGrower::triangles() const { return d_->pieces.size(); }
std::size_t ZoneFloraGrower::level() const { return d_->level; }
FloraGroundTally ZoneFloraGrower::ground_tally() const { return {d_->snapped.load(), d_->missed.load()}; }

bool ZoneFloraGrower::has_land(std::size_t tile) const {
    // Bins are nonempty, in piece order. Only the last one need be checked.
    return tile < d_->tiles.size() && d_->tile_tris[d_->tile_start[tile + 1] - 1] >= d_->zone_pieces;
}

namespace {

// Whether a plant may stand at `p` with the texel `under` beneath it: +green's test (a texture that cannot be read
// grows nothing with +green: no telling grass from stone), out of water and lava, and not under cover. A zone line's
// region does not keep it out: a classic zone's can be a box over a whole field (North Qeynos's to Qeynos Hills).
bool green_enough(const ZoneFloraRules::Ground& ground, const std::optional<std::uint32_t>& under) {
    if (!under) return false;
    const auto r = static_cast<std::uint8_t>(*under & 0xff), g = static_cast<std::uint8_t>(*under >> 8 & 0xff),
               b = static_cast<std::uint8_t>(*under >> 16 & 0xff);
    return ground.greenish ? is_greenish_texel(r, g, b) : is_green_texel(r, g, b);
}

// `green` false: the caller has made +green's test (the lawn's, by a square's majority); `cover` false, the cover's
// (the lawn's, off the square's centre).
bool may_grow(const ZoneFloraGrower::Data& d, const ZoneFloraRules::Ground& ground, const std::optional<std::uint32_t>& under,
              const glm::vec3& p, const FloraCover& extra, bool green = true, bool cover = true) {
    if (green && ground.green_only && !green_enough(ground, under)) return false;
    if (!d.regions.empty()) {
        // In the water or lava, or standing on its surface (the region just under the foot).
        const RegionInfo r = d.regions.lookup(p + glm::vec3(0.0f, 0.0f, 1.0f));
        if (r.is_water() || r.is_lava()) return false;
        const RegionInfo below = d.regions.lookup(p - glm::vec3(0.0f, 0.0f, 1.0f));
        if (below.is_water() || below.is_lava()) return false;
    }
    return !(cover && ((d.cover && d.cover->covered(p)) || (extra && extra(p))));
}

// Whether `q` lies in the triangle a b c seen from above, a point on an edge going to exactly one of the two
// triangles sharing it: each edge's side is worked from its ends in a fixed order (the same bits in both triangles),
// and a point on it belongs to the triangle on its positive side.
bool inside_from_above(glm::vec2 a, glm::vec2 b, glm::vec2 c, glm::vec2 q) {
    auto side = [](glm::vec2 e0, glm::vec2 e1, glm::vec2 opposite, glm::vec2 p) {
        if (e1.x < e0.x || (e1.x == e0.x && e1.y < e0.y)) std::swap(e0, e1);
        auto f = [&](glm::vec2 r) { return (e1.x - e0.x) * (r.y - e0.y) - (e1.y - e0.y) * (r.x - e0.x); };
        const float inner = f(opposite), at = f(p);
        if (inner == 0.0f) return false;
        return inner > 0.0f ? at >= 0.0f : at < 0.0f;
    };
    return side(a, b, c, q) && side(b, c, a, q) && side(c, a, b, q);
}

// Puts a plant of a coarser level's piece at `p` on the drawn ground there, with the ground's slope; false when there
// is none within the piece's margin (counted). A piece of the drawn ground keeps its own height and slope.
bool stand_on_ground(const ZoneFloraGrower::Data& d, const ZoneFloraGrower::Piece& t, glm::vec3& p, glm::vec2& slope,
                     FloraGroundTally& tally) {
    if (!(t.margin > 0.0f)) return true;
    ++tally.tried;
    const std::optional<GroundHit> hit =
        d.cover ? d.cover->ground_at(p, t.margin, d.min_up) : std::nullopt;
    if (!hit) {
        ++tally.missed;
        return false;
    }
    p.z = hit->z;
    slope = hit->slope;
    return true;
}

// The lawn's patches of piece `t` within the tile [lo, hi) and a margin of kLawnEdgeCells squares round it (soften_lawn_edges looks at
// them, then drops them): one per kLawnCell square whose centre lies over the piece (seen from above), at the piece's
// height there, so the squares of neighbouring pieces meet without gaps or overlaps. A patch takes the ground's colour
// at its centre (a grey-green where the texture cannot be read). `by_texture` counts those within the tile.
void grow_lawn(const ZoneFloraGrower::Data& d, const ZoneFloraGrower::Piece& t, glm::vec2 tile_lo, glm::vec2 tile_hi,
               std::vector<FloraInstance>& out, std::unordered_map<std::string, std::size_t>* by_texture,
               const FloraCover& extra, FloraGroundTally& tally) {
    const glm::vec2 margin(kLawnCell * static_cast<float>(kLawnEdgeCells));
    const glm::vec2 lo = tile_lo - margin, hi = tile_hi + margin;
    const auto& ground = d.rules.ground[t.rule];
    const glm::vec2 a(t.p[0]), b(t.p[1]), c(t.p[2]);
    const float det = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (!(std::abs(det) > 1e-6f)) return; // edge-on from above
    const glm::vec3 n = glm::cross(t.p[1] - t.p[0], t.p[2] - t.p[0]);
    const glm::vec2 slope = std::abs(n.z) > 1e-6f ? glm::vec2(-n.x / n.z, -n.y / n.z) : glm::vec2(0.0f);
    const glm::vec2 box_lo = glm::max(glm::min(glm::min(a, b), c), lo);
    const glm::vec2 box_hi = glm::min(glm::max(glm::max(a, b), c), hi);
    if (box_lo.x >= box_hi.x || box_lo.y >= box_hi.y) return;
    const auto x0 = static_cast<std::int32_t>(std::floor(box_lo.x / kLawnCell - 0.5f));
    const auto x1 = static_cast<std::int32_t>(std::ceil(box_hi.x / kLawnCell - 0.5f));
    const auto y0 = static_cast<std::int32_t>(std::floor(box_lo.y / kLawnCell - 0.5f));
    const auto y1 = static_cast<std::int32_t>(std::ceil(box_hi.y / kLawnCell - 0.5f));
    const auto& texels = d.grounds[t.texture];
    for (std::int32_t y = y0; y <= y1; ++y)
        for (std::int32_t x = x0; x <= x1; ++x) {
            const glm::vec2 q((static_cast<float>(x) + 0.5f) * kLawnCell, (static_cast<float>(y) + 0.5f) * kLawnCell);
            if (q.x < lo.x || q.x >= hi.x || q.y < lo.y || q.y >= hi.y) continue; // another tile's
            if (!inside_from_above(a, b, c, q)) continue;
            const bool own = q.x >= tile_lo.x && q.x < tile_hi.x && q.y >= tile_lo.y && q.y < tile_hi.y;
            const float u = ((q.x - a.x) * (c.y - a.y) - (c.x - a.x) * (q.y - a.y)) / det;
            const float v = ((b.x - a.x) * (q.y - a.y) - (q.x - a.x) * (b.y - a.y)) / det;
            const float w = 1.0f - u - v;
            glm::vec3 p = t.p[0] * w + t.p[1] * u + t.p[2] * v;
            const std::optional<std::uint32_t> under = texels.at(t.uv[0] * w + t.uv[1] * u + t.uv[2] * v);
            // +green by the square's majority: its centre and four spots half a square out (the piece's texture
            // mapping carried past its edges), so a texture blending grass into dirt texel by texel does not grow a
            // speckle of lone patches.
            if (ground.green_only) {
                int green = green_enough(ground, under) ? 1 : 0;
                const float h = kLawnCell * 0.5f;
                for (const glm::vec2 o : {glm::vec2(h, 0.0f), glm::vec2(-h, 0.0f), glm::vec2(0.0f, h), glm::vec2(0.0f, -h)}) {
                    const glm::vec2 r = q + o;
                    const float ou = ((r.x - a.x) * (c.y - a.y) - (c.x - a.x) * (r.y - a.y)) / det;
                    const float ov = ((b.x - a.x) * (r.y - a.y) - (r.x - a.x) * (b.y - a.y)) / det;
                    if (green_enough(ground, texels.at(t.uv[0] * (1.0f - ou - ov) + t.uv[1] * ou + t.uv[2] * ov))) ++green;
                }
                if (green < 3) continue;
            }
            glm::vec2 lie = slope;
            if (!stand_on_ground(d, t, p, lie, tally)) continue;
            if (!may_grow(d, ground, under, p, extra, false, false)) continue;
            if (d.cover) {
                // Under the terrain by a spot off the centre (lawn_cover_offset), on the piece's plane there and a
                // little over it (half the offset: the ground may rise beyond the piece), so the bare ground under a
                // platform does not trace its outline.
                const glm::vec2 off = lawn_cover_offset(q);
                const glm::vec3 at(glm::vec2(p) + off, p.z + glm::dot(off, lie) + 0.5f * glm::length(off));
                if (d.cover->covered(at, true, false)) continue;
                // A floor laid over the ground lower than the blades are tall (a path's tiles over the grass): they
                // would show through it, so the square's centre asks, without the offset.
                if (d.cover->covered(p, true, false, d.rules.lawn_max)) continue;
                // Under an object by the centre itself: an object is small beside the offset (a campfire is some
                // ten units across), which would scatter its bare ground.
                if (d.cover->covered(p, false, true)) continue;
            }
            if (extra && extra(p)) continue;
            FloraInstance patch;
            patch.position = p;
            patch.width = kLawnCell;
            patch.height = d.rules.lawn_min + (d.rules.lawn_max - d.rules.lawn_min) * lawn_height_noise(q);
            patch.color = under ? 0xff000000u | (*under & 0xffffffu) : 0xff3f6b3au;
            patch.definition = kLawnDefinition;
            patch.slope = lie;
            out.push_back(patch);
            if (by_texture && own) ++(*by_texture)[d.textures[t.texture]];
        }
}

} // namespace

float lawn_edge_factor(float squares) {
    const float t = std::clamp((squares - 1.0f) / (static_cast<float>(kLawnEdgeCells) - 0.5f), 0.0f, 1.0f);
    return 0.55f + 0.45f * t * t * (3.0f - 2.0f * t);
}

namespace {

// Smooth value noise over the world, 0..1, on a lattice of `cell` units; `salt` makes another field.
float value_noise(glm::vec2 p, float cell, std::uint32_t salt) {
    auto lattice = [salt](std::int32_t x, std::int32_t y) {
        std::uint32_t h = static_cast<std::uint32_t>(x) * 73856093u ^ static_cast<std::uint32_t>(y) * 19349663u ^ salt;
        h ^= h >> 13;
        h *= 0x5bd1e995u;
        h ^= h >> 15;
        return static_cast<float>(h & 0xffffu) / 65535.0f;
    };
    const glm::vec2 g = p / cell;
    const glm::vec2 f = glm::floor(g);
    glm::vec2 t = g - f;
    t = t * t * (3.0f - 2.0f * t);
    const auto x = static_cast<std::int32_t>(f.x), y = static_cast<std::int32_t>(f.y);
    const float bottom = lattice(x, y) + (lattice(x + 1, y) - lattice(x, y)) * t.x;
    const float top = lattice(x, y + 1) + (lattice(x + 1, y + 1) - lattice(x, y + 1)) * t.x;
    return std::clamp(bottom + (top - bottom) * t.y, 0.0f, 1.0f);
}

} // namespace

float lawn_height_noise(glm::vec2 p) { return value_noise(p, kLawnNoiseCell, 0u); }

glm::vec2 lawn_cover_offset(glm::vec2 p) {
    // Two scales: a slow wander (bays and capes a few squares deep) and a quicker one (the fray along them).
    auto field = [&](std::uint32_t salt) {
        const float slow = value_noise(p, 14.0f, salt) * 2.0f - 1.0f;
        const float quick = value_noise(p, 5.0f, salt ^ 0x68e31da4u) * 2.0f - 1.0f;
        return std::clamp(slow * 1.3f + quick * 0.5f, -1.0f, 1.0f);
    };
    return glm::vec2(field(0x1b873593u), field(0xcc9e2d51u)) * kLawnCoverJitter;
}

float lawn_edge_cover(float squares, glm::vec2 p) {
    const float t = std::clamp((squares - 1.0f) / (static_cast<float>(kLawnEdgeCells) - 0.5f), 0.0f, 1.0f);
    const auto cx = static_cast<std::int32_t>(std::floor(p.x / kLawnCell)),
               cy = static_cast<std::int32_t>(std::floor(p.y / kLawnCell));
    std::uint32_t h = static_cast<std::uint32_t>(cx) * 2654435761u ^ static_cast<std::uint32_t>(cy) * 40503u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    const float draw = static_cast<float>(h & 0xffffu) / 65535.0f;
    const float beside = 0.25f + 0.6f * draw;
    return beside + (1.0f - beside) * t * t * (3.0f - 2.0f * t);
}

namespace {

void grow_tile(const ZoneFloraGrower::Data& d, std::size_t tile, std::vector<FloraInstance>& out,
               std::unordered_map<std::string, std::size_t>* by_texture, const FloraCover& extra, bool with_land,
               FloraGroundTally& tally) {
    if (tile >= d.tiles.size()) return;
    const glm::vec2 lo = d.tiles[tile], hi = lo + glm::vec2(kZoneFloraTile);
    const std::size_t first = out.size();
    for (std::uint32_t k = d.tile_start[tile]; k < d.tile_start[tile + 1]; ++k) {
        if (!with_land && d.tile_tris[k] >= d.zone_pieces) break;
        const ZoneFloraGrower::Piece t = d.piece(d.tile_tris[k]);
        const auto& ground = d.rules.ground[t.rule];
        const ZoneFloraGrower::Data::Pick& pick = d.picks[t.rule];
        const std::string& tex = d.textures[t.texture];
        const ZoneFloraGrower::Data::Ground& texels = d.grounds[t.texture];
        if (ground.lawn) {
            grow_lawn(d, t, lo, hi, out, by_texture, extra, tally);
            if (out.size() - first >= kMaxTileFlora) {
                out.resize(first + kMaxTileFlora);
                return;
            }
        }
        if (pick.cumulative.empty() || ground.density <= 0.0f) continue;
        MsvcRand rand{t.seed};
        const float expected = t.area * ground.density / 100.0f;
        auto count = static_cast<std::uint32_t>(std::min(expected, 1.0e6f));
        if (unit(rand) < expected - static_cast<float>(count)) ++count;
        for (std::uint32_t n = 0; n < count; ++n) {
            // Every plant takes all its draws (spot, kind, scale, width, height, turn) whatever is kept, so the
            // plants after it stay where they were: the same in every tile the triangle crosses.
            float u = unit(rand), v = unit(rand);
            const float choose = unit(rand) * pick.total;
            const float scale_draw = unit(rand), width_draw = unit(rand), height_draw = unit(rand);
            const auto turn = static_cast<float>(rand() % 360);
            if (u + v > 1.0f) {
                u = 1.0f - u;
                v = 1.0f - v;
            }
            const float w = 1.0f - u - v;
            glm::vec3 p = t.p[0] * w + t.p[1] * u + t.p[2] * v;
            if (p.x < lo.x || p.x >= hi.x || p.y < lo.y || p.y >= hi.y) continue; // another tile's
            // The ground's colour under the plant: the classic zones' outdoor vertices carry no colour (black), so the
            // plant takes its ground texel's for *INHERITVERTEXCOLOR, 0x80 a neutral grey.
            const std::optional<std::uint32_t> under = texels.at(t.uv[0] * w + t.uv[1] * u + t.uv[2] * v);
            if (ground.green_only && !green_enough(ground, under)) continue;
            glm::vec2 lie{0.0f}; // a scattered plant stands upright
            if (!stand_on_ground(d, t, p, lie, tally)) continue;
            if (!may_grow(d, ground, under, p, extra, false)) continue;
            std::uint32_t def = pick.cumulative.back().second;
            for (const auto& [upto, index] : pick.cumulative)
                if (choose <= upto) {
                    def = index;
                    break;
                }
            const auto& fd = d.definitions[def];
            const float scale = d.rules.min_scale + (d.rules.max_scale - d.rules.min_scale) * scale_draw;
            FloraInstance plant;
            plant.position = p;
            plant.width = (fd.min_width + (fd.max_width - fd.min_width) * width_draw) * scale;
            plant.height = (fd.min_height + (fd.max_height - fd.min_height) * height_draw) * scale;
            plant.rotation = turn;
            plant.color = under ? 0xff000000u | (*under & 0xffffffu) : 0xff808080u;
            plant.definition = def;
            out.push_back(plant);
            if (by_texture) ++(*by_texture)[tex];
            if (out.size() - first >= kMaxTileFlora) return;
        }
    }
}

// The lawn's edge where it meets bare ground (a path, a road, a texture +green turns down) tapers: a patch is the
// shorter the nearer the nearest bare square within kLawnEdgeCells (lawn_edge_factor), so the carpet does not end in
// a wall along a texture's straight border; and fewer of its blades stand, as many as a draw of its own says
// (lawn_edge_cover), so the edge frays. `plants` holds the tile's and its margin's patches
// (grow_lawn); the margin's are dropped after.
void soften_lawn_edges(std::vector<FloraInstance>& out, std::size_t first, glm::vec2 lo, glm::vec2 hi) {
    std::span<FloraInstance> plants = std::span<FloraInstance>(out).subspan(first);
    auto cell_of = [](float v) { return static_cast<std::int64_t>(std::floor(v / kLawnCell)); };
    auto key = [](std::int64_t x, std::int64_t y) {
        return static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32 | static_cast<std::uint32_t>(y);
    };
    std::unordered_set<std::uint64_t> grown;
    for (const auto& p : plants)
        if (p.definition == kLawnDefinition) grown.insert(key(cell_of(p.position.x), cell_of(p.position.y)));
    // A patch with fewer than kLawnMinNeighbours of its eight neighbours grown stands alone (a stray green texel's):
    // it goes, so the lawn's edge is a margin of grass, not a stubble of lone tufts.
    std::vector<std::uint64_t> lone;
    for (const auto& p : plants) {
        if (p.definition != kLawnDefinition) continue;
        const std::int64_t cx = cell_of(p.position.x), cy = cell_of(p.position.y);
        int around = 0;
        for (std::int64_t dy = -1; dy <= 1; ++dy)
            for (std::int64_t dx = -1; dx <= 1; ++dx)
                if ((dx != 0 || dy != 0) && grown.contains(key(cx + dx, cy + dy))) ++around;
        if (around < kLawnMinNeighbours) lone.push_back(key(cx, cy));
    }
    for (const auto k : lone) grown.erase(k);
    for (auto& p : plants) {
        if (p.definition != kLawnDefinition) continue;
        const std::int64_t cx = cell_of(p.position.x), cy = cell_of(p.position.y);
        if (!grown.contains(key(cx, cy))) {
            p.height = 0.0f; // dropped below
            continue;
        }
        constexpr std::int64_t r = kLawnEdgeCells;
        std::int64_t nearest2 = (r + 1) * (r + 1);
        for (std::int64_t dy = -r; dy <= r; ++dy)
            for (std::int64_t dx = -r; dx <= r; ++dx) {
                const std::int64_t d2 = dx * dx + dy * dy;
                if (d2 == 0 || d2 >= nearest2) continue;
                if (!grown.contains(key(cx + dx, cy + dy))) nearest2 = d2;
            }
        const float squares = std::sqrt(static_cast<float>(nearest2));
        p.height *= lawn_edge_factor(squares);
        p.cover = lawn_edge_cover(squares, glm::vec2(p.position));
    }
    out.erase(std::remove_if(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(),
                             [&](const FloraInstance& p) {
                                 return p.definition == kLawnDefinition &&
                                        (p.height <= 0.0f || p.position.x < lo.x || p.position.x >= hi.x ||
                                         p.position.y < lo.y || p.position.y >= hi.y);
                             }),
              out.end());
}

} // namespace

void ZoneFloraGrower::grow(std::size_t tile, std::vector<FloraInstance>& out,
                           std::unordered_map<std::string, std::size_t>* by_texture, const FloraCover& extra,
                           bool with_land) const {
    const std::size_t first = out.size();
    FloraGroundTally tally;
    grow_tile(*d_, tile, out, by_texture, extra, with_land, tally);
    d_->snapped += tally.tried;
    d_->missed += tally.missed;
    if (tally.missed > 0)
        log::debug("zone flora: tile {}: {} of {} plants have no drawn ground under them", tile, tally.missed, tally.tried);
    if (tile < d_->tiles.size())
        soften_lawn_edges(out, first, d_->tiles[tile], d_->tiles[tile] + glm::vec2(kZoneFloraTile));
}

void place_zone_flora(const Zone& zone, const ZoneFloraRules& rules, std::vector<eqg::FloraDefinition> definitions,
                      ZoneFlora& out, const GroundTextures& textures,
                      std::unordered_map<std::string, std::size_t>* by_texture) {
    ZoneFloraGrower grower(zone, rules, std::move(definitions), textures);
    out = ZoneFlora{};
    out.definitions = grower.definitions();
    out.tile_size = kZoneFloraTile;
    for (std::size_t t = 0; t < grower.tiles().size(); ++t) {
        ZoneFlora::Tile tile;
        tile.min = grower.tiles()[t];
        tile.first = static_cast<std::uint32_t>(out.instances.size());
        grower.grow(t, out.instances, by_texture);
        tile.count = static_cast<std::uint32_t>(out.instances.size()) - tile.first;
        if (tile.count > 0) out.tiles.push_back(tile);
    }
}

std::optional<Image> zone_ground_texture(const Zone& zone, std::string_view name) {
    std::optional<Image> image;
    if (auto data = zone.read_file(name)) image = decode_texture(*data, {.wld_bmp_rows = true});
    if (image && image->format != PixelFormat::RGBA8) image = to_rgba8(*image); // DDS ground in Luclin zones
    if (image && (image->format != PixelFormat::RGBA8 || image->mips.empty() || image->width == 0 ||
                  image->height == 0 || image->mips[0].size() < std::size_t{image->width} * image->height * 4))
        image.reset();
    return image;
}

GroundTextures zone_ground_textures(const Zone& zone) {
    return [&zone](std::string_view name) { return zone_ground_texture(zone, name); };
}

namespace {

std::optional<std::string> read_rules(const std::filesystem::path& dir, std::string_view name) {
    // A rules name is a zone's short name or a shared file's ("default"): letters, digits, '_' and '-' only, so it
    // cannot reach outside the folder.
    if (name.empty() || name.size() > 64) return std::nullopt;
    for (char ch : name)
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-'))
            return std::nullopt;
    std::ifstream in(dir / (lower(name) + ".txt"), std::ios::binary);
    if (!in) return std::nullopt;
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

} // namespace

std::optional<ZoneFloraRules> load_zone_flora_rules(const std::filesystem::path& rules_dir, std::string_view zone,
                                                    bool outdoor, std::string* source) {
    std::string name = lower(zone);
    std::optional<std::string> text = read_rules(rules_dir, name);
    if (!text && outdoor) {
        name = "default";
        text = read_rules(rules_dir, name);
    }
    if (!text) return std::nullopt;
    if (source) *source = name;
    std::vector<std::string> errors;
    ZoneFloraRules rules = parse_zone_flora_rules(*text, &errors,
                                                  [&](std::string_view other) { return read_rules(rules_dir, other); });
    for (const auto& e : errors) log::warn("flora/{}.txt: {}", name, e);
    if (outdoor) rules.terrain_cover = kOutdoorTerrainCover; // grass under a cliff's overhang, not under a roof
    return rules;
}

bool flora_kind_matches(std::string_view kind, std::string_view definition) {
    if (kind.find('/') != std::string_view::npos) return iequals(kind, definition);
    const auto slash = definition.find('/');
    return iequals(kind, slash == std::string_view::npos ? definition : definition.substr(slash + 1));
}

std::optional<FloraDonors> open_flora_donors(const GameDir& game, std::span<const std::string> donors) {
    FloraDonors out;
    for (const auto& name : donors) {
        auto one = open_flora_donor(game, name);
        if (!one) continue;
        std::string stem = name.substr(0, name.find_last_of('.'));
        for (auto& def : one->definitions) {
            def.name = stem + "/" + def.name;
            out.definitions.push_back(std::move(def));
        }
        out.archives.push_back(one->archive);
    }
    if (out.archives.empty()) return std::nullopt;
    return out;
}

std::optional<FloraDonor> open_flora_donor(const GameDir& game, std::string_view donor) {
    if (donor.empty()) return std::nullopt;
    auto found = game.find(donor);
    if (!found) {
        log::info("zone flora: the donor {} is not in the game folder", donor);
        return std::nullopt;
    }
    FloraDonor out;
    try {
        out.archive = std::make_shared<const PfsArchive>(PfsArchive::open(
            *found, PfsArchive::storage_for(game, *found), game.shared_file_cache()));
    } catch (const std::exception& e) {
        log::warn("zone flora: {}: {}", donor, e.what());
        return std::nullopt;
    }
    auto rfd = out.archive->read("radialfloradefs.rfd");
    if (!rfd) {
        log::info("zone flora: {} has no radialfloradefs.rfd", donor);
        return std::nullopt;
    }
    out.definitions = eqg::parse_radial_flora(*rfd);
    return out;
}

std::optional<ZoneFlora> make_zone_flora(const GameDir& game, const Zone& zone, const std::filesystem::path& rules_dir,
                                         bool outdoor, const FloraExtraGround* extra) {
    if (!zone.flora.empty()) return std::nullopt;
    const core::profile::Zone timed("zone flora");
    std::string source;
    auto rules = load_zone_flora_rules(rules_dir, zone.name, outdoor, &source);
    if (!rules) return std::nullopt;
    // The lawn needs no donor; the other kinds do, and are left out (logged) when theirs is missing.
    FloraDonors donor;
    if (!rules->donors.empty()) {
        if (auto opened = open_flora_donors(game, rules->donors)) donor = std::move(*opened);
    }
    const bool lawn = std::any_of(rules->ground.begin(), rules->ground.end(), [](const auto& g) { return g.lawn; });
    if (!lawn && donor.definitions.empty()) {
        log::info("{}: zone flora: flora/{}.txt grows no lawn and no donor of it opens", zone.name, source);
        return std::nullopt;
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto grower = std::make_shared<const ZoneFloraGrower>(zone, *rules, std::move(donor.definitions),
                                                          zone_ground_textures(zone), extra);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    if (grower->tiles().empty()) {
        log::info("{}: zone flora: nothing grows by flora/{}.txt", zone.name, source);
        return std::nullopt;
    }
    log::info("{}: zone flora: {} tiles ({} pieces of ground, level {}) may grow plants by flora/{}.txt ({}, {} donor "
              "archives); {} ms",
              zone.name, grower->tiles().size(), grower->triangles(), grower->level(), source,
              lawn ? "a lawn" : "no lawn", donor.archives.size(), ms);
    ZoneFlora flora;
    flora.definitions = grower->definitions();
    flora.tile_size = kZoneFloraTile;
    for (const auto& corner : grower->tiles()) flora.tiles.push_back({corner, 0, 0});
    flora.donors = std::move(donor.archives);
    flora.grower = std::move(grower);
    return flora;
}

std::size_t add_zone_flora(const GameDir& game, Zone& zone, const std::filesystem::path& rules_dir, bool outdoor,
                           const FloraExtraGround* extra) {
    auto flora = make_zone_flora(game, zone, rules_dir, outdoor, extra);
    if (!flora) return 0;
    zone.flora = std::move(*flora);
    return zone.flora.tiles.size();
}

void ZoneFloraTask::start(const GameDir& game, const Zone& zone, std::filesystem::path rules_dir, bool outdoor,
                          std::shared_ptr<const FloraExtraGround> extra) {
    if (std::exchange(started_, true)) return;
    auto work = [&game, &zone, &made = made_, rules_dir = std::move(rules_dir), outdoor, extra = std::move(extra)] {
        made = make_zone_flora(game, zone, rules_dir, outdoor, extra.get());
    };
    if (pool_ && pool_->workers() > 0) task_ = pool_->run(std::move(work));
    else later_ = std::move(work);
}

std::size_t ZoneFloraTask::finish(Zone& zone) {
    task_.wait();
    if (auto work = std::exchange(later_, nullptr)) work();
    if (!made_) return 0;
    zone.flora = std::move(*made_);
    made_.reset();
    return zone.flora.tiles.size();
}

} // namespace hailstone::assets
