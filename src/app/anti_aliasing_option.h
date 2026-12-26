#pragma once

// The Options window's Anti-aliasing choice (display_option / set_display_option "msaa"): Off, 2x MSAA, 4x MSAA or
// SMAA, one choice over two settings, display.msaa (the sample count) and display.smaa (render/smaa.h). They are one
// choice because they do not add up: the renderer runs SMAA only on a picture drawn with one sample.

#include <algorithm>
#include <array>
#include <cstddef>

#include "render/smaa.h"

namespace hailstone::app {

// The MSAA choices' sample counts, in the window's order (at most render::kMaxMsaa); Off is one sample.
inline constexpr std::array<int, 3> kMsaaChoiceSamples = {1, 2, 4};
// SMAA comes after the MSAA choices, so the indices of a hailstone.ini from before SMAA keep their meaning.
inline constexpr int kSmaaChoice = static_cast<int>(kMsaaChoiceSamples.size());
inline constexpr int kLastAntiAliasingChoice = kSmaaChoice;
// What SMAA draws with: one sample, as Off.
inline constexpr int kSmaaSamples = kMsaaChoiceSamples.front();

// What a choice saves.
struct AntiAliasingSetting {
    int msaa_samples = kSmaaSamples;
    render::SmaaPreset smaa = render::SmaaPreset::Off;
};

// What a hailstone.ini that names neither key has: SMAA, which costs a small part of what MSAA does (docs/graphics.md
// "SMAA").
inline constexpr AntiAliasingSetting kDefaultAntiAliasing{kSmaaSamples, render::kDefaultSmaaPreset};

// display.smaa's preset where it is not saved: the default's, but off beside a saved display.msaa. That sample count is
// a choice made before SMAA was one (or --msaa's), and its Off stays off.
inline constexpr render::SmaaPreset unsaved_smaa_preset(bool msaa_saved) {
    return msaa_saved ? render::SmaaPreset::Off : kDefaultAntiAliasing.smaa;
}

// The choice the window shows. SMAA only on one sample: with more, the renderer ignores display.smaa and the MSAA
// is what the player sees. Otherwise the largest MSAA choice not above the samples, so a hand-edited 8 shows as 4x.
inline constexpr int anti_aliasing_choice(int msaa_samples, render::SmaaPreset smaa) {
    if (msaa_samples <= kSmaaSamples && smaa != render::SmaaPreset::Off) return kSmaaChoice;
    int best = 0;
    for (int i = 0; i < static_cast<int>(kMsaaChoiceSamples.size()); ++i)
        if (kMsaaChoiceSamples[i] <= msaa_samples) best = i;
    return best;
}

// What `choice` saves, `current` being display.smaa now; a choice out of range counts as the nearest. SMAA keeps a
// preset set in hailstone.ini or by --smaa (the window has no preset of its own) and takes the default after Off.
inline constexpr AntiAliasingSetting anti_aliasing_setting(int choice, render::SmaaPreset current) {
    const int clamped = std::clamp(choice, 0, kLastAntiAliasingChoice);
    if (clamped == kSmaaChoice)
        return {kSmaaSamples, current != render::SmaaPreset::Off ? current : render::kDefaultSmaaPreset};
    return {kMsaaChoiceSamples[static_cast<std::size_t>(clamped)], render::SmaaPreset::Off};
}

// Whether going from choice `from` to `to` changes the sample count, which is taken at start-up (the renderers'
// pipelines are built for it): only that needs a restart. Off and SMAA both draw with one sample, and SMAA's preset
// applies at once.
inline constexpr bool anti_aliasing_needs_restart(int from, int to) {
    return anti_aliasing_setting(from, render::SmaaPreset::Off).msaa_samples
        != anti_aliasing_setting(to, render::SmaaPreset::Off).msaa_samples;
}

} // namespace hailstone::app
