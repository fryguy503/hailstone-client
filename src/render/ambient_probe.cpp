#include "render/ambient_probe.h"
#include "render/render_quality.h"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include "assets/zone.h"
#include "render/scene_lighting.h"

namespace hailstone::render {

std::int64_t AmbientProbe::key(int x, int y, int z) {
    return (static_cast<std::int64_t>(x & 0x1fffff) << 42) | (static_cast<std::int64_t>(y & 0x1fffff) << 21) |
           static_cast<std::int64_t>(z & 0x1fffff);
}

void AmbientProbe::add(const glm::vec3& p, std::uint32_t c) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    glm::ivec3 i = glm::ivec3(glm::floor(p / kCell));
    Cell& cell = cells_[key(i.x, i.y, i.z)];
    // 0xAABBGGRR
    cell.sum += glm::vec4(static_cast<float>(c & 0xff), static_cast<float>((c >> 8) & 0xff),
                          static_cast<float>((c >> 16) & 0xff), static_cast<float>(c >> 24)) / 255.0f;
    cell.centre += p;
    cell.count += 1.0f;
}

AmbientProbe::AmbientProbe(const assets::Zone& zone) {
    for (const auto& mesh : zone.terrain)
        for (const auto& v : mesh.vertices)
            if (v.color != 0xffffffffu) add(v.position, v.color);
    for (const auto& p : zone.placements) {
        auto it = zone.objects.find(p.actor);
        if (it == zone.objects.end()) continue;
        const auto& vertices = it->second.vertices;
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            std::uint32_t c = i < p.vertex_colors.size() ? p.vertex_colors[i] : vertices[i].color;
            if (c == 0xffffffffu) continue;
            add(glm::vec3(p.transform * glm::vec4(vertices[i].position, 1.0f)), c);
        }
    }
    for (auto& [k, cell] : cells_) cell.centre /= cell.count;
}

glm::vec4 AmbientProbe::sample(const glm::vec3& p) const {
    if (cells_.empty()) return glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
    glm::ivec3 c = glm::ivec3(glm::floor(p / kCell));
    glm::vec4 sum(0.0f);
    float weight = 0.0f;
    for (int z = -kReach; z <= kReach; ++z)
        for (int y = -kReach; y <= kReach; ++y)
            for (int x = -kReach; x <= kReach; ++x) {
                auto it = cells_.find(key(c.x + x, c.y + y, c.z + z));
                if (it == cells_.end()) continue;
                const Cell& cell = it->second;
                glm::vec3 d = cell.centre - p;
                // Near surfaces count most; a cell's many vertices count a little more than a few.
                float w = std::sqrt(cell.count) / (1.0f + glm::dot(d, d) / (0.5f * kCell * kCell));
                sum += cell.sum / cell.count * w;
                weight += w;
            }
    if (weight <= 0.0f) return glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
    return sum / weight;
}

glm::vec4 ProbeBlend::update(const glm::vec4& sample, float dt) {
    if (sample.w < 0.0f) return valid_ ? current_ : glm::vec4(0.0f);
    glm::vec4 target(glm::vec3(sample), 1.0f + std::clamp(sample.w, 0.0f, 1.0f));
    if (!valid_) {
        current_ = target;
        valid_ = true;
        return current_;
    }
    float k = 1.0f - std::exp(-std::clamp(dt, 0.0f, 1.0f) * 6.0f);
    current_ = glm::mix(current_, target, k);
    return current_;
}

void WorldDetail::update(SceneLighting& lighting, const AmbientProbe& probe, const glm::vec3& eye,
                         const RenderQuality& quality, bool outdoor, float dt) {
    active_ = quality.world_light;
    const float step = std::clamp(dt, 0.0f, 1.0f);
    lighting.detail = {active_ ? 1.0f : 0.0f, quality.world_fx ? 1.0f : 0.0f, outdoor ? 1.0f : 0.0f, 0.0f};
    if (quality.world_fx) {
        for (auto& track : tracks_) track.age += step;
        for (auto& mark : marks_) mark.point.w += step;
    }
    lighting.shadow_params.z = 0.0f;
    lighting.local_origin = glm::vec4(0.0f);
    if (!active_) return;
    lighting.shadow_params.z = 1.0f;
    if (!probe.empty() && glm::all(glm::lessThan(glm::abs(eye), glm::vec3(1e7f)))) {
        constexpr float cell = AmbientProbe::kCell;
        const auto centre = glm::floor(eye / cell) + 0.5f;
        glm::vec4 origin((centre - glm::vec3(3, 3, 1)) * cell, 1.0f / cell);
        if (origin != origin_) {
            // A one-cell step sideways only needs 21 new samples. Copy
            // overlapping cells from the last grid before moving its origin.
            const auto shift = glm::ivec3((glm::vec3(origin) - glm::vec3(origin_)) / cell);
            auto previous = samples_;
            for (unsigned i = 0; i < samples_.size(); ++i) {
                const glm::ivec3 offset(i % 7, (i / 7) % 7, i / 49);
                const auto old = offset + shift;
                if (origin_.w > 0.0f && glm::all(glm::greaterThanEqual(old, glm::ivec3(0))) &&
                    glm::all(glm::lessThan(old, glm::ivec3(7, 7, 3)))) {
                    samples_[i] = previous[static_cast<unsigned>(old.x + 7 * old.y + 49 * old.z)];
                    continue;
                }
                const auto v = probe.sample(glm::vec3(origin) + cell * glm::vec3(offset));
                samples_[i] = v.w < 0.0f ? glm::vec4(0.0f) : glm::vec4(glm::vec3(v), 1.0f + v.w);
            }
            origin_ = origin;
        }
        lighting.local_origin = origin_;
        lighting.local_light = samples_;
    }
    // Adapt to local baked light, never to bright overlays or transient spells.
    const auto v = lighting.probe;
    const float sky = v.w > 0.5f ? std::clamp(v.w - 1.0f, 0.0f, 1.0f) : lighting.detail.z;
    const float luma = glm::dot(glm::vec3(v), glm::vec3(0.2126f, 0.7152f, 0.0722f));
    const float target = 1.0f + (1.0f - sky) * std::clamp(0.30f - 0.45f * luma, 0.0f, 0.25f);
    exposure_ = glm::mix(exposure_, target, 1.0f - std::exp(-step * (target > exposure_ ? 1.2f : 3.0f)));
}

glm::vec4 WorldDetail::grade(glm::vec4 mood, glm::vec3 fog) const {
    if (!active_) return mood;
    const float luma = glm::dot(fog, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    const auto accent = glm::clamp((fog - luma) / (0.15f + luma), -0.6f, 0.6f);
    return glm::vec4(glm::vec3(mood) * (1.0f + 0.08f * accent) * exposure_, mood.a * 1.035f);
}

void WorldDetail::track(std::uint32_t id, glm::vec3 feet, float size) {
    if (!glm::all(glm::lessThan(glm::abs(feet), glm::vec3(1e7f))) || !std::isfinite(size)) return;
    auto* slot = &tracks_.front();
    for (auto& candidate : tracks_) {
        if (candidate.id == id && candidate.age < 0.75f) {
            const auto d = feet - candidate.last;
            const float reach = glm::length(glm::vec2(d));
            candidate.age = 0.0f;
            if (reach < std::clamp(size * 0.32f, 1.2f, 4.0f)) return;
            candidate.last = feet;
            if (reach > 12.0f || std::abs(d.z) > 3.0f) return; // warp or jump
            const auto axis = glm::vec2(d) / reach;
            const float width = std::clamp(size * 0.04f, 0.14f, 0.5f);
            candidate.left = !candidate.left;
            feet += glm::vec3(-axis.y, axis.x, 0.0f) * (candidate.left ? width : -width);
            marks_[next_++ % marks_.size()] = {glm::vec4(feet, 0.0f), glm::vec4(axis, width, 0.0f)};
            return;
        }
        if (candidate.age > slot->age) slot = &candidate;
    }
    if (slot->age >= 0.75f) *slot = {feet, id, 0.0f, false};
}

void WorldDetail::impact(glm::vec3 at, float radius, float delay) {
    if (!glm::all(glm::lessThan(glm::abs(at), glm::vec3(1e7f))) || !std::isfinite(radius)) return;
    if (!std::isfinite(delay)) return;
    marks_[next_++ % marks_.size()] = {glm::vec4(at, -std::max(delay, 0.0f)),
                                       glm::vec4(1, 0, std::clamp(radius, 0.3f, 2.5f), 1)};
}

void WorldDetail::write_marks(SceneLighting& lighting) const {
    unsigned i = 0;
    for (const auto& mark : marks_) {
        if (mark.point.w < 0.0f || mark.point.w >= 4.0f) continue;
        lighting.marks[i] = mark.point;
        lighting.mark_axes[i++] = mark.axis;
    }
    lighting.detail.w = static_cast<float>(i);
}

} // namespace hailstone::render
