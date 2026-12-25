#pragma once

// The frame's surface table the character shaders read (shaders/actor_surface.glsl: the ActorSurface records after the
// scene's lighting), without a GPU: record 0 the plain material, then a table of a mesh's parts' records with the
// animated ones (an M2 batch's colour, fade and moving texture) sampled this frame. A spawn whose clip changes its
// parts' look draws them on the clip's M2 sequence (AnimationClip::part_looks). Vulkan's render::ActorRenderer
// uploads it; the Direct3D 12 path samples the same looks (actor_part_look) onto its vertices.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/actor_surface.h"

namespace hailstone::assets { class MaterialAnimation; }

namespace hailstone::render {

struct ActorDraw;

// Whether `a`'s clip (or the one it blends out of) changes any part's look: the spawn then needs a table of its own.
bool actor_takes_clip_looks(const ActorDraw& a);
// Whether `a`'s clip (or the one it blends out of) changes the part of `animation`.
bool actor_clip_names_part(const ActorDraw& a, const assets::MaterialAnimation* animation);
// An animated part's look at `time_ms` on the scene's clock, or on `clip_of`'s M2 sequence (mixed with the clip it blends
// out of) when its clip names the part. `clip_of` may be null.
void actor_part_look(const assets::MaterialAnimation& animation, std::uint64_t time_ms, const ActorDraw* clip_of,
                     glm::vec4& color, glm::mat3& uv);

class ActorSurfaceTable {
public:
    struct Part {
        const ActorSurface* surface = nullptr;                 // its record at rest
        const assets::MaterialAnimation* animation = nullptr; // an M2 batch's, or null
        bool opaque = false;                                   // drawn in the opaque pass
    };

    void begin(); // record 0 only
    // A table of `count` parts (`part(k)`) at the end of the frame's, sampled at `time_ms` (and on `clip_of`'s clip,
    // which may be null). Its first record, or nullopt when it does not fit (said once in the log).
    std::optional<std::uint32_t> add(std::size_t count, const std::function<Part(std::size_t)>& part,
                                     std::uint64_t time_ms, const ActorDraw* clip_of);
    std::span<const ActorSurface> records() const { return records_; }
    // Record `index`'s part is not drawn this frame (an animated alpha under kActorSurfaceUnseenAlpha), or, opaque,
    // is drawn blended (under kActorSurfaceFadedAlpha). Record 0 is neither.
    bool hidden(std::size_t index) const { return index < hidden_.size() && hidden_[index]; }
    bool faded(std::size_t index) const { return index < faded_.size() && faded_[index]; }

private:
    std::vector<ActorSurface> records_;
    std::vector<std::uint8_t> hidden_, faded_;
    bool reported_ = false;
};

} // namespace hailstone::render
