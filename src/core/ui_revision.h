#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>

// What the in-game HUD shows may have changed: counters a source bumps when its state changes, and a cached Lua
// window compares with the values it last drew with (ui/lua/window_replay.h, docs/dev-ui.md "UI refresh rate").
// A bump never says what changed, only that a window reading this kind of state should draw again.
namespace hailstone::core::ui_revision {

// The game's state is split in areas, so that the packets a fight brings many times a second (a swing, a hit point
// update, a chat line) draw again only the windows that read that area. A packet whose handler is not known to touch
// only some areas bumps them all (bump_game).
enum class Source : std::uint8_t {
    Game,      // the game's state outside the areas below
    Motion,    // the player's own movement and turns, and its target's movement (a distance, a range, a location)
    Ui,        // a script call that acts (a click, an option, a setting), a command
    Chat,      // a chat line, and the chat windows' own state
    Animation, // a spawn's animation (OP_Animation, a hit's flinch): no HUD read shows it
    Vitals,    // the player's own hit points, mana and endurance
    SpawnHp,   // another spawn's hit points
    SpawnMotion, // any spawn's movement (the minimap, a list of spawns with their distances)
    Count
};

// The game areas, in PaintRevisions::game's order (ui/lua/window_replay.h).
inline constexpr Source kGameAreas[] = {Source::Game, Source::Chat, Source::Animation, Source::Vitals,
                                        Source::SpawnHp};

namespace detail {
inline std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Source::Count)> g_revisions{};
inline std::atomic<std::int64_t> g_refresh_by{std::numeric_limits<std::int64_t>::max()}; // steady clock ticks
inline thread_local int t_muted = 0;
}

inline void bump(Source source) {
    if (detail::t_muted) return;
    detail::g_revisions[static_cast<std::size_t>(source)].fetch_add(1, std::memory_order_relaxed);
}

// While one is held, bumps on this thread do nothing: a game state the HUD does not show changes (the display's copy
// of a headless box it is not drawing, docs/research/headless-boxes.md "The display's copies"). Nests.
class Mute {
public:
    explicit Mute(bool on = true) : on_(on) {
        if (on_) ++detail::t_muted;
    }
    ~Mute() {
        if (on_) --detail::t_muted;
    }
    Mute(const Mute&) = delete;
    Mute& operator=(const Mute&) = delete;

private:
    bool on_;
};

inline std::uint64_t get(Source source) {
    return detail::g_revisions[static_cast<std::size_t>(source)].load(std::memory_order_relaxed);
}

// Every game area: a packet handled, or sent, that may change any of them.
inline void bump_game() {
    for (Source area : kGameAreas) bump(area);
}

// A plugin keeping its windows as drawn (ImGui's skip-refresh) asks for a HUD repaint no later than `by`, when its
// kept drawing is due to change (PluginHostApi::request_ui_refresh): a routine refresh the HUD would skip, because
// nothing changed, paints then. The earliest request wins; any thread.
inline void request_refresh_by(std::chrono::steady_clock::time_point by) {
    const std::int64_t ticks = by.time_since_epoch().count();
    std::int64_t current = detail::g_refresh_by.load(std::memory_order_relaxed);
    while (ticks < current && !detail::g_refresh_by.compare_exchange_weak(current, ticks, std::memory_order_relaxed)) {
    }
}

inline bool refresh_due(std::chrono::steady_clock::time_point now) {
    return detail::g_refresh_by.load(std::memory_order_relaxed) <= now.time_since_epoch().count();
}

// The HUD is about to paint at `now`: once the earliest request is due, every request is met (only the earliest is
// kept: a plugin asks again, after each of its draws, for the next). Called before the draw callbacks run, so a request
// one makes for its next draw lands in an empty slot rather than behind the one being met.
inline void refresh_done(std::chrono::steady_clock::time_point now) {
    std::int64_t current = detail::g_refresh_by.load(std::memory_order_relaxed);
    while (current <= now.time_since_epoch().count() &&
           !detail::g_refresh_by.compare_exchange_weak(current, std::numeric_limits<std::int64_t>::max(),
                                                      std::memory_order_relaxed)) {
    }
}

} // namespace hailstone::core::ui_revision
