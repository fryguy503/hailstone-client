// The Options window's Anti-aliasing choice over display.msaa and display.smaa (app/anti_aliasing_option.h).
#include <doctest/doctest.h>

#include "app/anti_aliasing_option.h"

using namespace hailstone;
using app::anti_aliasing_choice;
using app::anti_aliasing_needs_restart;
using app::anti_aliasing_setting;
using app::kSmaaChoice;
using render::SmaaPreset;

namespace {
constexpr int kOffChoice = 0;
constexpr int kMsaa2Choice = 1;
constexpr int kMsaa4Choice = 2;
} // namespace

TEST_CASE("Anti-aliasing option: the choice shown for the saved settings") {
    CHECK(anti_aliasing_choice(1, SmaaPreset::Off) == kOffChoice);
    CHECK(anti_aliasing_choice(2, SmaaPreset::Off) == kMsaa2Choice);
    CHECK(anti_aliasing_choice(4, SmaaPreset::Off) == kMsaa4Choice);
    CHECK(anti_aliasing_choice(8, SmaaPreset::Off) == kMsaa4Choice); // a hand-edited count: the largest not above
    CHECK(anti_aliasing_choice(3, SmaaPreset::Off) == kMsaa2Choice);
    CHECK(anti_aliasing_choice(0, SmaaPreset::Off) == kOffChoice);
    CHECK(anti_aliasing_choice(1, SmaaPreset::High) == kSmaaChoice);
    CHECK(anti_aliasing_choice(1, SmaaPreset::Low) == kSmaaChoice);
    // With more than one sample the renderer ignores display.smaa: the MSAA is what shows.
    CHECK(anti_aliasing_choice(2, SmaaPreset::Ultra) == kMsaa2Choice);
    CHECK(anti_aliasing_choice(4, SmaaPreset::High) == kMsaa4Choice);
}

TEST_CASE("Anti-aliasing option: SMAA by default") {
    constexpr auto standard = app::kDefaultAntiAliasing;
    CHECK(anti_aliasing_choice(standard.msaa_samples, standard.smaa) == kSmaaChoice);
    CHECK(standard.smaa == render::kDefaultSmaaPreset);
    CHECK(app::unsaved_smaa_preset(false) == render::kDefaultSmaaPreset);
    // A sample count saved before SMAA was a choice: Off stays off.
    CHECK(anti_aliasing_choice(1, app::unsaved_smaa_preset(true)) == kOffChoice);
}

TEST_CASE("Anti-aliasing option: what each choice saves") {
    CHECK(anti_aliasing_setting(kOffChoice, SmaaPreset::Off).msaa_samples == 1);
    CHECK(anti_aliasing_setting(kMsaa2Choice, SmaaPreset::Off).msaa_samples == 2);
    CHECK(anti_aliasing_setting(kMsaa4Choice, SmaaPreset::Off).msaa_samples == 4);
    // An MSAA choice or Off turns SMAA off, whatever preset was set.
    CHECK(anti_aliasing_setting(kOffChoice, SmaaPreset::High).smaa == SmaaPreset::Off);
    CHECK(anti_aliasing_setting(kMsaa4Choice, SmaaPreset::Medium).smaa == SmaaPreset::Off);
    const app::AntiAliasingSetting smaa = anti_aliasing_setting(kSmaaChoice, SmaaPreset::Off);
    CHECK(smaa.msaa_samples == 1);
    CHECK(smaa.smaa == render::kDefaultSmaaPreset);
}

TEST_CASE("Anti-aliasing option: SMAA keeps a preset already set") {
    CHECK(anti_aliasing_setting(kSmaaChoice, SmaaPreset::Low).smaa == SmaaPreset::Low);
    CHECK(anti_aliasing_setting(kSmaaChoice, SmaaPreset::Ultra).smaa == SmaaPreset::Ultra);
}

TEST_CASE("Anti-aliasing option: a choice out of range counts as the nearest") {
    CHECK(anti_aliasing_setting(-1, SmaaPreset::Off).msaa_samples == 1);
    CHECK(anti_aliasing_setting(-1, SmaaPreset::Off).smaa == SmaaPreset::Off);
    const app::AntiAliasingSetting past = anti_aliasing_setting(kSmaaChoice + 1, SmaaPreset::Off);
    CHECK(past.msaa_samples == 1);
    CHECK(past.smaa == render::kDefaultSmaaPreset);
}

TEST_CASE("Anti-aliasing option: the saved settings show the choice that saved them") {
    for (int choice = kOffChoice; choice <= kSmaaChoice; ++choice) {
        const app::AntiAliasingSetting saved = anti_aliasing_setting(choice, SmaaPreset::Off);
        CHECK_MESSAGE(anti_aliasing_choice(saved.msaa_samples, saved.smaa) == choice, choice);
    }
}

TEST_CASE("Anti-aliasing option: only a change of the sample count needs a restart") {
    CHECK_FALSE(anti_aliasing_needs_restart(kOffChoice, kSmaaChoice));
    CHECK_FALSE(anti_aliasing_needs_restart(kSmaaChoice, kOffChoice));
    CHECK_FALSE(anti_aliasing_needs_restart(kMsaa2Choice, kMsaa2Choice));
    CHECK(anti_aliasing_needs_restart(kOffChoice, kMsaa2Choice));
    CHECK(anti_aliasing_needs_restart(kSmaaChoice, kMsaa4Choice));
    CHECK(anti_aliasing_needs_restart(kMsaa4Choice, kSmaaChoice));
    CHECK(anti_aliasing_needs_restart(kMsaa2Choice, kMsaa4Choice));
}
