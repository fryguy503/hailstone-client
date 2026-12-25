#include "render/actor_surface_table.h"

#include <algorithm>

#include "assets/character.h"
#include "assets/model.h"
#include "core/log.h"
#include "render/actor_draw.h"

namespace hailstone::render {

bool actor_takes_clip_looks(const ActorDraw& a) {
    if (a.clip && !a.clip->part_looks.empty()) return true;
    return a.previous_clip && a.blend < 1.0f && !a.previous_clip->part_looks.empty();
}

bool actor_clip_names_part(const ActorDraw& a, const assets::MaterialAnimation* animation) {
    auto names = [&](const assets::AnimationClip* clip) {
        return clip && std::any_of(clip->part_looks.begin(), clip->part_looks.end(),
                                   [&](const assets::ClipPartLook& p) { return p.animation == animation; });
    };
    return names(a.clip) || (a.blend < 1.0f && names(a.previous_clip));
}

void actor_part_look(const assets::MaterialAnimation& animation, std::uint64_t time_ms, const ActorDraw* clip_of,
                     glm::vec4& color, glm::mat3& uv) {
    color = glm::vec4(1.0f);
    uv = glm::mat3(1.0f);
    animation.sample(time_ms, color, uv);
    if (!clip_of || !clip_of->clip || clip_of->clip->source_sequence < 0 || !actor_clip_names_part(*clip_of, &animation))
        return;
    const auto sequence = static_cast<std::size_t>(clip_of->clip->source_sequence);
    const std::uint32_t sequence_ms = assets::clip_source_time_ms(*clip_of->clip, clip_of->time, clip_of->loop);
    // Mixed with the clip it blends out of, track by track (CM2Model::AnimateMT's root bone blend).
    const auto from =
        assets::clip_blend_from(clip_of->previous_clip, clip_of->previous_time, clip_of->previous_loop, clip_of->blend);
    glm::vec4 on_clip(1.0f);
    glm::mat3 uv_on_clip(1.0f);
    if (animation.sample_in(sequence, sequence_ms, time_ms, from ? &*from : nullptr, on_clip, uv_on_clip)) {
        color = on_clip;
        uv = uv_on_clip;
    }
}

void ActorSurfaceTable::begin() {
    records_.assign(1, ActorSurface{});
    hidden_.assign(1, 0);
    faded_.assign(1, 0);
}

std::optional<std::uint32_t> ActorSurfaceTable::add(std::size_t count, const std::function<Part(std::size_t)>& part,
                                                    std::uint64_t time_ms, const ActorDraw* clip_of) {
    const auto offset = actor_surface_range(records_.size(), count);
    if (!offset) {
        if (!reported_) {
            log::warn("actor armor surface table full; further meshes use their base material lighting");
            reported_ = true;
        }
        return std::nullopt;
    }
    records_.reserve(records_.size() + count);
    hidden_.resize(records_.size() + count, 0);
    faded_.resize(records_.size() + count, 0);
    for (std::size_t k = 0; k < count; ++k) {
        const Part p = part(k);
        ActorSurface now = *p.surface;
        if (p.animation) {
            glm::vec4 color;
            glm::mat3 uv;
            actor_part_look(*p.animation, time_ms, clip_of, color, uv);
            set_actor_surface_look(now, color, uv);
            hidden_[*offset + k] = now.tint.a < kActorSurfaceUnseenAlpha ? 1 : 0;
            faded_[*offset + k] = p.opaque && now.tint.a < kActorSurfaceFadedAlpha ? 1 : 0;
        }
        records_.push_back(now);
    }
    return offset;
}

} // namespace hailstone::render
