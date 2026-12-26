// The player's switch for every kind of add-on (docs/addons.md "Switches"): what installed.txt says of it (`off 1`
// for a kind with no switch of its own, `enabled` for an autoload script and a hosted add-on), the manual add-ons'
// switch file, and the set of switches the layers that load add-ons are handed.

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

#include "app/addon_install.h"
#include "app/addon_upscaler_policy.h"
#include "core/addon_switch.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::app;

namespace {

InstalledAddon installed(const std::string& name, AddonKind kind) {
    InstalledAddon a;
    a.name = name;
    a.kind = kind;
    a.version = "1.0.0";
    a.source = "test-source";
    return a;
}

} // namespace

TEST_CASE("addon_switch: an ordinary add-on's switch is off only when it is switched off, not for enabled 0") {
    test::ScratchDir dir("addon_switch_ordinary");
    InstalledAddon plugin = installed("Pl", AddonKind::Plugin);
    plugin.enabled = false; // what an older client wrote for a plugin that does not autoload: not a switch
    REQUIRE(write_installed_addons(dir.path(), {plugin}));
    const auto back = read_installed_addons(dir.path());
    REQUIRE(back.size() == 1);
    CHECK_FALSE(back[0].switched_off);
    CHECK(addon_enabled(back[0]));
    CHECK_FALSE(addon_managed(back[0]));

    plugin.switched_off = true;
    REQUIRE(write_installed_addons(dir.path(), {plugin}));
    const auto off = read_installed_addons(dir.path());
    REQUIRE(off.size() == 1);
    CHECK(off[0].switched_off);
    CHECK_FALSE(addon_enabled(off[0]));
}

TEST_CASE("addon_switch: an autoload script and a hosted add-on keep their switch in enabled") {
    InstalledAddon script = installed("Sc", AddonKind::Script);
    script.autoload = true;
    script.enabled = false;
    CHECK(addon_managed(script));
    CHECK_FALSE(addon_enabled(script));
    script.enabled = true;
    script.switched_off = true; // not this kind's switch: it does not count
    CHECK(addon_enabled(script));

    InstalledAddon hosted = installed("E3", AddonKind::Hosted);
    hosted.enabled = false;
    CHECK(addon_managed(hosted));
    CHECK_FALSE(addon_enabled(hosted));
}

TEST_CASE("addon_switch: set_addon_enabled switches a plugin and writes off 1 only when off") {
    test::ScratchDir dir("addon_switch_set");
    REQUIRE(write_installed_addons(dir.path(), {installed("Pl", AddonKind::Plugin)}));
    REQUIRE(set_addon_enabled(dir.path(), "pl", false)); // any case
    CHECK(read_installed_addons(dir.path())[0].switched_off);
    CHECK_FALSE(addon_enabled(read_installed_addons(dir.path())[0]));
    REQUIRE(set_addon_enabled(dir.path(), "Pl", true));
    CHECK(addon_enabled(read_installed_addons(dir.path())[0]));
    CHECK_FALSE(set_addon_enabled(dir.path(), "missing", false));
}

TEST_CASE("addon_switch: a manual add-on's switch lives in addons/switched-off.txt") {
    test::ScratchDir dir("addon_switch_manual");
    CHECK(set_manual_addon_enabled(dir.path(), AddonKind::Plugin, "Hand", false));
    CHECK(set_manual_addon_enabled(dir.path(), AddonKind::Script, "Hand", false));
    CHECK_FALSE(set_manual_addon_enabled(dir.path(), AddonKind::Tool, "Hand", false)); // not a manual kind

    const AddonSwitches off = addon_switches(dir.path(), {});
    CHECK(off.off(AddonKind::Plugin, "hand"));
    CHECK(off.off(AddonKind::Script, "HAND"));
    CHECK_FALSE(off.off(AddonKind::Upscaler, "Hand"));

    // Switched on again: its line goes, the other kind's stays.
    CHECK(set_manual_addon_enabled(dir.path(), AddonKind::Plugin, "Hand", true));
    const AddonSwitches again = addon_switches(dir.path(), {});
    CHECK_FALSE(again.off(AddonKind::Plugin, "Hand"));
    CHECK(again.off(AddonKind::Script, "Hand"));
}

TEST_CASE("addon_switch: a missing or unreadable switch line means on") {
    test::ScratchDir dir("addon_switch_lines");
    CHECK(set_manual_addon_enabled(dir.path(), AddonKind::Upscaler, "Up", false));
    const AddonSwitches s = addon_switches(dir.path(), {});
    CHECK(s.off(AddonKind::Upscaler, "up"));
    CHECK_FALSE(s.off(AddonKind::Plugin, "other")); // no line: on
    CHECK_FALSE(s.empty());
    // A data folder with no switch file at all: nothing is off.
    CHECK(addon_switches(dir.path() / "missing", {}).empty());
}

TEST_CASE("addon_switch: addon_switches holds the installed records that are off") {
    test::ScratchDir dir("addon_switch_installed");
    InstalledAddon plugin = installed("Pl", AddonKind::Plugin);
    plugin.switched_off = true;
    InstalledAddon upscaler = installed("Up", AddonKind::Upscaler);
    InstalledAddon script = installed("Sc", AddonKind::Script);
    script.autoload = true;
    script.enabled = false;
    const std::vector<InstalledAddon> all{plugin, upscaler, script};
    const AddonSwitches s = addon_switches(dir.path(), all);
    CHECK(s.off(AddonKind::Plugin, "Pl"));
    CHECK_FALSE(s.off(AddonKind::Upscaler, "Up"));
    CHECK(s.off(AddonKind::Script, "sc"));
}

TEST_CASE("addon_switch: a UI pack's and an upscaler's switch is its record's off line") {
    test::ScratchDir dir("addon_switch_ui_upscaler");
    InstalledAddon ui = installed("Skin", AddonKind::Ui);
    ui.switched_off = true;
    REQUIRE(write_installed_addons(dir.path(), {ui, installed("Up", AddonKind::Upscaler)}));
    const auto back = read_installed_addons(dir.path());
    REQUIRE(back.size() == 2);
    CHECK_FALSE(addon_enabled(back[0])); // Skin
    CHECK(addon_enabled(back[1]));      // Up
    CHECK(addon_switches(dir.path(), back).off(AddonKind::Ui, "skin"));
    CHECK_FALSE(addon_switches(dir.path(), back).off(AddonKind::Upscaler, "Up"));
    REQUIRE(set_addon_enabled(dir.path(), "SKIN", true)); // any case, back on
    CHECK(addon_enabled(read_installed_addons(dir.path())[0]));
    CHECK(addon_switches(dir.path(), read_installed_addons(dir.path())).empty());
}

TEST_CASE("addon_switch: an upscaler switched off loads as the renderer's fallback, and the saved name stays") {
    AddonSwitches off;
    off.set_off(AddonKind::Upscaler, "Xess", true);
    off.set_off(AddonKind::Upscaler, "fsr3", true); // a built-in's name is never a provider: not switched
    CHECK(upscaler_setting_when_on("xess", off) == "fsr3");
    CHECK(upscaler_setting_when_on("XESS", off) == "fsr3");
    CHECK(upscaler_setting_when_on("fsr3", off) == "fsr3");
    CHECK(upscaler_setting_when_on("off", off) == "off");
    CHECK(upscaler_setting_when_on("other", off) == "other");
    AddonSwitches on;
    CHECK(upscaler_setting_when_on("xess", on) == "xess");
}

TEST_CASE("addon_switch: the upscaler list leaves out the providers switched off, in order") {
    AddonSwitches off;
    off.set_off(AddonKind::Upscaler, "XESS", true);
    CHECK(upscaler_providers_on({"fsr4", "xess", "zeta"}, off) == std::vector<std::string>{"fsr4", "zeta"});
    CHECK(upscaler_providers_on({"fsr4"}, AddonSwitches{}) == std::vector<std::string>{"fsr4"});
}

TEST_CASE("addon_switch: the test handed to a layer answers from the set it was built from") {
    AddonSwitches set;
    set.set_off(AddonKind::Plugin, "Pl", true);
    const AddonOffTest test = as_off_test(set);
    CHECK(test(AddonKind::Plugin, "pl"));
    CHECK_FALSE(test(AddonKind::Script, "pl"));
    set.set_off(AddonKind::Plugin, "Pl", false);
    CHECK(test(AddonKind::Plugin, "Pl")); // a copy: changing the source does not change the test
}

TEST_CASE("addon_switch: a stale manual line does not switch off an installed add-on of its name") {
    test::ScratchDir dir("addon_switch_stale");
    REQUIRE(set_manual_addon_enabled(dir.path(), AddonKind::Plugin, "Pl", false));
    REQUIRE(write_installed_addons(dir.path(), {installed("Pl", AddonKind::Plugin)}));
    const auto all = read_installed_addons(dir.path());
    REQUIRE(all.size() == 1);
    CHECK_FALSE(addon_switches(dir.path(), all).off(AddonKind::Plugin, "Pl"));
    CHECK(addon_enabled(all[0]));
}

TEST_CASE("addon_switch: a manual name with a space or a dot is a name too") {
    test::ScratchDir dir("addon_switch_names");
    CHECK(set_manual_addon_enabled(dir.path(), AddonKind::Script, "my tool.lua", false));
    CHECK(set_manual_addon_enabled(dir.path(), AddonKind::Plugin, "a.b", false));
    CHECK_FALSE(set_manual_addon_enabled(dir.path(), AddonKind::Script, "", false));
    const AddonSwitches s = addon_switches(dir.path(), {});
    CHECK(s.off(AddonKind::Script, "my tool.lua"));
    CHECK(s.off(AddonKind::Plugin, "A.B"));
    CHECK_FALSE(s.off(AddonKind::Script, "my tool"));
}

TEST_CASE("addon_switch: an unreadable manual switch line is skipped, the others still count") {
    test::ScratchDir dir("addon_switch_unreadable");
    std::filesystem::create_directories(addons_dir(dir.path()));
    std::ofstream(addons_dir(dir.path()) / "switched-off.txt", std::ios::binary)
        << "# header\nplugin Good\nplugin\nupscaler\nnonsense Thing\n";
    const AddonSwitches s = addon_switches(dir.path(), {});
    CHECK(s.off(AddonKind::Plugin, "Good"));
    CHECK_FALSE(s.off(AddonKind::Upscaler, ""));
    CHECK_FALSE(s.off(AddonKind::Plugin, "Thing"));
    CHECK_FALSE(s.off(AddonKind::Script, "Thing"));
}
