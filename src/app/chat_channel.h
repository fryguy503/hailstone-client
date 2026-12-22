#pragma once

// The chat view's channel of a connection's chat line: the window's (ClientApp) and a headless box's (BoxLogin,
// whose view keeps the lines /report reads).

#include "net/game_connection.h"
#include "ui/dev_screens.h"

namespace hailstone::app {

inline ui::ChatChannel chat_channel(net::ChatEvent::Kind k) {
    using K = net::ChatEvent::Kind;
    using C = ui::ChatChannel;
    switch (k) {
    case K::Say: return C::Say;
    case K::Tell: return C::Tell;
    case K::Group: return C::Group;
    case K::Guild: return C::Guild;
    case K::Raid: return C::Raid;
    case K::Shout: return C::Shout;
    case K::Auction: return C::Auction;
    case K::OOC: return C::OOC;
    case K::Emote: return C::Emote;
    case K::Combat: return C::Combat;
    case K::Spell: return C::Spell;
    default: return C::System;
    }
}

} // namespace hailstone::app
