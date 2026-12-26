#pragma once

// Add-on dependencies (docs/addons.md "Dependencies"): a manifest's `requires` and `wants` records, and whether one
// is met by what is installed. A Hailstone feature with no original counterpart. What waits for what while the client
// runs is app/addon_dependency_gate.h.
//
//   requires buffcore                      needed, any version
//   requires buffcore 1.2.0                needed, that version or later
//   requires buffcore 1.2.0 owner/repo     ... and where to get it when the add-on index does not list it
//   wants mapmarks owner/mapmarks          optional: offered at install, started first when present, never needed
//
// Only a script or a plugin declares dependencies, and only a script or a plugin satisfies one. Nothing here grants
// anything: each dependency is installed with its own approval of what it may do.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/version.h"

namespace hailstone {

inline constexpr std::size_t kMaxAddonDependencies = 16;

struct AddonDependency {
    std::string name;
    std::optional<Version> min_version; // nullopt: any version
    std::string min_version_text;
    std::string source;    // core/addon_source.h addon_source_text, "" none: used when the index does not list it
    bool required = true;  // requires; false: wants
};

// The words after `requires` or `wants`: "<name> [<version>] [<source>]". Nullopt when they do not read.
std::optional<AddonDependency> parse_addon_dependency(std::string_view text, bool required);
// The same words back, as parse_addon_dependency reads them (installed.txt keeps them).
std::string addon_dependency_text(const AddonDependency& dep);

// An add-on that is present: installed by the manager, or put in its folder by hand.
struct AddonNode {
    std::string name;
    std::optional<Version> version; // nullopt: unknown (put in by hand)
    std::vector<AddonDependency> dependencies;
    bool switched_off = false; // the player switched it off in Add-ons
};

enum class AddonDependencyProblem {
    Missing,    // not present
    TooOld,     // older than the record asks, or of unknown version when the record names one
    NotRunning, // not running now (app/addon_dependency_gate.h)
    Cycle,      // the add-on names itself (a damaged installed.txt: a manifest that does is refused)
    SwitchedOff, // there, but the player switched it off in Add-ons
};

struct AddonUnmet {
    AddonDependency dependency;
    AddonDependencyProblem problem = AddonDependencyProblem::Missing;
};

// The first problem with `dep` against what is present (Missing, TooOld or SwitchedOff), or nullopt when it is met as
// far as being installed goes.
std::optional<AddonDependencyProblem> addon_dependency_unmet(const AddonDependency& dep,
                                                             const std::vector<AddonNode>& present);

// The player's words for a problem ("needs buffcore 1.2.0 or later").
std::string addon_unmet_text(const AddonDependency& dep, AddonDependencyProblem problem);

} // namespace hailstone
