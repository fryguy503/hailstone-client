#include "render/leaf_sheets.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <thread>

#include <glm/glm.hpp>

#include "core/log.h"
#include "core/worker_pool.h"
#include "render/texture_prepare.h"

namespace hailstone::render {

namespace {

constexpr int kGridMax = 512;            // cells along a side of the texture's tile, at most
constexpr std::size_t kLevels = 7;       // the mip levels that count (0 to 6): past them a sheet is a few pixels
constexpr float kAlphaSlack = 0.05f;     // below the reference: room for the card's own filtering
constexpr float kSure = 0.01f;           // in alpha steps of 255: further from the threshold, rounding cannot matter
constexpr float kTileEdge = 1e-4f;       // of a tile: a corner this little before a repeat counts as on it
constexpr float kCellSlack = 1.0f / 16;  // cells: more than the rounding of a triangle's crossing with a row
constexpr std::size_t kSample = 256;     // triangles looked at before the whole list is
constexpr std::size_t kSampleEmpty = kSample / 16; // fewer empty ones among them: the list is left alone
constexpr std::size_t kGrain = std::size_t{1} << 14; // triangles a thread takes at a time
constexpr unsigned kThreads = 4;

using Triangle = std::array<glm::vec2, 3>;

// Marks on the texture's tile, which repeats as the sampler does. The sides are powers of two.
struct Cells {
    int w = 0, h = 0;
    std::vector<std::uint8_t> on;

    Cells(int width, int height) : w(width), h(height), on(static_cast<std::size_t>(width) * height) {}
    std::uint8_t& at(int x, int y) { return on[static_cast<std::size_t>(y & (h - 1)) * w + (x & (w - 1))]; }
};

// For each cell the steps to the next marked one in its row, itself included, going round the tile.
class Gaps {
public:
    explicit Gaps(const Cells& cells) : w_(cells.w), h_(cells.h), gap_(cells.on.size(), kNone) {
        for (int y = 0; y < h_; ++y) {
            const std::size_t row = static_cast<std::size_t>(y) * w_;
            std::uint16_t gap = kNone;
            for (int x = 2 * w_ - 1; x >= 0; --x) { // twice: the second time round knows the first's marks
                const std::size_t i = row + (x & (w_ - 1));
                if (cells.on[i]) gap = 0;
                else if (gap != kNone) ++gap;
                gap_[i] = gap;
            }
        }
    }
    int width() const { return w_; }
    int height() const { return h_; }
    // Whether a cell of `first`..`last` in row `y` is marked.
    bool any(int first, int last, int y) const {
        return gap_[static_cast<std::size_t>(y & (h_ - 1)) * w_ + (first & (w_ - 1))] <= last - first;
    }

private:
    static constexpr std::uint16_t kNone = std::numeric_limits<std::uint16_t>::max();
    int w_, h_;
    std::vector<std::uint16_t> gap_;
};

int floor_int(float v) { return static_cast<int>(std::floor(v)); }
float to_float(int v) { return static_cast<float>(v); }

bool complete_level(const assets::Image& rgba, std::size_t level) {
    const std::size_t w = std::max(1u, rgba.width >> level), h = std::max(1u, rgba.height >> level);
    return level < rgba.mips.size() && rgba.mips[level].size() >= w * h * 4;
}

// One level's alpha, sampled as the card does.
struct Level {
    int w, h;
    const std::vector<std::byte>& pixels;

    Level(const assets::Image& rgba, std::size_t level)
        : w(static_cast<int>(std::max(1u, rgba.width >> level))),
          h(static_cast<int>(std::max(1u, rgba.height >> level))), pixels(rgba.mips[level]) {}
    float alpha(int x, int y) const {
        const std::size_t texel = static_cast<std::size_t>(y & (h - 1)) * w + (x & (w - 1));
        return static_cast<float>(std::to_integer<int>(pixels[texel * 4 + 3]));
    }
};

// The cells a level no smaller than the grid marks: those with a texel at or above the threshold.
void mark_fine(const Level& level, float threshold, Cells& hit) {
    const int sx = level.w / hit.w, sy = level.h / hit.h;
    for (int y = 0; y < level.h; ++y)
        for (int x = 0; x < level.w; ++x)
            if (level.alpha(x, y) >= threshold) hit.at(x / sx, y / sy) = 1;
}

// The cells a coarser level marks, several to a texel: `hit` where the filtered alpha at the cell's middle reaches
// the threshold, `reached` where it does so anywhere in the cell. Between four texel centres the filter is bilinear,
// so its largest value in the part of a cell between them is at one of that part's corners.
void mark_coarse(const Level& level, float threshold, Cells& hit, Cells& reached) {
    const float sx = to_float(hit.w) / to_float(level.w), sy = to_float(hit.h) / to_float(level.h); // cells a texel
    for (int ty = 0; ty < level.h; ++ty)
        for (int tx = 0; tx < level.w; ++tx) {
            const float a = level.alpha(tx, ty), b = level.alpha(tx + 1, ty);
            const float c = level.alpha(tx, ty + 1), d = level.alpha(tx + 1, ty + 1);
            if (std::max({a, b, c, d}) < threshold - kSure) continue;
            const bool all = std::min({a, b, c, d}) > threshold + kSure;
            const auto passes = [&](float x, float y) { // in cells from the first of the four centres
                const float u = x / sx, v = y / sy;
                return glm::mix(glm::mix(a, b, u), glm::mix(c, d, u), v) >= threshold;
            };
            // The cells between the centres. On an axis where the grid is no finer, the centres are cells' middles.
            const float x0 = (to_float(tx) + 0.5f) * sx, y0 = (to_float(ty) + 0.5f) * sy;
            const int x1 = floor_int(x0), y1 = floor_int(y0);
            for (int y = y1; to_float(y) < y0 + sy; ++y)
                for (int x = x1; to_float(x) < x0 + sx; ++x) {
                    if (all) {
                        hit.at(x, y) = 1;
                        continue;
                    }
                    const float dx = to_float(x) - x0, dy = to_float(y) - y0;
                    const float left = std::max(dx, 0.0f), right = std::min(dx + 1.0f, sx);
                    const float top = std::max(dy, 0.0f), bottom = std::min(dy + 1.0f, sy);
                    if (passes(left, top) || passes(right, top) || passes(left, bottom) || passes(right, bottom))
                        reached.at(x, y) = 1;
                    const float mx = dx + 0.5f, my = dy + 0.5f;
                    if (mx >= 0.0f && mx <= sx && my >= 0.0f && my <= sy && passes(mx, my)) hit.at(x, y) = 1;
                }
        }
}

float threshold_of(float alpha_ref) { return std::max(1.0f, (alpha_ref - kAlphaSlack) * 255.0f); }

Cells grid_of(const assets::Image& image) {
    return {std::min(static_cast<int>(image.width), kGridMax), std::min(static_cast<int>(image.height), kGridMax)};
}

// The cells whose texels pass the test at full size alone, without what the filter reaches. Every one of them is in
// leaf_cells' answer too, at a fraction of its cost.
std::optional<Gaps> sharp_cells(const assets::Image& leaf, float alpha_ref) {
    assets::Image first;
    first.width = leaf.width;
    first.height = leaf.height;
    first.format = leaf.format;
    first.mips.push_back(leaf.mips.front());
    first = assets::to_rgba8(first);
    if (!complete_level(first, 0)) return std::nullopt;
    Cells hit = grid_of(first);
    mark_fine(Level(first, 0), threshold_of(alpha_ref), hit);
    return Gaps(hit);
}

// The cells where a sample of any level that counts can pass the test: those hit, a ring of one cell round them for
// what the filter reaches between the middles, and those reached.
std::optional<Gaps> leaf_cells(const assets::Image& leaf, float alpha_ref) {
    // The levels the card gets (UploadBatch::texture).
    const auto prepared = prepare_texture_image(leaf, TextureUse::Color, false);
    const assets::Image rgba = assets::to_rgba8(prepared ? *prepared : leaf);
    if (rgba.mips.empty() || rgba.mips.size() < (prepared ? *prepared : leaf).mips.size()) return std::nullopt;
    const float threshold = threshold_of(alpha_ref);
    Cells hit = grid_of(rgba), reached = hit;
    for (std::size_t i = 0; i < std::min(kLevels, rgba.mips.size()); ++i) {
        if (!complete_level(rgba, i)) return std::nullopt;
        const Level level(rgba, i);
        if (level.w >= hit.w && level.h >= hit.h) mark_fine(level, threshold, hit);
        else mark_coarse(level, threshold, hit, reached);
    }
    Cells on = std::move(reached);
    for (int y = 0; y < hit.h; ++y)
        for (int x = 0; x < hit.w; ++x) {
            if (!hit.at(x, y)) continue;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) on.at(x + dx, y + dy) = 1;
        }
    return Gaps(on);
}

// Whether a triangle (its texture coordinates) can meet a marked cell.
bool meets_leaf(const Gaps& leaf, Triangle t) {
    for (const glm::vec2& p : t)
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) return true;
    glm::vec2 lo = glm::min(glm::min(t[0], t[1]), t[2]), hi = glm::max(glm::max(t[0], t[1]), t[2]);
    if (!(hi.x - lo.x <= 1.0f && hi.y - lo.y <= 1.0f)) return true; // more than the tile
    if (!(std::max(glm::length(lo), glm::length(hi)) < 1.0f / kTileEdge)) return true; // too far out to be exact
    const glm::vec2 cells(static_cast<float>(leaf.width()), static_cast<float>(leaf.height()));
    const glm::vec2 repeats = glm::floor(lo + kTileEdge);
    for (glm::vec2& p : t) p = (p - repeats) * cells;
    lo = (lo - repeats) * cells;
    hi = (hi - repeats) * cells;
    // Most triangles that hold leaf show it at a corner or in the middle.
    const auto marked = [&](glm::vec2 p) { return leaf.any(floor_int(p.x), floor_int(p.x), floor_int(p.y)); };
    if (marked((t[0] + t[1] + t[2]) / 3.0f) || marked(t[0]) || marked(t[1]) || marked(t[2])) return true;
    // A row of cells at a time: the columns the triangle reaches between the row's two edges, which its corners in
    // the row and its sides' crossings with the edges bound.
    for (int y = floor_int(lo.y - kCellSlack); y <= floor_int(hi.y + kCellSlack); ++y) {
        const float top = to_float(y) - kCellSlack, bottom = to_float(y + 1) + kCellSlack;
        float first = hi.x, last = lo.x;
        const auto reach = [&](float x) {
            first = std::min(first, x);
            last = std::max(last, x);
        };
        for (std::size_t i = 0; i < t.size(); ++i) {
            const glm::vec2 a = t[i], b = t[(i + 1) % t.size()];
            if (a.y >= top && a.y <= bottom) reach(a.x);
            for (const float edge : {top, bottom})
                if ((a.y < edge) != (b.y < edge)) reach(a.x + (b.x - a.x) * ((edge - a.y) / (b.y - a.y)));
        }
        if (first > last) continue;
        if (leaf.any(floor_int(first - kCellSlack), floor_int(last + kCellSlack), y)) return true;
    }
    return false;
}

} // namespace

std::size_t drop_empty_leaf_triangles(std::span<const ZoneGpuVertex> vertices, std::vector<std::uint32_t>& list,
                                      const assets::Image& leaf, float alpha_ref) {
    const std::size_t count = list.size() / 3;
    if (count < kLeafListMin || leaf.mips.empty() || !std::has_single_bit(leaf.width) ||
        !std::has_single_bit(leaf.height))
        return 0;
    const auto started = std::chrono::steady_clock::now();
    const auto corners = [&](std::size_t triangle) {
        const std::uint32_t* i = &list[triangle * 3];
        return Triangle{vertices[i[0]].uv, vertices[i[1]].uv, vertices[i[2]].uv};
    };
    {
        const auto sharp = sharp_cells(leaf, alpha_ref);
        if (!sharp) return 0;
        std::size_t empty = 0;
        for (std::size_t i = 0; i < kSample; ++i) empty += !meets_leaf(*sharp, corners(i * count / kSample));
        if (empty < kSampleEmpty) return 0;
    }
    const auto cells = leaf_cells(leaf, alpha_ref);
    if (!cells) return 0;
    std::vector<std::uint8_t> keep(count);
    {
        core::WorkerPool pool(std::clamp(std::thread::hardware_concurrency() / 2, 1u, kThreads) - 1);
        pool.parallel_for(count, kGrain, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) keep[i] = meets_leaf(*cells, corners(i));
        });
    }
    const auto kept = static_cast<std::size_t>(std::count(keep.begin(), keep.end(), std::uint8_t{1}));
    if (kept == 0) return 0; // an empty draw is a case of its own to everything after this
    std::size_t out = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (keep[i])
            for (std::size_t k = 0; k < 3; ++k) list[out++] = list[i * 3 + k];
    list.resize(out);
    log::info("leaf sheets: {} of {} triangles hold no leaf and are left out ({:.0f} ms)", count - kept, count,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    return count - kept;
}

} // namespace hailstone::render
