#include "app/camera_obstruction.h"

#include <algorithm>
#include <cmath>

#include "app/drawn_actors.h"
#include "game/group.h"
#include "game/race_models.h"
#include "game/social.h"
#include "game/world_state.h"
#include "render/corpse_pose.h"

namespace hailstone::app {
namespace {

// A narrow corridor from the lens towards the player's eyes and upper body. Stop short of the
// head so a normal helmet does not make itself transparent at rest.
struct SightLine {
    glm::vec3 from, to;
    float width;

    bool crosses(const glm::mat4& frame, const glm::vec3& lo, const glm::vec3& hi) const {
        // Clip the segment against the box in the item's frame. Transform the padding too, since
        // a seat or a hand may be scaled. A singular animation key has no usable bounds.
        if (!(std::abs(glm::determinant(glm::mat3(frame))) > 1e-10f)) return false;
        const auto inv = glm::inverse(frame);
        const auto origin = glm::vec3(inv * glm::vec4(from, 1.0f));
        const auto delta = glm::mat3(inv) * (to - from);
        const auto axes = glm::transpose(glm::mat3(inv));
        float near_t = 0.0f, far_t = 1.0f;
        for (int i = 0; i < 3; ++i) {
            const float pad = width * glm::length(axes[i]);
            const float a = lo[i] - pad - origin[i], b = hi[i] + pad - origin[i];
            if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(delta[i])) return false;
            if (std::abs(delta[i]) < 1e-6f) {
                if (a > 0.0f || b < 0.0f) return false;
                continue;
            }
            const float start = a / delta[i], end = b / delta[i];
            near_t = std::max(near_t, std::min(start, end));
            far_t = std::min(far_t, std::max(start, end));
            if (near_t > far_t) return false;
        }
        return true;
    }
};

bool alive(const game::Spawn& s) {
    return !s.removal_pending && !render::spawn_dead(s.is_corpse, s.stand_state);
}

bool in_roster(const CameraSight& sight, const game::Spawn& s) {
    if (s.id == sight.opponent || s.pvp || !alive(s) || (s.is_npc && !s.mercenary)) return false;
    if (sight.group && sight.group->active) {
        for (const auto& member : sight.group->slots)
            if (!member.offline && !member.name.empty() && member.merc == s.mercenary &&
                game::display_name_iequals(s.name, member.name)) return true;
    }
    return sight.raid && sight.raid->active && !s.mercenary && sight.raid->is_member(game::display_name(s.name));
}

bool friendly(const game::WorldState& world, const CameraSight& sight, const game::Spawn& s,
              const render::CameraFadeSettings& settings) {
    if (s.rider_id || s.pvp || s.id == sight.opponent || !alive(s)) return false;
    if (!s.is_npc && !s.mercenary) return settings.allies && in_roster(sight, s);
    // A mount can have a master or temporarily lose its rider. Never classify one as an allied pet.
    if (!settings.pets || (!s.pet_owner_id && !s.mercenary) || game::is_mount_race(s.race) ||
        game::Spawn::GetSpawnType(&s) == game::eSpawnType::MOUNT) return false;
    if (!s.pet_owner_id) return s.mercenary && in_roster(sight, s);
    if (s.pet_owner_id == world.player_id) return true;
    const auto it = world.spawns.find(s.pet_owner_id);
    return it != world.spawns.end() && in_roster(sight, it->second);
}

} // namespace

render::CameraFadeView camera_obstruction(render::CameraFadeState& state, const render::CameraFadeSettings& settings,
                                         const game::WorldState& world, const DrawnActors& actors,
                                         const CameraSight& sight, float dt) {
    const auto* player = world.player();
    if (!settings.enabled || !player || !alive(*player) || world.view_spawn_id() != player->id) {
        state.clear();
        return {};
    }
    state.begin();
    const float size = player->size > 0.0f ? player->size : 6.0f;
    const float floor = static_cast<float>(std::clamp(settings.minimum, 5, 80)) * 0.01f;
    const float distance = glm::distance(sight.camera, sight.eye);
    // First person has no pull-back segment. Only the immediate foreground can obstruct that view.
    const glm::vec3 focus = sight.first_person ? sight.camera + sight.forward * (size * 0.75f) : sight.eye;
    const auto line = [&](glm::vec3 point) {
        const float extent = glm::distance(sight.camera, point);
        const float t = sight.first_person ? 1.0f : extent > 0.0f ? std::max(0.0f, 1.0f - size * 0.19f / extent) : 0.0f;
        return SightLine{sight.camera, glm::mix(sight.camera, point, t), size * 0.045f};
    };
    const auto eyes = line(focus);
    const auto chest = line(focus - glm::vec3(0, 0, size * (sight.first_person ? 0.08f : 0.24f)));
    const auto blocked = [&](const glm::mat4& matrix, glm::vec3 lo, glm::vec3 hi) {
        return eyes.crosses(matrix, lo, hi) || chest.crosses(matrix, lo, hi);
    };

    if (!sight.first_person && player->id != world.target_id && (settings.self || settings.equipment)) {
        render::CameraFade target;
        if (settings.self && distance < size * 0.44f) target.body = floor + 0.05f;
        DrawnActors::Drawn drawn;
        if (settings.equipment && actors.drawn(player->id, drawn) && drawn.mesh && !drawn.hands) {
            for (const auto& item : drawn.mesh->attachments) {
                glm::mat4 matrix;
                if (item.bone < 0 || !actors.drawn_bone(player->id, item.bone, matrix) ||
                    !blocked(matrix, item.lo, item.hi)) continue;
                switch (item.slot) {
                case assets::AttachmentSlot::Primary: target.primary = floor; break;
                case assets::AttachmentSlot::Secondary: target.secondary = floor; break;
                case assets::AttachmentSlot::Head: target.head = floor; break;
                default: break;
                }
            }
        }
        state.step(player->id, player->incarnation, target, dt);
    }

    // Use the body's own bounds. The picking sphere includes weapon reach, so on its own it
    // would fade a whole player for a sword well to one side of the view.
    const float reach = glm::distance(sight.camera, focus) + size;
    auto body = [&](const game::Spawn& s, float opacity) {
        glm::vec3 origin;
        float radius;
        if (!actors.bounds(s.id, origin, radius)) return;
        render::CameraFade target;
        if (glm::distance(origin, sight.camera) <= reach + radius) {
            const auto* model = actors.drawn_model(s.id);
            // A rider uses the saddle's full transform, including scale, in place of its own.
            glm::mat4 frame;
            if (model && actors.drawn_transform(s.id, frame) && blocked(frame, model->bounds_min, model->bounds_max))
                target.body = opacity;
        }
        state.step(s.id, s.incarnation, target, dt);
    };
    if ((settings.allies || settings.pets) && !sight.pvp && !player->pvp) {
        for (const auto& [id, s] : world.spawns) {
            if (id == player->id || id == player->mount_id || id == world.target_id) continue;
            if (friendly(world, sight, s, settings)) body(s, floor + 0.10f);
        }
    }
    return state.finish();
}

} // namespace hailstone::app
