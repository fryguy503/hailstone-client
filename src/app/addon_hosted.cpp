#include "app/addon_hosted.h"

#include <algorithm>

#include "app/addon_install.h"
#include "core/ascii_case.h"

namespace hailstone::app {

void HostedAddons::set_installed(const AddonRegistry& registry) {
    records_.clear();
    others_.clear();
    unreadable_.clear();
    for (const InstalledAddon& a : registry.addons) {
        if (a.kind != AddonKind::Hosted) {
            others_.push_back(a.name);
            continue;
        }
        records_.push_back({a.name, a.host, a.slot, a.source, addon_enabled(a)});
    }
    // A record that does not read may be a hosted add-on's: what the player switched, and what it is, are not known.
    for (const UnreadableAddon& u : registry.unreadable) {
        others_.push_back(u.name);
        if (!u.kind || *u.kind == AddonKind::Hosted) unreadable_.push_back(u.name);
    }
    // One the registry no longer has as this host's stops counting as running.
    std::erase_if(running_, [this](const auto& r) {
        const Record* rec = find(r.second);
        return other_kind(r.second) || (rec && !iequals(rec->host, r.first));
    });
}

const HostedAddons::Record* HostedAddons::find(std::string_view name) const {
    for (const Record& r : records_)
        if (iequals(r.name, name)) return &r;
    return nullptr;
}

bool HostedAddons::other_kind(std::string_view name) const {
    return std::any_of(others_.begin(), others_.end(), [&](const std::string& o) { return iequals(o, name); });
}

HostedState HostedAddons::status(std::string_view host, std::string_view slot, std::string_view name,
                                 const Checks& checks, std::string& why) const {
    why.clear();
    const Record* r = find(name);
    if (!r) {
        // An unreadable record of this name may be this very add-on: not loaded until it reads again.
        const bool unreadable = std::any_of(unreadable_.begin(), unreadable_.end(),
                                            [&](const std::string& u) { return iequals(u, name); });
        if (unreadable) {
            why = "its record in installed.txt does not read";
            return HostedState::MustNotLoad;
        }
        return HostedState::NotManaged;
    }
    // Installed for another plugin or into another slot: this folder's copy is not the manager's.
    if (!iequals(r->host, host) || !iequals(r->slot, slot)) return HostedState::NotManaged;
    if (!r->enabled) {
        why = std::string(kAddonSwitchedOffWhy);
        return HostedState::MustNotLoad;
    }
    if (checks.server_allows && !checks.server_allows(r->source)) {
        why = "this server blocks it";
        return HostedState::MustNotLoad;
    }
    if (checks.unmet) {
        if (std::string unmet = checks.unmet(r->name); !unmet.empty()) {
            why = "it " + unmet;
            return HostedState::MustNotLoad;
        }
    }
    return HostedState::MayLoad;
}

bool HostedAddons::set_running(std::string_view host, std::string_view slot, std::string_view name, bool running) {
    auto at = std::find_if(running_.begin(), running_.end(),
                           [&](const auto& r) { return iequals(r.first, host) && iequals(r.second, name); });
    if (!running) {
        if (at != running_.end()) running_.erase(at);
        return true;
    }
    if (other_kind(name)) return false;
    if (const Record* r = find(name); r && (!iequals(r->host, host) || !iequals(r->slot, slot))) return false;
    // Two hosts cannot both run one name: the later report is refused until the first unloads it.
    const bool elsewhere = std::any_of(running_.begin(), running_.end(),
                                       [&](const auto& r) { return iequals(r.second, name) && !iequals(r.first, host); });
    if (elsewhere) return false;
    if (at == running_.end()) running_.emplace_back(std::string(host), std::string(name));
    return true;
}

bool HostedAddons::running(std::string_view name, const std::function<bool(std::string_view host)>& host_loaded) const {
    // Switched off: it does not count, though its host may still have it loaded until it is asked again.
    if (const Record* rec = find(name); rec && !rec->enabled) return false;
    return std::any_of(running_.begin(), running_.end(), [&](const auto& r) {
        return iequals(r.second, name) && (!host_loaded || host_loaded(r.first));
    });
}

bool HostedAddons::reported(std::string_view name) const {
    return std::any_of(running_.begin(), running_.end(), [&](const auto& r) { return iequals(r.second, name); });
}

void HostedAddons::host_gone(std::string_view host) {
    std::erase_if(running_, [&](const auto& r) { return iequals(r.first, host); });
}

} // namespace hailstone::app
