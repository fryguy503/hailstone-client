// The add-ons' dependencies while the client runs (app/addon_dependency_gate.h, docs/addons.md "Dependencies"): a
// script or plugin waits for what it requires, is let go once that runs, and is named to stop when it stops.

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

#include "app/addon_dependency_gate.h"
#include "app/addon_install.h"
#include "core/ascii_case.h"

using namespace hailstone;
using namespace hailstone::app;

namespace {

InstalledAddon addon(const std::string& name, const std::string& version, std::vector<std::string> requires_ = {},
                     std::vector<std::string> wants = {}, AddonKind kind = AddonKind::Script) {
    InstalledAddon a;
    a.name = name;
    a.kind = kind;
    a.version = version;
    for (const auto& r : requires_) a.dependencies.push_back(*parse_addon_dependency(r, true));
    for (const auto& w : wants) a.dependencies.push_back(*parse_addon_dependency(w, false));
    return a;
}

struct Running {
    std::set<std::string> names;
    AddonDependencyGate::Running fn() const {
        return [this](std::string_view n) {
            for (const auto& r : names)
                if (iequals(r, n)) return true;
            return false;
        };
    }
};

} // namespace

TEST_CASE("addon_dependency_gate: an add-on waits for what it requires, once told, and goes when it runs") {
    AddonDependencyGate gate;
    gate.set_installed({addon("app", "1.0.0", {"buffcore 1.2.0"}, {"mapmarks"}),
                        addon("buffcore", "1.3.0", {}, {}, AddonKind::Plugin), addon("free", "1.0.0")});
    Running run;

    bool fresh = false;
    CHECK(gate.blocked("free", run.fn(), &fresh).empty());
    CHECK(gate.blocked("unknown", run.fn(), &fresh).empty()); // in no record: needs nothing
    CHECK(gate.blocked("APP", run.fn(), &fresh) == "needs buffcore, which is not running");
    CHECK(fresh);
    CHECK(gate.blocked("app", run.fn(), &fresh) == "needs buffcore, which is not running");
    CHECK_FALSE(fresh); // told once
    REQUIRE(gate.waiting().size() == 1);
    CHECK(gate.waiting()[0].first == "app");
    CHECK_FALSE(gate.ready(run.fn()));

    // A wanted one does not hold it back. Let go once: the rules may refuse it for a reason of their own, and are not
    // run again each frame for it.
    run.names.insert("buffcore");
    CHECK(gate.ready(run.fn()));
    CHECK(gate.waiting().empty());
    CHECK_FALSE(gate.ready(run.fn()));
    CHECK(gate.blocked("app", run.fn(), &fresh).empty());
    CHECK(gate.waiting().empty());

    CHECK(gate.running_version("buffcore", run.fn()) == "1.3.0");
    CHECK_FALSE(gate.running_version("app", run.fn()));
    run.names.insert("byhand");
    CHECK(gate.running_version("byhand", run.fn()) == "");
}

TEST_CASE("addon_dependency_gate: too old, or of unknown version, when the record names one") {
    AddonDependencyGate gate;
    gate.set_installed({addon("app", "1.0.0", {"lib 2.0.0"}), addon("lib", "1.9.0"), addon("other", "1.0.0", {"byhand 1.0.0"})});
    Running run;
    run.names = {"lib", "byhand"};
    CHECK(gate.blocked("app", run.fn()) == "needs lib 2.0.0 or later");
    CHECK(gate.blocked("other", run.fn()) == "needs byhand 1.0.0 or later");
    gate.set_installed({addon("app", "1.0.0", {"lib 2.0.0"}), addon("lib", "2.0.0")});
    CHECK(gate.blocked("app", run.fn()).empty());
}

TEST_CASE("addon_dependency_gate: a running add-on whose dependency stops is orphaned, down a chain") {
    AddonDependencyGate gate;
    gate.set_installed({addon("top", "1.0.0", {"mid"}), addon("mid", "1.0.0", {"base"}), addon("base", "1.0.0"),
                        addon("loose", "1.0.0", {}, {"base"})});
    Running run;
    run.names = {"top", "mid", "base", "loose"};
    CHECK(gate.orphaned(run.fn()).empty());
    run.names.erase("base");
    auto orphans = gate.orphaned(run.fn());
    REQUIRE(orphans.size() == 1);
    CHECK(orphans[0].first == "mid");
    CHECK(orphans[0].second == "needs base, which is not running");
    run.names.erase("mid");
    orphans = gate.orphaned(run.fn());
    REQUIRE(orphans.size() == 1);
    CHECK(orphans[0].first == "top");
}

TEST_CASE("addon_dependency_gate: a waiting add-on whose record goes, or that runs anyway, stops waiting") {
    AddonDependencyGate gate;
    gate.set_installed({addon("a", "1.0.0", {"x"}), addon("b", "1.0.0", {"x"})});
    Running run;
    CHECK_FALSE(gate.blocked("a", run.fn()).empty());
    CHECK_FALSE(gate.blocked("b", run.fn()).empty());
    CHECK(gate.waiting().size() == 2);
    gate.set_installed({addon("b", "1.0.0", {"x"})});
    CHECK(gate.waiting().size() == 1);
    run.names.insert("b"); // started some other way (a newer record without the requirement, say)
    CHECK_FALSE(gate.ready(run.fn()));
    CHECK(gate.waiting().empty());
}

TEST_CASE("addon_dependency_gate: tools, upscalers and UI packs are not in it") {
    AddonDependencyGate gate;
    auto ui = addon("pack", "1.0.0", {"lib"});
    ui.kind = AddonKind::Ui;
    gate.set_installed({ui});
    Running run;
    CHECK(gate.blocked("pack", run.fn()).empty());
}

TEST_CASE("addon_dependency_gate: a hosted add-on's host and requires, asked without waiting") {
    AddonDependencyGate gate;
    InstalledAddon e3 = addon("e3", "1.0.0", {"hsmono", "buffcore"}, {}, AddonKind::Hosted);
    gate.set_installed({e3, addon("hsmono", "10.0.0", {}, {}, AddonKind::Plugin)});
    Running run;
    run.names.insert("hsmono");
    CHECK(gate.unmet_now("E3", run.fn()) == "needs buffcore, which is not running");
    CHECK(gate.waiting().empty()); // its host asks again at each load: nothing here waits for it
    run.names.insert("buffcore");
    CHECK(gate.unmet_now("e3", run.fn()).empty());
    // Running, it counts for another add-on's requires and version, as any.
    run.names.insert("e3");
    CHECK(gate.running_version("e3", run.fn()) == "1.0.0");
}

TEST_CASE("addon_dependency_gate: a requirement the player switched off says so; a running copy still counts") {
    // buffcore is switched off as a plugin: what needs it waits, and says why rather than "not running".
    const AddonOffTest off = [](AddonKind kind, std::string_view n) {
        return kind == AddonKind::Plugin && iequals(n, "buffcore");
    };
    AddonDependencyGate gate;
    gate.set_installed({addon("app", "1.0.0", {"buffcore 1.2.0"}),
                        addon("buffcore", "1.3.0", {}, {}, AddonKind::Plugin)},
                       off);
    const std::string why = "needs buffcore, which is switched off in Add-ons";
    Running run;
    CHECK(gate.blocked("app", run.fn()) == why);
    REQUIRE(gate.waiting().size() == 1);
    CHECK(gate.waiting()[0].second == why);

    // Another run of buffcore (a server's own copy, or one put in by hand) runs and counts.
    Running copy;
    copy.names = {"buffcore"};
    CHECK(gate.blocked("app", copy.fn()).empty());

    // Running, and then its requirement is switched off: orphaned, with the same reason.
    Running app_only;
    app_only.names = {"app"};
    const auto orphans = gate.orphaned(app_only.fn());
    REQUIRE(orphans.size() == 1);
    CHECK(orphans[0].first == "app");
    CHECK(orphans[0].second == why);
}
