#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/ascii_case.h"

namespace hailstone {

struct WhoClassSpan {
    std::uint32_t class_id = 0;
    std::size_t offset = 0, length = 0; // bytes in the stock /who line
};

// Display metadata kept separate from the game sentence, routing, and the tell link's peer.
struct ChatPresentation {
    int channel = -1;                   // zone chat channel ID, 20 for joined channels
    int channel_number = 0;             // joined list position, one-based
    std::string channel_name;           // name of a server channel
    std::string speaker;                // name actually shown in the sentence, if any
    std::string body;                   // filtered body when compact formatting can replace the sentence
    std::uint8_t class_id = 0, level = 0; // only known player information
    std::string mention;                // local character's name, when it occurs in the incoming body
    std::optional<WhoClassSpan> who_class;
};

// ASCII whole-name matching used by the chat intake and renderer. A player's name is neither a substring of
// another name nor of a number or underscore-delimited identifier.
inline std::size_t chat_mention_position(std::string_view text, std::string_view name) {
    if (name.empty() || name.size() > text.size()) return std::string_view::npos;
    const auto name_char = [](char ch) {
        const char fold = ascii_lower(ch);
        return (fold >= 'a' && fold <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
    };
    for (std::size_t at = 0; at <= text.size() - name.size(); ++at) {
        const std::size_t end = at + name.size();
        if ((at == 0 || !name_char(text[at - 1])) && (end == text.size() || !name_char(text[end])) &&
            iequals(text.substr(at, name.size()), name)) return at;
    }
    return std::string_view::npos;
}

} // namespace hailstone
