#pragma once

namespace hailstone::game {
struct Appearance;
struct AppearanceData;
}

namespace hailstone::assets {

struct CharacterModel;

// Which items the rig can display. A shield can fall back to the left hand, but
// a left-hand item cannot use a shield-only point.
struct HandPoints {
    bool primary, secondary, shield;

    static HandPoints for_model(const CharacterModel& model, const game::AppearanceData* data = nullptr);
    // Remove unsupported slots from a copy used for dressing, never from the spawn.
    void resolve(game::Appearance& look, const game::AppearanceData* data) const;
};

} // namespace hailstone::assets
