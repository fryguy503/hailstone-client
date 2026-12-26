// Options > Graphics' Apply (app/graphics_apply.h): which saved settings it can make in the game, and the settings a
// lost device soon after it, or a renderer that cannot be made, goes back to. The renderer's rebuild itself (ClientApp::recover_device) needs a GPU and
// is not driven here.

#include <doctest/doctest.h>

#include <chrono>
#include <stdexcept>
#include <string>

#include "app/graphics_apply.h"
#include "core/addon_switch.h"
#include "core/config.h"
#include "scratch_dir.h"

using namespace hailstone;
using app::GraphicsApply;
using std::chrono::seconds;

namespace {
Config config(std::string_view text) {
    Config c;
    c.parse(text);
    return c;
}
} // namespace

TEST_CASE("graphics apply: an upscaler switched off is the renderer's fallback for a missing one, until it is on again") {
    AddonSwitches off;
    off.set_off(AddonKind::Upscaler, "Xess", true);
    const Config c = config("display.upscaler=xess\n");
    const auto g = app::restart_graphics(c, 4, off);
    CHECK(g.upscaler == render::Upscaler::Fsr3); // render::provider_fallback: FSR 3.1 (Taa where the GPU lacks it)
    CHECK(g.provider.empty());
    CHECK(c.get_string("display.upscaler", "") == "xess"); // the saved choice stays
    CHECK(app::restart_graphics(c, 4).provider == "xess");  // no switches: as before
    AddonSwitches on;
    CHECK(app::restart_graphics(c, 4, on).provider == "xess");
}

TEST_CASE("graphics apply: the settings the renderer is made with, from the config") {
    const auto g = app::restart_graphics(config("display.msaa=8\ndisplay.upscaler=fsr3\ndisplay.ray_light=1\n"
                                                "display.horizon_ao=2\n"),
                                         4);
    CHECK(g.msaa == 4); // held to the renderer's most
    CHECK(g.upscaler == render::Upscaler::Fsr3);
    CHECK(g.ray_light);
    CHECK(g.quality.horizons);
    // Off and FSR 1 draw the same way: switching between them is nothing to apply.
    CHECK(app::restart_graphics(config("display.upscaler=off\n"), 4) ==
          app::restart_graphics(config("display.upscaler=fsr1\n"), 4));
}

TEST_CASE("graphics apply: a character's own rendering quality differs from what the renderer was made with") {
    // The renderer is made at the login screen with hailstone.ini's settings; the rendering quality keys are the
    // character's (the upscaler and MSAA are shared). ClientApp::use_character_settings makes it again with the
    // character's when this says Ready, so Options' Apply is not left waiting for a change the player never made.
    test::ScratchDir tmp("graphics_apply_character");
    const auto char_path = tmp.path() / "character" / "hailstone.ini";
    Config shared = config("display.msaa=4\ndisplay.upscaler=off\ndisplay.animation_lod=1\n");
    const auto at_login = app::restart_graphics(shared, 4);
    Config character;
    character.set_int("display.animation_lod", 2);
    character.set("display.upscaler", "fsr3"); // (shared: not the character's to set)
    REQUIRE(character.save(char_path));
    REQUIRE(shared.attach_character(char_path));
    const auto in_world = app::restart_graphics(shared, 4);
    CHECK(in_world.upscaler == at_login.upscaler);
    CHECK(in_world.msaa == at_login.msaa);
    CHECK(in_world.quality.animation_lod != at_login.quality.animation_lod);
    CHECK(app::graphics_apply_state(at_login, in_world, false) == GraphicsApply::Ready);
    // A character with hailstone.ini's quality: nothing to make again.
    Config same = config("display.animation_lod=1\n");
    Config plain;
    REQUIRE(plain.save(tmp.path() / "plain" / "hailstone.ini"));
    const auto before = app::restart_graphics(same, 4);
    REQUIRE(same.attach_character(tmp.path() / "plain" / "hailstone.ini"));
    CHECK(app::graphics_apply_state(before, app::restart_graphics(same, 4), false) == GraphicsApply::None);
}

TEST_CASE("graphics apply: what Apply can do") {
    const auto running = app::restart_graphics(config("display.msaa=4\n"), 4);
    CHECK(app::graphics_apply_state(running, running, false) == GraphicsApply::None);

    auto changed = running;
    changed.msaa = 1;
    CHECK(app::graphics_apply_state(running, changed, false) == GraphicsApply::Ready);
    changed = running;
    changed.quality.reflections = !changed.quality.reflections;
    CHECK(app::graphics_apply_state(running, changed, false) == GraphicsApply::Ready);
    changed = running;
    changed.ray_light = !changed.ray_light;
    CHECK(app::graphics_apply_state(running, changed, false) == GraphicsApply::Ready);
    // An upscaler add-on, to or from: the renderer made again loads the one chosen.
    changed = running;
    changed.upscaler = render::Upscaler::External;
    CHECK(app::graphics_apply_state(running, changed, false) == GraphicsApply::Ready);
    CHECK(app::graphics_apply_state(changed, running, false) == GraphicsApply::Ready);

    // Safe graphics after lost devices: only a restart applies them.
    CHECK(app::graphics_apply_state(running, changed, true) == GraphicsApply::NeedsRestart);
    CHECK(app::graphics_apply_state(running, running, true) == GraphicsApply::None);
}

TEST_CASE("graphics apply: a renderer module applies what it takes, not ray-traced light or an upscaler add-on") {
    const auto running = app::restart_graphics(config("display.msaa=4\ndisplay.upscaler=xess\n"), 4);
    auto changed = running;
    changed.ray_light = !changed.ray_light;
    changed.provider = "fsr4";
    CHECK(app::graphics_apply_state(running, changed, false) == GraphicsApply::Ready); // Vulkan's
    CHECK(app::graphics_apply_state(app::portable_graphics(running), app::portable_graphics(changed), false) ==
          GraphicsApply::None);
    changed.msaa = 1;
    CHECK(app::graphics_apply_state(app::portable_graphics(running), app::portable_graphics(changed), false) ==
          GraphicsApply::Ready);
    changed = running;
    changed.quality.reflections = !changed.quality.reflections;
    CHECK(app::graphics_apply_state(app::portable_graphics(running), app::portable_graphics(changed), false) ==
          GraphicsApply::Ready);
}

TEST_CASE("graphics apply: changing only the provider is pending until Apply") {
    auto c = config("display.upscaler=xess\n");
    const auto running = app::restart_graphics(c, 4);
    const auto previous = app::snapshot_graphics(c);
    c.set("display.upscaler", "fsr4");
    const auto pending = app::restart_graphics(c, 4);
    REQUIRE(running.upscaler == render::Upscaler::External);
    REQUIRE(pending.upscaler == render::Upscaler::External);
    CHECK(running.provider == "xess");
    CHECK(pending.provider == "fsr4");
    CHECK(app::graphics_apply_state(running, pending, false) == GraphicsApply::Ready);
    CHECK(app::graphics_apply_state(pending, running, true) == GraphicsApply::NeedsRestart);
    app::restore_graphics(c, previous);
    CHECK(app::restart_graphics(c, 4) == running);
}

TEST_CASE("graphics apply: a snapshot puts back the keys as they were") {
    Config c = config("display.msaa=4\ndisplay.smaa=off\ndisplay.render_preset=2\ndisplay.bloom=0.3\n");
    const auto before = app::snapshot_graphics(c);
    c.set("display.msaa", "1");
    c.set("display.smaa", "high");
    c.set("display.planar_water", "2"); // not set before: erased again
    c.set("display.bloom", "0.8");      // applies at once, not the Apply's to undo
    app::restore_graphics(c, before);
    CHECK(c.get("display.msaa") == "4");
    CHECK(c.get("display.smaa") == "off");
    CHECK(c.get("display.render_preset") == "2");
    CHECK_FALSE(c.get("display.planar_water"));
    CHECK(c.get("display.bloom") == "0.8");
}

TEST_CASE("graphics apply: settings the renderer cannot be made with are undone, and the game goes on") {
    int undone = 0;
    std::string told;
    const auto undo = [&](std::string_view error) {
        told = error;
        return ++undone == 1; // the settings before are there once
    };
    CHECK(app::apply_graphics([] { return true; }, undo) == app::ApplyOutcome::Applied);
    CHECK(app::apply_graphics([] { return false; }, undo) == app::ApplyOutcome::Lost);
    CHECK(undone == 0); // a lost device has its own way back
    // As a Mac's driver refused FSR 3.1's pipelines: the error ended the game.
    const auto refused = []() -> bool { throw std::runtime_error("vkCreateGraphicsPipelines failed: VkResult -3"); };
    CHECK(app::apply_graphics(refused, undo) == app::ApplyOutcome::Undone);
    CHECK(told == "vkCreateGraphicsPipelines failed: VkResult -3");
    // Nothing left to go back to: the error is the game's end after all.
    CHECK_THROWS_AS(app::apply_graphics(refused, undo), std::runtime_error);
    CHECK(undone == 2);
}

TEST_CASE("graphics apply: a lost device soon after an Apply goes back, once") {
    using Clock = app::GraphicsApplyGuard::Clock;
    const Clock::time_point t0{};
    app::GraphicsSnapshot previous;
    previous.values.emplace_back("display.msaa", "4");

    app::GraphicsApplyGuard guard;
    CHECK_FALSE(guard.take_revert(t0)); // no Apply

    // Even a failed construction that used the entire retry period can restore the prior settings.
    guard.begin(previous);
    REQUIRE(guard.rebuilding());
    const auto failed = guard.take_revert(t0 + seconds(60));
    REQUIRE(failed);
    CHECK(failed->values == previous.values);
    CHECK_FALSE(guard.rebuilding());
    CHECK_FALSE(guard.take_revert(t0 + seconds(61)));

    guard.begin(previous);
    guard.completed(t0);
    const auto back = guard.take_revert(t0 + seconds(5));
    REQUIRE(back);
    CHECK(back->values.size() == 1);
    CHECK_FALSE(guard.take_revert(t0 + seconds(6))); // once

    guard.begin(previous);
    guard.completed(t0);
    CHECK_FALSE(guard.take_revert(t0 + app::GraphicsApplyGuard::kWindow + seconds(1))); // later: the settings stay
    CHECK_FALSE(guard.take_revert(t0 + seconds(1)));                                    // and the guard is spent
}
