#pragma once

// A line for the chat windows, as the connection queues it (GameConnection::poll_chat). Its own header so the box
// stream (net/box_stream.h, step 3c) carries a box's lines without the whole connection.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/chat_presentation.h"

namespace hailstone::net {

inline constexpr std::size_t kChatGroupMaxTitleBytes = 80;
inline constexpr std::size_t kChatGroupMaxRows = 32;
inline constexpr std::size_t kChatGroupMaxRowBytes = 1024;

struct ChatEvent {
    enum class Kind : std::uint8_t { System, Say, Tell, Group, Guild, Raid, Shout, Auction, OOC, Emote, Combat, Spell, Other };
    Kind kind = Kind::System;
    std::string text;
    std::uint32_t rgb = 0; // 0xRRGGBB when the line has its own colour (consider), else 0
    // The original's colour index of the line (dsp_chat's colour: the basic colours below 256, the user colours
    // 256.. that the chat windows' filters route by, eqlib USERCOLOR_*; the server's Chat::*), 0 when not known.
    std::uint32_t color = 0;
    std::string peer; // the player the line is from: a tell's other player (the sender, or whom we told), a channel's
                      // speaker (Hailstone: the modern chat's name links)
    std::vector<std::string> group; // the group's plain text rows. When nonempty, text is its title.
    // Hailstone: the chat windows route a plugin's or script's own output to game::kChatChannelCode.
    bool from_code = false;
    // The string id of a line from OP_FormattedMessage (0 for any other), which the chat windows route a few by
    // (game::chat_channel_of_message).
    std::uint32_t string_id = 0;
    // Hailstone: never hidden by /filter name's texts (its own replies, as MacroQuest's never go through its filter).
    bool unfiltered = false;
    ChatPresentation presentation;
    // Carried only to the live UI. Chat history and formatters do not retain bubble speech.
    struct Speech {
        std::uint32_t speaker = 0;
        Kind channel = Kind::System;
        std::string body;
        bool use_line = false;
        std::uint64_t incarnation = 0;
        // Incoming player chat with a local identity. Independent of the optional bubble spawn.
        // The box stream does not forward this flag, so a displayed copy cannot speak twice.
        bool incoming = false;
    } speech{};
};

} // namespace hailstone::net
