#pragma once

#include "game/eq_names.h"
#include "net/game_connection.h"
#include "ui/dev_screens.h"

namespace hailstone::app {

// A queued action is consumed after the connection and keyboard have both had another turn.
inline bool delete_confirmed_character(net::GameConnection& conn, ui::CharacterSelectView& view) {
    if (conn.state() != net::ConnectionState::CharacterSelect || view.roster != conn.characters_serial() ||
        !view.confirmed.matches(view)) return false;
    conn.delete_character(view.confirmed.name);
    view.busy = true;
    return true;
}

// OP_SendCharInfo opens the roster before the answer to OP_CharacterCreateRequest. Allow Cancel and name
// edits while waiting, then populate the open editor once without replacing the player's edits.
inline void load_creation_options(ui::CharacterCreateView& view, const std::optional<net::CharCreateData>& data,
                                  std::uint32_t expansions) {
    view.waiting_for_options = !data;
    if (!data) {
        view.status = {"Waiting for character creation options from the server...", false};
        return;
    }
    view.status = {};
    view.options.clear();
    // Only the combinations the account's expansions allow (0x7f2d00, as the stock page's).
    for (const auto& c : data->combos) {
        if (!net::char_create_allowed(c, expansions) || !game::is_playable_race(c.race)) continue;
        ui::CreateOption o{c.race, c.class_, c.deity, c.zone, {}, {}};
        for (const auto& a : data->allocations)
            if (a.index == c.allocation_index) o.base = a.base, o.points = a.points;
        view.options.push_back(o);
    }
    if (view.options.empty()) view.status = {"The server offered no available character choices.", true};
    ui::create_normalize(view);
}

} // namespace hailstone::app
