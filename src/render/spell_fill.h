#pragma once

// A fair fill budget for crowded spell effects: each spell effect (one caster and one spell) is measured by the share
// of the screen its particles cover; when the effects together cover too much, the largest ones are thinned by a
// fixed rank per particle and a fading edge. The player's own spells and spells cast by the player's pets stay whole.
// Used by ParticleStreamBuilder.

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "game/particles.h"

namespace hailstone::render {

struct SpellFill {
    bool limited = false;
    std::uint32_t player = 0;
    double seconds = 0.0; // a running clock
};

// The budget for `total` screens covered: total itself up to the trigger, falling to the goal at the full point.
float spell_fill_limit(float total);
// What the effects other than the player's get: max(limit - own, limit / 4).
float spell_fill_rest(float limit, float own);
// The largest cap c with sum(min(fill, c)) = rest over the ascending fills; infinity when the sum is at most rest.
float spell_fill_cap(std::span<const float> ascending, float rest);
// Moves `current` toward `target` by time: down at most half in 0.15 s, up at most double in 0.5 s.
float spell_keep_step(float current, float target, float dt);
// The highest rank kept at share `keep`: min(1, 1.15 keep).
float spell_keep_upper(float keep);
// The alpha of a particle of `rank` at share `keep`: 1 for keep >= 1; 0 for keep <= 0 or rank >= upper.
float spell_keep_alpha(float rank, float keep);
// The particle quad's share of the screen (0..1), corners projected and clipped to the screen; 0: shows nothing.
float particle_screen_share(const game::Particle&, std::uint32_t billboard, float depth_offset, const glm::vec3& right,
                            const glm::vec3& up, const glm::vec3& eye, const glm::mat4& view_proj);

class SpellFillBudget {
public:
    void step(const SpellFill&, std::span<const game::Emitter>, std::span<const std::uint32_t> shown,
              std::span<const float> fill);
    bool cuts() const;                       // whether any emitter's keep is below 1
    float keep(std::size_t emitter) const;   // 1 when nothing is cut
    void reset();

private:
    struct Entry {
        std::uint64_t group;
        std::uint32_t emitter;
    };
    struct Group {
        std::uint64_t group;
        float fill;
        float keep;
        float target;
        bool own; // the caster is the player, or an emitter in view is the player's own pet
    };
    std::vector<Entry> entries_;
    std::vector<Group> groups_;
    std::vector<std::pair<std::uint64_t, float>> shares_; // last build's (group, keep), sorted by group
    std::vector<float> others_;                           // the other effects' fills, sorted
    std::vector<float> emitter_keep_;
    double last_seconds_ = 0.0;
    bool started_ = false;
    bool cuts_ = false;
};

} // namespace hailstone::render
