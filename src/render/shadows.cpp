#include "render/shadows.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

#include <glm/gtc/matrix_transform.hpp>

namespace hailstone::render {

namespace {

// A point's place in a `map_size` map under `view_proj`, in texels, and its depth.
glm::vec3 map_texel(const glm::mat4& view_proj, const glm::vec3& p, std::uint32_t map_size) {
    const glm::vec4 q = view_proj * glm::vec4(p, 1.0f);
    const float size = static_cast<float>(map_size);
    return {(q.x / q.w * 0.5f + 0.5f) * size, (q.y / q.w * 0.5f + 0.5f) * size, q.z / q.w};
}

// The points that bound what the view reads of a slice from `near` to `far` along the view (kShadowReachPoints).
std::array<glm::vec3, kShadowReachPoints> reach_points(const ShadowCamera& camera, float near, float far,
                                                       bool from_camera) {
    std::array<glm::vec3, kShadowReachPoints> out{};
    const float tan_x = camera.tan_half_x * (1.0f + std::abs(camera.jitter_ndc.x));
    const float tan_y = camera.tan_half_y * (1.0f + std::abs(camera.jitter_ndc.y));
    std::size_t k = 0;
    for (float d : {near, far})
        for (float sx : {-1.0f, 1.0f})
            for (float sy : {-1.0f, 1.0f})
                out[k++] = camera.position + camera.forward * d + camera.right * (sx * d * tan_x) +
                           camera.up * (sy * d * tan_y);
    out[k] = from_camera ? camera.position : out[0];
    return out;
}

// How many texels a kept cascade's scissor grows by for its padding: the room its view has for the camera to move.
float padding_room(float padding, std::uint32_t map_size) {
    const float p = std::max(padding, 0.0f);
    return static_cast<float>(map_size) * p / (2.0f * (1.0f + p));
}

// The interval at kShadowSwayReferenceFps, scaled so the same seconds pass between drawings at this frame time.
std::uint32_t sway_interval(std::uint32_t interval, float frame_seconds) {
    if (!(frame_seconds > 0.0f) || !std::isfinite(frame_seconds)) return interval;
    const float scaled = std::round(static_cast<float>(interval) / (kShadowSwayReferenceFps * frame_seconds));
    return static_cast<std::uint32_t>(std::clamp(scaled, 1.0f, static_cast<float>(interval)));
}

} // namespace

ShadowRect shadow_rect(const glm::mat4& view_proj, std::span<const glm::vec3> points, float margin,
                       std::uint32_t map_size) {
    glm::vec2 lo(std::numeric_limits<float>::max());
    glm::vec2 hi(std::numeric_limits<float>::lowest());
    for (const glm::vec3& p : points) {
        const glm::vec2 t(map_texel(view_proj, p, map_size));
        lo = glm::min(lo, t);
        hi = glm::max(hi, t);
    }
    const float size = static_cast<float>(map_size);
    lo = glm::clamp(glm::floor(lo - margin), 0.0f, size);
    hi = glm::clamp(glm::ceil(hi + margin), lo, glm::vec2(size));
    ShadowRect r;
    r.x = static_cast<std::uint32_t>(lo.x);
    r.y = static_cast<std::uint32_t>(lo.y);
    r.width = static_cast<std::uint32_t>(hi.x - lo.x);
    r.height = static_cast<std::uint32_t>(hi.y - lo.y);
    return r;
}

glm::mat4 shadow_rect_view(const glm::mat4& view_proj, const ShadowRect& rect, std::uint32_t map_size) {
    if (!map_size) return view_proj;
    // One axis of `crop`: maps the grown span's ends in clip space to -1 and 1.
    const float size = static_cast<float>(map_size);
    const auto axis = [&](std::uint32_t first, std::uint32_t count, float& scale, float& offset) {
        // An empty span counts as one texel; no sum passes the map's size plus two.
        const std::uint32_t begin = std::min(first, map_size);
        const std::uint32_t length = std::max(std::min(count, map_size - begin), 1u);
        const std::uint32_t from = begin ? begin - 1 : 0;
        const std::uint32_t to = std::min(begin + length + 1, map_size);
        const float lo = 2.0f * static_cast<float>(from) / size - 1.0f;
        const float hi = 2.0f * static_cast<float>(to) / size - 1.0f;
        scale = 2.0f / (hi - lo);
        offset = -(hi + lo) / (hi - lo);
    };
    glm::mat4 crop(1.0f);
    axis(rect.x, rect.width, crop[0][0], crop[3][0]);
    axis(rect.y, rect.height, crop[1][1], crop[3][1]);
    return crop * view_proj;
}

bool shadow_rect_holds(const ShadowRect& rect, const glm::mat4& view_proj, std::span<const glm::vec3> points,
                       float margin, std::uint32_t map_size) {
    const glm::vec2 lo(static_cast<float>(rect.x), static_cast<float>(rect.y));
    const glm::vec2 hi = lo + glm::vec2(static_cast<float>(rect.width), static_cast<float>(rect.height));
    for (const glm::vec3& p : points) {
        const glm::vec3 t = map_texel(view_proj, p, map_size);
        if (t.x - margin < lo.x || t.y - margin < lo.y || t.x + margin > hi.x || t.y + margin > hi.y || t.z < 0.0f ||
            t.z > 1.0f)
            return false;
    }
    return true;
}

ShadowCascades fit_shadow_cascades(const ShadowCamera& camera, const glm::vec3& to_light, float distance,
                                   float caster_reach, std::uint32_t map_size,
                                   const std::array<float, kShadowCascades>& padding,
                                   const std::array<float, kShadowCascades>& room) {
    ShadowCascades out;
    // The practical split scheme: mostly logarithmic, so the near cascades are small and sharp.
    const float n = std::max(camera.near_plane, 2.0f);
    const float f = std::max(distance, n + 1.0f);
    constexpr float kLambda = 0.8f;
    std::array<float, kShadowCascades + 1> depth{};
    depth[0] = camera.near_plane;
    for (std::uint32_t i = 1; i <= kShadowCascades; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kShadowCascades);
        depth[i] = kLambda * n * std::pow(f / n, t) + (1.0f - kLambda) * (n + (f - n) * t);
    }

    glm::vec3 up = std::abs(to_light.z) > 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        // The slice's corners, and the sphere around them (its size does not change as the camera turns).
        auto& corners = out.corners[c];
        std::size_t k = 0;
        for (float d : {depth[c], depth[c + 1]})
            for (float sx : {-1.0f, 1.0f})
                for (float sy : {-1.0f, 1.0f})
                    corners[k++] = camera.position + camera.forward * d + camera.right * (sx * d * camera.tan_half_x) +
                                   camera.up * (sy * d * camera.tan_half_y);
        glm::vec3 center(0.0f);
        for (const auto& p : corners) center += p;
        center /= 8.0f;
        float radius = 0.0f;
        for (const auto& p : corners) radius = std::max(radius, glm::length(p - center));
        radius *= 1.0f + std::max(padding[c], 0.0f);
        radius = std::ceil(radius * 16.0f) / 16.0f;

        float back = radius + caster_reach;
        glm::mat4 view = glm::lookAtRH(center + to_light * back, center, up);
        glm::mat4 proj = glm::orthoRH_ZO(-radius, radius, -radius, radius, 0.0f, back + radius);
        glm::mat4 vp = proj * view;
        // Whole texels: move the projection so the world origin lands on a texel corner.
        glm::vec4 origin = vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        float half = static_cast<float>(map_size) * 0.5f;
        glm::vec2 texel(origin.x * half, origin.y * half);
        glm::vec2 offset = (glm::round(texel) - texel) / half;
        glm::mat4 snap = glm::translate(glm::mat4(1.0f), glm::vec3(offset, 0.0f));
        out.view_proj[c] = snap * vp;
        out.splits[static_cast<int>(c)] = depth[c + 1];
        out.texel_world[static_cast<int>(c)] = 2.0f * radius / static_cast<float>(map_size);
        out.reach[c] = reach_points(camera, depth[c], depth[c + 1], c == 0);
        const float spare = padding_room(padding[c], map_size) + std::max(room[c], 0.0f) * static_cast<float>(map_size);
        out.scissor[c] = shadow_rect(out.view_proj[c], out.reach[c], kShadowReadMargin + spare, map_size);
    }
    return out;
}

ShadowRect shadow_touch_rect(const glm::mat4& view_proj, const glm::vec3& center, float radius,
                             const ShadowRect& scissor, std::uint32_t map_size) {
    const glm::vec3 at = map_texel(view_proj, center, map_size);
    // Texels per world unit along each map axis (an orthographic view).
    const float half = static_cast<float>(map_size) * 0.5f;
    const glm::vec2 per_unit(glm::length(glm::vec3(view_proj[0][0], view_proj[1][0], view_proj[2][0])) * half,
                             glm::length(glm::vec3(view_proj[0][1], view_proj[1][1], view_proj[2][1])) * half);
    const glm::vec2 reach = per_unit * radius + 1.0f;
    constexpr float kGrid = static_cast<float>(kShadowTouchGrid);
    const glm::vec2 first = glm::floor((glm::vec2(at) - reach) / kGrid) * kGrid;
    const glm::vec2 last = glm::ceil((glm::vec2(at) + reach) / kGrid) * kGrid;
    const std::uint32_t left = std::min(scissor.x, map_size), top = std::min(scissor.y, map_size);
    const glm::vec2 lo(static_cast<float>(left), static_cast<float>(top));
    const glm::vec2 hi(static_cast<float>(left + std::min(scissor.width, map_size - left)),
                       static_cast<float>(top + std::min(scissor.height, map_size - top)));
    const glm::vec2 a = glm::clamp(first, lo, hi), b = glm::clamp(last, a, hi);
    if (!(b.x > a.x && b.y > a.y)) return {0, 0, 0, 0}; // a sphere that is not a number too
    return {static_cast<std::uint32_t>(a.x), static_cast<std::uint32_t>(a.y), static_cast<std::uint32_t>(b.x - a.x),
            static_cast<std::uint32_t>(b.y - a.y)};
}

std::optional<std::vector<ShadowSave>> place_shadow_saves(std::uint32_t c, std::span<const ShadowRect> rects,
                                                          std::uint32_t map_size) {
    std::vector<ShadowRect> sorted;
    sorted.reserve(rects.size());
    for (const ShadowRect& r : rects)
        if (r.width && r.height) sorted.push_back(r);
    // Tallest first (rows by height), in an order of its own: the same characters give the same list.
    std::sort(sorted.begin(), sorted.end(), [](const ShadowRect& a, const ShadowRect& b) {
        return std::tie(b.height, b.width, a.y, a.x) < std::tie(a.height, a.width, b.y, b.x);
    });
    const auto inside = [](const ShadowRect& a, const ShadowRect& b) {
        return a.x >= b.x && a.y >= b.y && a.x + a.width <= b.x + b.width && a.y + a.height <= b.y + b.height;
    };
    const std::uint32_t quarter = map_size / 2;
    const std::uint32_t left = (c & 1u) * quarter, top = ((c >> 1) & 1u) * quarter;
    const std::uint64_t most = std::uint64_t{map_size} * map_size / kShadowTouchShare;
    std::uint64_t area = 0;
    std::uint32_t x = 0, y = 0, row = 0;
    std::vector<ShadowSave> out;
    out.reserve(sorted.size());
    for (const ShadowRect& r : sorted) {
        if (std::any_of(out.begin(), out.end(), [&](const ShadowSave& s) { return inside(r, s.rect); })) continue;
        area += std::uint64_t{r.width} * r.height;
        if (area > most || r.width > quarter) return std::nullopt;
        if (x + r.width > quarter) {
            y += row;
            x = row = 0;
        }
        if (y + r.height > quarter) return std::nullopt;
        out.push_back({r, left + x, top + y});
        x += r.width;
        row = std::max(row, r.height);
    }
    return out;
}

bool ShadowMovers::hold(std::uint32_t c, std::span<const ShadowRect> rects, std::uint32_t map_size) {
    Cascade& k = cascades_[c];
    if (!place_shadow_saves(c, rects, map_size)) k.hold = kShadowMoverHold;
    else if (k.hold > 0) --k.hold;
    return k.hold > 0;
}

void ShadowMovers::plan(std::uint32_t draw, const std::array<bool, kShadowCascades>& busy,
                        const std::array<std::vector<ShadowRect>, kShadowCascades>& rects, std::uint32_t map_size,
                        ShadowMoverPlan& out) {
    const std::uint64_t frame = frame_++;
    ++counts_.frames;
    out.restore.clear();
    out.save.clear();
    out.passes.clear();
    std::array<bool, kShadowCascades> movers{};
    const auto pass = [&](std::uint32_t c, ShadowPassKind kind) {
        out.passes.push_back({c, kind});
        ++counts_.passes[static_cast<std::size_t>(kind)];
    };
    const auto texels = [](const ShadowRect& r) { return std::uint64_t{r.width} * r.height; };
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        Cascade& k = cascades_[c];
        const bool drawn = (draw & (1u << c)) != 0;
        const auto placed = place_shadow_saves(c, rects[c], map_size);
        if (!placed) {
            ++counts_.overflows;
            k.hold = std::max(k.hold, kShadowMoverHold);
        }
        if (busy[c] || !placed) {
            // Drawn as without kept movers, on the cache's turns. Between them the map and its saves stay as they
            // are. Rectangles that stopped fitting with this frame's view have it drawn now.
            if (drawn || (!placed && !busy[c])) {
                pass(c, ShadowPassKind::Whole);
                k.saves.clear();
                k.clean = false;
            }
            continue;
        }
        const std::uint32_t interval = kShadowCascadeInterval[c];
        const bool turn = interval <= 1 || (frame + c) % interval == 0;
        const bool world = drawn || !k.clean || (redraw_worlds_ && turn);
        if (world) {
            pass(c, ShadowPassKind::World);
            k.saves.clear();
            k.clean = true;
        }
        if (!world && !turn) continue;
        if (!world)
            for (const ShadowSave& s : k.saves) {
                out.restore.push_back({kUnderLayer, c, {s.x, s.y, s.rect.width, s.rect.height}, s.rect.x, s.rect.y});
                counts_.restored_texels += texels(s.rect);
            }
        // The under layer still holds the world under characters that have not moved off their rectangles.
        if (world || *placed != k.saves)
            for (const ShadowSave& s : *placed) {
                out.save.push_back({c, kUnderLayer, s.rect, s.x, s.y});
                counts_.saved_texels += texels(s.rect);
            }
        movers[c] = !placed->empty();
        k.saves = *placed;
    }
    out.first_movers = out.passes.size();
    for (std::uint32_t c = 0; c < kShadowCascades; ++c)
        if (movers[c]) pass(c, ShadowPassKind::Movers);
}

void ShadowMovers::plan_whole(std::uint32_t draw, ShadowMoverPlan& out) {
    reset();
    ++counts_.frames;
    out.restore.clear();
    out.save.clear();
    out.passes.clear();
    for (std::uint32_t c = 0; c < kShadowCascades; ++c)
        if (draw & (1u << c)) {
            out.passes.push_back({c, ShadowPassKind::Whole});
            ++counts_.passes[static_cast<std::size_t>(ShadowPassKind::Whole)];
        }
    out.first_movers = out.passes.size();
}

void ShadowMovers::reset() {
    for (Cascade& k : cascades_) k = {};
}

float shadow_sun_step(float texel_world, const glm::vec3& to_light) {
    return texel_world * kShadowSunStep / (kShadowCasterHeight / std::max(to_light.z, kShadowLowSun));
}

const std::array<float, kShadowCascades>& ShadowCascadeCache::padding() const {
    static constexpr std::array<float, kShadowCascades> kNone{};
    return enabled_ ? kShadowCascadePadding : kNone;
}

std::array<float, kShadowCascades>
ShadowCascadeCache::room(const std::array<ShadowCasters, kShadowCascades>& casters) const {
    std::array<float, kShadowCascades> out{};
    for (std::uint32_t c = 0; c < kShadowCascades; ++c)
        if (enabled_ && casters[c].motion != ShadowMotion::Busy && kShadowCascadePadding[c] <= 0.0f)
            out[c] = kShadowKeepRoom;
    return out;
}

void ShadowCascadeCache::set_enabled(bool on) {
    if (on != enabled_) valid_ = false;
    enabled_ = on;
}

std::uint32_t ShadowCascadeCache::plan(ShadowCascades& fitted, const glm::vec3& to_light, std::uint32_t map_size,
                                       std::uint64_t contents,
                                       const std::array<ShadowCasters, kShadowCascades>& casters, float wind,
                                       float frame_dt) {
    if (std::isfinite(frame_dt) && frame_dt > 0.0f)
        frame_seconds_ = frame_seconds_ > 0.0f ? frame_seconds_ + (frame_dt - frame_seconds_) / kShadowFrameAverage
                                               : frame_dt;
    constexpr std::uint32_t kAll = (1u << kShadowCascades) - 1u;
    const std::uint64_t frame = frame_++;
    std::uint32_t draw = kAll;
    std::array<ShadowRedraw, kShadowCascades> why{}; // Reset
    if (enabled_ && valid_ && contents == contents_ && map_size == map_size_) {
        draw = 0;
        const auto redraw = [&](std::uint32_t c, ShadowRedraw reason) {
            draw |= 1u << c;
            why[c] = reason;
        };
        // Of the maps nothing moves in, the one most over its limit, which is drawn in this frame.
        std::uint32_t due = kShadowCascades;
        float worst = 1.0f;
        ShadowRedraw due_why = ShadowRedraw::Sun;
        const auto motion_interval = [&](std::uint32_t c) {
            return casters[c].motion == ShadowMotion::Sway
                       ? sway_interval((wind >= kShadowStrongWind ? kShadowStormInterval : kShadowSwayInterval)[c],
                                       frame_seconds_)
                       : kShadowCascadeInterval[c];
        };
        const auto turn_due = [&](std::uint32_t c, std::uint32_t interval) {
            return interval <= 1 || (frame + c) % interval == 0 || frame - drawn_[c] >= interval;
        };
        constexpr std::uint32_t kFar = kShadowCascades - 1;
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
            // All the camera now reads of it inside the scissor the kept map was drawn in, short of its edge by what
            // the shaders read round a point.
            if (!shadow_rect_holds(scissor_[c], view_proj_[c], fitted.reach[c], kShadowReadMargin, map_size)) {
                redraw(c, ShadowRedraw::View);
            } else if (held_[c].motion == ShadowMotion::Busy ? casters[c].motion != ShadowMotion::Busy
                                                              : casters[c].still != held_[c].still) {
                // What stands in it changed, or what busy left or settled: the map still shows it. While it goes on
                // moving the busy turns draw it. A swaying cascade that settles keeps its map until something is due.
                redraw(c, ShadowRedraw::Casters);
            } else if (glm::dot(to_light, to_light_[c]) < 0.99999f) {
                // The light moved more than about a quarter of a degree since the map was drawn.
                redraw(c, ShadowRedraw::Sun);
            } else if (casters[c].motion != ShadowMotion::None ||
                       (c == kShadowCascades - 1 && to_light != to_light_[c])) {
                // The farthest cascade keeps this pace for the sun too: its texels are so coarse that a redraw after a
                // longer wait changes many edges at once, which shows as a pulse. Only swaying plants: the list by
                // wind strength, counted in seconds so a lower frame rate steps the same, never past its list's value.
                const std::uint32_t interval = motion_interval(c);
                // Two far cascades on different frames: cascade c's turn when frame + c is a multiple of its interval.
                bool drawn_turn = false;
                bool held_back = false;
                if (turn_due(c, interval)) {
                    // At lower frame rates the scaled far intervals can meet; hold cascade 2 back a frame so the two
                    // far maps do not change in one frame (unless cascade 2 is drawn every frame anyway).
                    if (c + 1 == kFar && casters[c].motion == ShadowMotion::Sway && interval > 1 &&
                        (casters[kFar].motion != ShadowMotion::None || to_light != to_light_[kFar]))
                        held_back = turn_due(kFar, motion_interval(kFar));
                    if (!held_back) {
                        redraw(c, casters[c].motion == ShadowMotion::None ? ShadowRedraw::Sun : ShadowRedraw::Busy);
                        drawn_turn = true;
                    }
                }
                if (!drawn_turn && !held_back && casters[c].motion == ShadowMotion::Sway) {
                    // A swaying cascade keeps the sun's quarter-texel step and the age limit too.
                    const float turned =
                        glm::length(to_light - to_light_[c]) / shadow_sun_step(texel_[c], to_light);
                    const float age = static_cast<float>(frame - drawn_[c]) / static_cast<float>(kShadowKeepFrames);
                    if (std::max(turned, age) >= worst) {
                        worst = std::max(turned, age);
                        due = c;
                        due_why = turned >= age ? ShadowRedraw::Sun : ShadowRedraw::Age;
                    }
                }
            } else {
                const float turned = glm::length(to_light - to_light_[c]) / shadow_sun_step(texel_[c], to_light);
                const float age = static_cast<float>(frame - drawn_[c]) / static_cast<float>(kShadowKeepFrames);
                if (std::max(turned, age) >= worst) {
                    worst = std::max(turned, age);
                    due = c;
                    due_why = turned >= age ? ShadowRedraw::Sun : ShadowRedraw::Age;
                }
            }
        }
        // It waits a frame while the farthest is drawn for the sun: two maps' edges changing at once show more.
        const bool far_turn = (draw & (1u << kFar)) != 0 && why[kFar] == ShadowRedraw::Sun;
        if (due < kShadowCascades && !far_turn) redraw(due, due_why);
    }
    ++redraws_.frames;
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        if (draw & (1u << c)) {
            ++redraws_.drawn[c][static_cast<std::size_t>(why[c])];
            view_proj_[c] = fitted.view_proj[c];
            to_light_[c] = to_light;
            texel_[c] = fitted.texel_world[static_cast<int>(c)];
            scissor_[c] = fitted.scissor[c];
            drawn_[c] = frame;
            held_[c] = casters[c];
        } else {
            fitted.view_proj[c] = view_proj_[c];
            fitted.texel_world[static_cast<int>(c)] = texel_[c];
            fitted.scissor[c] = scissor_[c];
        }
    }
    valid_ = true;
    contents_ = contents;
    map_size_ = map_size;
    return draw;
}

} // namespace hailstone::render
