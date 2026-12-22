#pragma once

// What a headless box shows in its console (and its log) besides its own status: the chat lines worth a glance
// (docs/research/headless-boxes.md "Starting a box"). Which kinds is box.console_chat in hailstone.ini, a list of the
// words below ("tell, group, raid, guild, shout, system" unset; "none" for none); "scripts" adds the plugins' and
// scripts' own output, which is left out otherwise (E3 says a great deal).

#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "game/item_links.h"
#include "net/chat_event.h"

namespace hailstone::app {

inline constexpr std::string_view kBoxConsoleChatDefault = "tell, group, raid, guild, shout, system";

// The words, by ChatEvent::Kind.
inline constexpr std::array<std::string_view, static_cast<std::size_t>(net::ChatEvent::Kind::Other) + 1>
    kBoxChatKindWords = {"system", "say", "tell", "group", "guild", "raid", "shout",
                         "auction", "ooc", "emote", "combat", "spell", "other"};

struct BoxConsoleChat {
    std::uint32_t kinds = 0; // a bit per ChatEvent::Kind
    bool scripts = false;
    std::vector<std::string> unknown; // words not understood (said once in the log)

    bool shows(const net::ChatEvent& c) const {
        if (c.from_code && !scripts) return false;
        return (kinds >> static_cast<unsigned>(c.kind)) & 1u;
    }
};

// The setting's words, separated by commas or spaces, in any case.
inline BoxConsoleChat box_console_chat(std::string_view setting) {
    BoxConsoleChat out;
    std::string word;
    const auto take = [&] {
        if (word.empty()) return;
        bool known = word == "none";
        if (word == "scripts") {
            out.scripts = known = true;
        } else {
            for (std::size_t i = 0; i < kBoxChatKindWords.size(); ++i)
                if (word == kBoxChatKindWords[i]) {
                    out.kinds |= 1u << i;
                    known = true;
                }
        }
        if (!known) out.unknown.push_back(word);
        word.clear();
    };
    for (const char c : setting) {
        if (c == ',' || c == ' ' || c == '\t') take();
        else word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    take();
    return out;
}

// A line as the console shows it: "[tell] Fippy tells you, 'hi'", an item link as its name, a group of rows (a /who)
// by its title alone.
inline std::string box_console_line(const net::ChatEvent& c) {
    std::string out = "[";
    out += kBoxChatKindWords[static_cast<std::size_t>(c.kind)];
    out += "] ";
    out += game::item_tags_as_text(c.text);
    return out;
}

} // namespace hailstone::app
