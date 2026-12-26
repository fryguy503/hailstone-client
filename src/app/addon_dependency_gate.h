#pragma once

// The add-ons' dependencies while the client runs (docs/addons.md "Dependencies"): an installed script or plugin
// whose manifest `requires` another starts only while that one runs, and stops when it stops. A Hailstone feature with
// no original counterpart.
//
// The script host and the compiled plugins ask blocked() before they start anything (ScriptEnv / NativeEnv
// start_blocked). One refused waits: Automation runs the rules again once ready() says what it waits for runs, so the
// order the rules start things in does not matter, nor whether a script needs a plugin or the other way round.
// Nothing here starts or grants anything: the rules still decide whether a waiting add-on may run at all.

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/addon_dependency.h"
#include "core/addon_switch.h"

namespace hailstone::app {

struct InstalledAddon;

class AddonDependencyGate {
public:
    // Whether an add-on (a script or a plugin, by name, without case) runs now.
    using Running = std::function<bool(std::string_view name)>;

    // What installed.txt records: each add-on's version and dependencies. An add-on not listed (put in by hand, or the
    // server's own) needs nothing, and counts as of unknown version when another needs it. `off` (may be empty) tells
    // which add-ons the player switched off: a dependency that does not run because of it is SwitchedOff, not
    // NotRunning, when a script, plugin or hosted add-on of that name is off. A running copy of the name still counts.
    void set_installed(const std::vector<InstalledAddon>& addons, AddonOffTest off = {});

    // Why `name` may not start now ("" it may): the first required dependency that does not run, or is older than
    // asked. A refused name waits until ready() lets it go. `fresh` (may be null) is true when this name was not
    // already waiting for this reason, so the host tells the player once rather than at every zone-in.
    std::string blocked(std::string_view name, const Running& running, bool* fresh = nullptr);

    // Why `name` may not start now, as blocked(), without putting it among the waiting: a hosted add-on's host asks
    // again at each load (app/addon_hosted.h), and nothing here starts it.
    std::string unmet_now(std::string_view name, const Running& running) const;

    // Whether a waiting add-on's dependencies all run now: the rules should be run again (once: it stops waiting, and
    // blocked() puts it back if it must). A waiting name that now runs, or whose record is gone, stops waiting too.
    bool ready(const Running& running);

    // The running add-ons with a required dependency that no longer runs, each with why, to stop.
    std::vector<std::pair<std::string, std::string>> orphaned(const Running& running) const;

    // The names waiting, each with why.
    const std::vector<std::pair<std::string, std::string>>& waiting() const { return waiting_; }

    // The running version of `name`: its installed version, or "" when it runs as a hand-installed copy; nullopt
    // when it does not run (mq.addon, the host's addon_version).
    std::optional<std::string> running_version(std::string_view name, const Running& running) const;

private:
    struct Entry {
        std::string name, version_text;
        std::optional<Version> version;
        std::vector<AddonDependency> dependencies;
    };
    const Entry* find(std::string_view name) const;
    std::optional<AddonUnmet> unmet(const Entry& e, const Running& running) const;

    std::vector<Entry> entries_;
    std::vector<std::pair<std::string, std::string>> waiting_;
    AddonOffTest off_;
};

} // namespace hailstone::app
