#pragma once

// Hosted add-ons while the client runs (docs/addons.md "Hosted add-ons"): the plugin that hosts one asks before it
// loads it (the SDK's hosted_addon_status) and says when it loaded or unloaded it (hosted_addon_running), so the
// player's Enabled switch, the server's add-on policy and the add-on's `requires` hold for it, and it counts as running
// for another add-on's. A Hailstone feature with no original counterpart. Nothing here loads or stops anything: the
// host does.

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hailstone::app {

struct AddonRegistry;

// hosted_addon_status's answers (sdk/hailstone_plugin.h HAILSTONE_HOSTED_*).
enum class HostedState { NotManaged = 0, MayLoad = 1, MustNotLoad = 2 };

class HostedAddons {
public:
    // What the client knows when a host asks.
    struct Checks {
        // Why it may not start: a dependency it requires does not run (AddonDependencyGate::unmet_now). Empty: none.
        std::function<std::string(std::string_view name)> unmet;
        // Whether the server's add-on policy allows the add-on of this recorded source. Empty: allowed.
        std::function<bool(std::string_view source)> server_allows;
    };

    // installed.txt as read: the hosted add-ons' records, and the names of the others and of the unreadable ones.
    void set_installed(const AddonRegistry& registry);

    // Whether the plugin `host` may load the hosted add-on `name` from its `slot` (names in any case); `why` is set for
    // MustNotLoad. NotManaged when the manager did not install one of that name there: a copy put in by hand.
    HostedState status(std::string_view host, std::string_view slot, std::string_view name, const Checks& checks,
                       std::string& why) const;

    // The plugin `host` loaded (`running`) or unloaded `name` from its `slot`. False when refused: the name is one the
    // manager installed as another kind, or into another plugin or slot, or one whose record does not read.
    bool set_running(std::string_view host, std::string_view slot, std::string_view name, bool running);

    // Whether `name` runs: reported loaded by a host that `host_loaded` says is loaded, and not switched off in
    // Add-ons (its host may still have it loaded until it asks again).
    bool running(std::string_view name, const std::function<bool(std::string_view host)>& host_loaded) const;
    // Whether `name` was reported loaded by a host, whether or not that host still runs.
    bool reported(std::string_view name) const;

    // The plugin `host` stopped or loaded again: nothing it reported runs.
    void host_gone(std::string_view host);

private:
    struct Record {
        std::string name, host, slot, source;
        bool enabled = true;
    };
    const Record* find(std::string_view name) const;
    bool other_kind(std::string_view name) const;

    std::vector<Record> records_;
    std::vector<std::string> others_;     // installed.txt's other names, and those that do not read
    std::vector<std::string> unreadable_; // the names whose record does not read, hosted or of unknown kind
    std::vector<std::pair<std::string, std::string>> running_; // (host, name) as reported
};

} // namespace hailstone::app
