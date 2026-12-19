#pragma once

// Hailstone: particle sets. The six particle settings of the Options window (the spell, environment and actor
// densities and the three per-source spell densities) can differ by the player's grouping: solo, in a group, in a
// raid. Solo is the normal settings (display.<option>); the group and raid sets hold an entry per setting
// (display.group.<option>, display.raid.<option>, a choice 0..3), and a setting with no entry follows the solo value.
// The original has one value per setting; this is Hailstone's own (docs/graphics.md "Particle sets").

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "game/option_commands.h"

namespace hailstone::game {

enum class ParticleSet : std::uint8_t { Solo, Group, Raid };
inline constexpr std::size_t kParticleSetCount = 3;
inline constexpr std::array<std::string_view, kParticleSetCount> kParticleSetNames = {"solo", "group", "raid"};

// The settings a set covers, in the Options window's order (display_option names).
inline constexpr std::size_t kParticleSetOptionCount = 6;
inline constexpr std::array<std::string_view, kParticleSetOptionCount> kParticleSetOptions = {
    "spell_particle_density", "spell_particles_self", "spell_particles_players",
    "spell_particles_npcs",   "environment_particle_density", "actor_particle_density"};

// Each setting's value, 0 none .. 1 all (a density, or a choice's particle_density_value).
using ParticleSetValues = std::array<float, kParticleSetOptionCount>;
// A group or raid set's entries: a choice 0..3, or -1 for none (the solo value).
inline constexpr int kParticleSetSameAsSolo = -1;
using ParticleSetChoices = std::array<int, kParticleSetOptionCount>;

// The set in force: a raid over a group over solo.
inline ParticleSet particle_set_for(bool in_group, bool in_raid) {
    if (in_raid) return ParticleSet::Raid;
    return in_group ? ParticleSet::Group : ParticleSet::Solo;
}

inline std::string_view particle_set_name(ParticleSet s) { return kParticleSetNames[static_cast<std::size_t>(s)]; }

// The setting's index in kParticleSetOptions; nullopt for another name.
inline std::optional<std::size_t> particle_set_option_index(std::string_view option) {
    for (std::size_t i = 0; i < kParticleSetOptionCount; ++i)
        if (kParticleSetOptions[i] == option) return i;
    return std::nullopt;
}

// A group or raid set's Options entry ("group.spell_particle_density"): the set and the setting's index; nullopt for
// anything else (solo's entries are the plain names).
inline std::optional<std::pair<ParticleSet, std::size_t>> parse_particle_set_option(std::string_view name) {
    for (ParticleSet s : {ParticleSet::Group, ParticleSet::Raid}) {
        std::string_view set = particle_set_name(s);
        if (name.size() > set.size() + 1 && name.starts_with(set) && name[set.size()] == '.')
            if (auto i = particle_set_option_index(name.substr(set.size() + 1))) return std::pair{s, *i};
    }
    return std::nullopt;
}

// The hailstone.ini key of a group or raid set's entry.
inline std::string particle_set_key(ParticleSet s, std::size_t option) {
    return "display." + std::string(particle_set_name(s)) + "." + std::string(kParticleSetOptions[option]);
}

// A saved entry's choice: 0..3, else (none, out of range) the solo value.
inline int particle_set_choice(std::optional<int> saved) {
    return saved && *saved >= 0 && *saved <= 3 ? *saved : kParticleSetSameAsSolo;
}

// The values in force: each set entry's choice over the solo value.
inline ParticleSetValues resolve_particle_set(const ParticleSetValues& solo, const ParticleSetChoices& set) {
    ParticleSetValues out = solo;
    for (std::size_t i = 0; i < kParticleSetOptionCount; ++i)
        if (set[i] != kParticleSetSameAsSolo) out[i] = particle_density_value(set[i]);
    return out;
}

} // namespace hailstone::game
