#include "app/addon_dependency_gate.h"

#include <algorithm>

#include "app/addon_install.h"
#include "core/ascii_case.h"

namespace hailstone::app {

void AddonDependencyGate::set_installed(const std::vector<InstalledAddon>& addons, AddonOffTest off) {
    off_ = std::move(off);
    entries_.clear();
    for (const auto& a : addons) {
        // Tools, upscalers and UI packs neither run as scripts or plugins nor name dependencies. A hosted add-on runs in
        // its host (app/addon_hosted.h), which asks unmet_now before loading it; it never waits here.
        if (a.kind != AddonKind::Script && a.kind != AddonKind::Plugin && a.kind != AddonKind::Hosted) continue;
        Entry e;
        e.name = a.name;
        e.version_text = a.version;
        e.version = parse_version(a.version);
        e.dependencies = a.dependencies;
        entries_.push_back(std::move(e));
    }
    // A record gone, or its dependencies changed: what it waited for is worked out again at its next start.
    std::erase_if(waiting_, [&](const auto& w) {
        const Entry* e = find(w.first);
        return !e || std::none_of(e->dependencies.begin(), e->dependencies.end(),
                                  [](const AddonDependency& d) { return d.required; });
    });
}

const AddonDependencyGate::Entry* AddonDependencyGate::find(std::string_view name) const {
    for (const auto& e : entries_)
        if (iequals(e.name, name)) return &e;
    return nullptr;
}

std::optional<AddonUnmet> AddonDependencyGate::unmet(const Entry& e, const Running& running) const {
    for (const auto& dep : e.dependencies) {
        if (!dep.required) continue;
        if (iequals(dep.name, e.name)) return AddonUnmet{dep, AddonDependencyProblem::Cycle};
        // Not running says it all: a copy put in by hand is in no record, so "not installed" could be wrong.
        if (!running(dep.name)) {
            // Switched off by the player: the same name as a script, plugin or hosted add-on says why it does not run.
            const bool off = off_ && (off_(AddonKind::Script, dep.name) || off_(AddonKind::Plugin, dep.name) ||
                                      off_(AddonKind::Hosted, dep.name));
            return AddonUnmet{dep, off ? AddonDependencyProblem::SwitchedOff : AddonDependencyProblem::NotRunning};
        }
        if (dep.min_version) {
            const Entry* d = find(dep.name);
            if (!d || !d->version || compare_versions(*d->version, *dep.min_version) < 0)
                return AddonUnmet{dep, AddonDependencyProblem::TooOld};
        }
    }
    return std::nullopt;
}

std::string AddonDependencyGate::blocked(std::string_view name, const Running& running, bool* fresh) {
    if (fresh) *fresh = false;
    const Entry* e = find(name);
    auto problem = e ? unmet(*e, running) : std::nullopt;
    auto at = std::find_if(waiting_.begin(), waiting_.end(), [&](const auto& w) { return iequals(w.first, name); });
    if (!problem) {
        if (at != waiting_.end()) waiting_.erase(at);
        return {};
    }
    std::string why = addon_unmet_text(problem->dependency, problem->problem);
    if (at == waiting_.end()) {
        waiting_.emplace_back(e->name, why);
        if (fresh) *fresh = true;
    } else if (at->second != why) {
        at->second = why;
        if (fresh) *fresh = true;
    }
    return why;
}

std::string AddonDependencyGate::unmet_now(std::string_view name, const Running& running) const {
    const Entry* e = find(name);
    const auto problem = e ? unmet(*e, running) : std::nullopt;
    return problem ? addon_unmet_text(problem->dependency, problem->problem) : std::string();
}

bool AddonDependencyGate::ready(const Running& running) {
    bool any = false;
    // One let go stops waiting at once: the rules' next try puts it back if it must still wait, and one the rules
    // no longer start (refused for a reason of its own) does not run them again every frame.
    std::erase_if(waiting_, [&](const auto& w) {
        const Entry* e = find(w.first);
        if (!e || running(w.first)) return true;
        if (unmet(*e, running)) return false;
        any = true;
        return true;
    });
    return any;
}

std::vector<std::pair<std::string, std::string>> AddonDependencyGate::orphaned(const Running& running) const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& e : entries_) {
        // Asked every frame: most add-ons need nothing, and running() walks the hosts' lists.
        if (std::none_of(e.dependencies.begin(), e.dependencies.end(), [](const auto& d) { return d.required; }) ||
            !running(e.name))
            continue;
        if (auto problem = unmet(e, running))
            out.emplace_back(e.name, addon_unmet_text(problem->dependency, problem->problem));
    }
    return out;
}

std::optional<std::string> AddonDependencyGate::running_version(std::string_view name, const Running& running) const {
    if (!running(name)) return std::nullopt;
    const Entry* e = find(name);
    return e ? e->version_text : std::string();
}

} // namespace hailstone::app
