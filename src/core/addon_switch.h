#pragma once

// The add-ons the player switched off (docs/addons.md "Switches"). An installed add-on's switch is in its record of
// installed.txt (`off 1`, or `enabled` for an autoload script and a hosted add-on); a manual one's, in the player's own
// folders, is in addons/switched-off.txt. The layers that load add-ons (Lua scripts, plugins, upscalers, UI packs,
// animation packs) are handed a test of them (AddonOffTest), so none of them reads a file; the app builds the set again
// whenever installed.txt or the switch file is read again (app/automation.h). Nothing here is read from disk.

#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "core/addon_manifest.h"
#include "core/ascii_case.h"

namespace hailstone {

// Why an add-on that is switched off does not run: the same sentence everywhere it is said (scripts, plugins, hosted).
inline constexpr std::string_view kAddonSwitchedOffWhy = "it is switched off in Add-ons";

// Whether the add-on of `kind` named `name` (any case) is switched off.
using AddonOffTest = std::function<bool(AddonKind kind, std::string_view name)>;

class AddonSwitches {
public:
    void set_off(AddonKind kind, std::string_view name, bool off) {
        if (off) off_.insert(key(kind, name));
        else off_.erase(key(kind, name));
    }
    bool off(AddonKind kind, std::string_view name) const { return off_.contains(key(kind, name)); }
    bool empty() const { return off_.empty(); }

private:
    // The name in lower case: an add-on's name is found in any case (installed.txt's, a script's run name).
    static std::pair<AddonKind, std::string> key(AddonKind kind, std::string_view name) {
        std::string lower_name(name);
        for (char& c : lower_name) c = ascii_lower(c);
        return {kind, std::move(lower_name)};
    }
    std::set<std::pair<AddonKind, std::string>> off_;
};

// The test of a set of switches, shared by the copies the layers keep (they are never changed once handed over).
inline AddonOffTest as_off_test(AddonSwitches switches) {
    auto shared = std::make_shared<const AddonSwitches>(std::move(switches));
    return [shared](AddonKind kind, std::string_view name) { return shared->off(kind, name); };
}

} // namespace hailstone
