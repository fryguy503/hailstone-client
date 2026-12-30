#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "game/hotbuttons.h"
#include "game/spells.h"

namespace hailstone::app {

struct UiHost;

struct HotbuttonReplacement {
    std::string label, detail;
    game::HotButton button; // An empty button clears this slot on this page only.
    std::string target; // Native-only guard against a different spell, skill or social in the same slot.
};

struct HotbuttonDiagnostic {
    int bar, page, slot; // Zero-based, independent of which page the bar currently shows.
    std::string title, reason, identity;
    std::vector<HotbuttonReplacement> choices; // Empty when the bar is locked.
    int gem = 0; // One-based for the spell bar, zero for other actions.
};

struct HotbuttonRepair {
    int bar, page, slot;
    std::string identity;
    game::HotButton button;
    std::string target;
};

// Cheap inputs to the open editor's cache. Neither turning a page nor counting down a cooldown changes them.
struct HotbuttonDiagnosticsRevision {
    std::uint64_t actions = 0, inventory = 0, content = 0, settings = 0;
    std::array<std::uint32_t, game::kSpellGems> spells{};
    int usable = 0, memorizing = -1, sent = -1;
    bool loading_set = false, slam = false;
    bool operator==(const HotbuttonDiagnosticsRevision&) const = default;
};

HotbuttonDiagnosticsRevision hotbutton_diagnostics_revision(const UiHost& host);
std::vector<HotbuttonDiagnostic> scan_hotbuttons(UiHost& host);
bool apply_hotbutton_repairs(UiHost& host, std::span<const HotbuttonRepair> repairs, bool validate_only,
                             std::string& error);

} // namespace hailstone::app
