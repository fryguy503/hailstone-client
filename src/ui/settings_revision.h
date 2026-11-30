#pragma once

// A count bumped whenever something a UI pack reads its saved settings from changes: the pack's settings (ui.SetSetting,
// the per-character file), the character's UI ini, and the hot bars' paging rules. A pack that keeps what it read
// reads again only when the count moved (hs.UI.hotbars.SettingsRevision), not every frame.

#include <atomic>
#include <cstdint>

namespace hailstone::ui {

inline std::atomic<std::uint64_t>& settings_revision_counter() {
    static std::atomic<std::uint64_t> n{1};
    return n;
}
inline std::uint64_t settings_revision() { return settings_revision_counter().load(std::memory_order_relaxed); }
inline void bump_settings_revision() { settings_revision_counter().fetch_add(1, std::memory_order_relaxed); }

} // namespace hailstone::ui
