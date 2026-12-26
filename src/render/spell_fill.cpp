#include "render/spell_fill.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include "render/particle_geometry.h"

namespace hailstone::render {

namespace {

constexpr float kTrigger = 150.0f;
constexpr float kFull = 300.0f;
constexpr float kGoal = 40.0f;
constexpr float kOwnFloor = 0.25f;
constexpr double kHalfTime = 0.15;
constexpr double kDoubleTime = 0.5;
constexpr float kBand = 0.15f;

} // namespace

float spell_fill_limit(float total) {
    if (total <= kTrigger) return total;
    if (total >= kFull) return kGoal;
    return kTrigger - (total - kTrigger) * (kTrigger - kGoal) / (kFull - kTrigger);
}

float spell_fill_rest(float limit, float own) { return std::max(limit - own, limit * kOwnFloor); }

float spell_fill_cap(std::span<const float> ascending, float rest) {
    const std::size_t n = ascending.size();
    if (n == 0) return std::numeric_limits<float>::infinity();
    float sum = 0.0f;
    for (float f : ascending) sum += f;
    if (sum <= rest) return std::numeric_limits<float>::infinity();
    const float below = rest / static_cast<float>(n);
    if (below <= ascending[0]) return below;
    float prefix = 0.0f;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        prefix += ascending[i];
        const float count = static_cast<float>(n - 1 - i);
        const float c = (rest - prefix) / count;
        if (c <= ascending[i + 1]) return std::max(c, ascending[i]);
    }
    return ascending.back();
}

float spell_keep_step(float current, float target, float dt) {
    if (dt <= 0.0f) return current;
    if (target < current) {
        const float down = current * static_cast<float>(std::pow(0.5, static_cast<double>(dt) / kHalfTime));
        return std::max(target, down);
    }
    if (target > current) {
        const float up = current * static_cast<float>(std::pow(2.0, static_cast<double>(dt) / kDoubleTime));
        return std::min(target, up);
    }
    return current;
}

float spell_keep_upper(float keep) { return std::min(1.0f, (1.0f + kBand) * keep); }

float spell_keep_alpha(float rank, float keep) {
    if (keep >= 1.0f) return 1.0f;
    if (keep <= 0.0f) return 0.0f;
    const float upper = spell_keep_upper(keep);
    if (rank >= upper) return 0.0f;
    const float lower = 2.0f * keep - upper;
    if (rank <= lower) return 1.0f;
    return (upper - rank) / (upper - lower);
}

float particle_screen_share(const game::Particle& p, std::uint32_t billboard, float depth_offset,
                            const glm::vec3& right, const glm::vec3& up, const glm::vec3& eye,
                            const glm::mat4& view_proj) {
    std::array<glm::vec3, 4> corners;
    if (!particle_corners(p, billboard, right, up, corners)) return 0.0f;
    if (depth_offset != 0.0f) {
        const glm::vec3 forward = glm::cross(up, right);
        const float z = glm::dot(p.position - eye, forward);
        if (z > 0.0f) {
            const float k = (z - depth_offset) / z;
            if (k <= 0.0f) return 0.0f;
            for (auto& v : corners) v = eye + (v - eye) * k;
        }
    }
    std::array<glm::vec2, 4> ndc;
    for (std::size_t i = 0; i < 4; ++i) {
        const glm::vec4 clip = view_proj * glm::vec4(corners[i], 1.0f);
        if (clip.w <= 0.05f) return 1.0f;
        ndc[i] = glm::vec2(clip.x, clip.y) / clip.w;
    }
    float twice = 0.0f;
    for (std::size_t i = 0; i < 4; ++i) {
        const glm::vec2& a = ndc[i];
        const glm::vec2& b = ndc[(i + 1) % 4];
        twice += a.x * b.y - b.x * a.y;
    }
    const float quad_area = std::abs(twice) * 0.5f;
    float min_x = ndc[0].x, max_x = ndc[0].x, min_y = ndc[0].y, max_y = ndc[0].y;
    for (const auto& v : ndc) {
        min_x = std::min(min_x, v.x);
        max_x = std::max(max_x, v.x);
        min_y = std::min(min_y, v.y);
        max_y = std::max(max_y, v.y);
    }
    const float width = std::max(0.0f, std::min(max_x, 1.0f) - std::max(min_x, -1.0f));
    const float height = std::max(0.0f, std::min(max_y, 1.0f) - std::max(min_y, -1.0f));
    return std::min(quad_area, width * height) * 0.25f;
}

void SpellFillBudget::reset() {
    entries_.clear();
    groups_.clear();
    shares_.clear();
    others_.clear();
    emitter_keep_.clear();
    last_seconds_ = 0.0;
    started_ = false;
    cuts_ = false;
}

void SpellFillBudget::step(const SpellFill& f, std::span<const game::Emitter> emitters,
                           std::span<const std::uint32_t> shown, std::span<const float> fill) {
    if (!f.limited) {
        reset();
        return;
    }
    entries_.clear();
    for (std::size_t ei = 0; ei < emitters.size(); ++ei) {
        if (ei >= shown.size() || shown[ei] == 0) continue;
        const auto group = emitters[ei].key.spell_group();
        if (!group) continue;
        entries_.push_back({*group, static_cast<std::uint32_t>(ei)});
    }
    std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
        if (a.group != b.group) return a.group < b.group;
        return a.emitter < b.emitter;
    });
    groups_.clear();
    for (std::size_t i = 0; i < entries_.size();) {
        const std::uint64_t group = entries_[i].group;
        const std::uint32_t caster = static_cast<std::uint32_t>(group >> 32);
        bool own = f.player != 0 && caster == f.player;
        float sum = 0.0f;
        std::size_t j = i;
        while (j < entries_.size() && entries_[j].group == group) {
            const std::size_t ei = entries_[j].emitter;
            if (ei < fill.size()) sum += fill[ei];
            if (ei < emitters.size() && emitters[ei].own_pet) own = true;
            ++j;
        }
        groups_.push_back({group, sum, 1.0f, 1.0f, own});
        i = j;
    }
    float total = 0.0f, own = 0.0f;
    for (const auto& g : groups_) {
        total += g.fill;
        if (g.own) own += g.fill;
    }
    if (total <= kTrigger) {
        for (auto& g : groups_) g.target = 1.0f;
    } else {
        const float limit = spell_fill_limit(total);
        const float rest = spell_fill_rest(limit, own);
        others_.clear();
        for (auto& g : groups_) {
            if (g.own) g.target = 1.0f;
            else others_.push_back(g.fill);
        }
        std::sort(others_.begin(), others_.end());
        const float cap = spell_fill_cap(others_, rest);
        for (auto& g : groups_) {
            if (g.own) continue;
            if (!std::isfinite(cap) || !(g.fill > 0.0f)) g.target = 1.0f;
            else g.target = std::min(1.0f, cap / g.fill);
        }
    }
    const double dt = started_ ? std::max(f.seconds - last_seconds_, 0.0) : 0.0;
    last_seconds_ = f.seconds;
    started_ = true;
    std::size_t prev = 0;
    for (auto& g : groups_) {
        while (prev < shares_.size() && shares_[prev].first < g.group) ++prev;
        if (prev < shares_.size() && shares_[prev].first == g.group)
            g.keep = spell_keep_step(shares_[prev].second, g.target, static_cast<float>(dt));
        else
            g.keep = g.target;
    }
    shares_.clear();
    cuts_ = false;
    for (const auto& g : groups_) {
        shares_.emplace_back(g.group, g.keep);
        if (g.keep < 1.0f) cuts_ = true;
    }
    emitter_keep_.assign(emitters.size(), 1.0f);
    std::size_t gi = 0;
    for (const auto& e : entries_) {
        while (gi < groups_.size() && groups_[gi].group < e.group) ++gi;
        if (gi < groups_.size() && groups_[gi].group == e.group) emitter_keep_[e.emitter] = groups_[gi].keep;
    }
}

bool SpellFillBudget::cuts() const { return cuts_; }

float SpellFillBudget::keep(std::size_t emitter) const {
    return emitter < emitter_keep_.size() ? emitter_keep_[emitter] : 1.0f;
}

} // namespace hailstone::render
