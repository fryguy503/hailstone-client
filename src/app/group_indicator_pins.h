#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/ascii_case.h"
#include "game/group.h"

namespace hailstone::app {

// Local to one group session. Slots may change on a roster refresh, and spawn IDs change when zoning.
class GroupIndicatorPins {
public:
    bool empty() const {
        return std::all_of(names_.begin(), names_.end(), [](const auto& n) { return n.empty(); });
    }
    bool pinned(std::string_view name) const {
        return !name.empty() && std::any_of(names_.begin(), names_.end(), [name](const auto& n) {
            return iequals(n, name);
        });
    }
    void set(std::string_view name, bool on) {
        if (name.empty()) return;
        if (on) {
            if (pinned(name)) return;
            auto slot = std::find_if(names_.begin(), names_.end(), [](const auto& n) { return n.empty(); });
            if (slot != names_.end()) slot->assign(name);
        } else {
            for (auto& n : names_)
                if (iequals(n, name)) n.clear();
        }
    }
    void clear() {
        for (auto& n : names_) n.clear();
    }
    void retain(const game::GroupState& group) {
        // The disband and a new roster can arrive in the same frame, even with the same names.
        if (disband_serial_ != group.disband_serial) {
            clear();
            disband_serial_ = group.disband_serial;
        }
        // The new zone sends its roster after ClientReady, possibly long after the first HUD draw.
        if (!group.active) return;
        for (auto& n : names_)
            if (!n.empty() && !group.has_member(n)) n.clear();
    }

private:
    std::uint64_t disband_serial_ = 0;
    std::array<std::string, game::kGroupSlots - 1> names_;
};

} // namespace hailstone::app
