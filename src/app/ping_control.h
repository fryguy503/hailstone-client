// Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT. See THIRD_PARTY.md.
#pragma once

#include "game/pings.h"

#include <glm/vec2.hpp>
#include <utility>

namespace hailstone::app {

enum class PingAim { Auto, Cursor, Target, Ground, Self };

// The world pick belongs to the press. Only the direction changes while the player flicks.
struct PingTarget {
    std::uint32_t id{};
    std::uint64_t incarnation{};
    std::optional<glm::vec3> ground;
    explicit operator bool() const { return id || ground.has_value(); }
};

struct PingGesture {
    glm::vec2 origin{};
    game::pings::Time start{};
    int direction = -1;
    bool moved = false;

    void update(glm::vec2 cursor) {
        const auto delta = cursor - origin;
        direction = game::pings::sector(delta.x, delta.y, 12.0f);
        moved |= direction >= 0;
    }
    bool visible(game::pings::Time now) const { return moved || now - start >= 180; }
    std::optional<game::pings::Kind> release(game::pings::Time now, bool cancelled = false) const {
        if (cancelled) return {};
        if (!visible(now)) return game::pings::Kind::Danger;
        if (direction < 0) return {};
        return static_cast<game::pings::Kind>(direction);
    }
};

struct PingControl {
    game::pings::State state;
    std::uint32_t epoch{}, player{};
    bool grouped{}, raided{};
    std::string feed, sender, notice;
    game::pings::Time feed_until{}, notice_until{};
    game::pings::Kind color{};
    game::pings::Scope feed_scope{};
    std::uint32_t feed_actor{};
    PingTarget target;
    std::optional<PingGesture> gesture;
    bool wheel{}, left{};
    PingAim aim{};
    std::optional<game::pings::Kind> placing;
    std::optional<glm::vec3> preview;

    bool active() const { return wheel || placing.has_value() || gesture.has_value(); }
    bool show_bar(bool hidden) const { return !hidden && (grouped || raided); }
    // Never redirect a held gesture to a new audience when joining or leaving a raid.
    void set_roster(bool group, bool raid) {
        if (grouped == group && raided == raid) return;
        cancel();
        grouped = group;
        raided = raid;
        if (!group) state.leave(game::pings::Scope::Group);
        if (!raid) state.leave(game::pings::Scope::Raid);
        if (feed_scope == game::pings::Scope::Raid ? !raid : !group) feed_until = 0;
    }
    // A slash command can finish a wheel opened before the current selection changed.
    PingTarget selection(PingTarget current) const { return wheel ? target : current; }
    static PingAim resolve(PingAim mode, game::pings::Kind kind, bool selected) {
        if (kind == game::pings::Kind::Mana && (mode == PingAim::Auto || mode == PingAim::Cursor))
            return PingAim::Self;
        if (mode != PingAim::Auto) return mode;
        return selected ? PingAim::Target : PingAim::Ground;
    }
    void suspend() {
        // Disabling and re-enabling the feature must not buy another burst of calls or sounds.
        const auto budget = state.local;
        const auto chime = state.nextSound;
        *this = {};
        state.local = budget;
        state.nextSound = chime;
    }
    void cancel() {
        wheel = false;
        placing.reset();
        gesture.reset();
        preview.reset();
        target = {};
    }
    void message(std::string text, game::pings::Time now) {
        notice = std::move(text);
        notice_until = now + 2800;
    }
};

} // namespace hailstone::app
