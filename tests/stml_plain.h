#pragma once

// An STML string without its colour tags (<C "#RRGGBB"> ... </C>), for tests that check the words.

#include <string>
#include <string_view>

inline std::string stml_without_colors(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        if (s.substr(i, 3) == "<C " || s.substr(i, 3) == "<c ") {
            const auto end = s.find('>', i);
            if (end != std::string_view::npos) { i = end + 1; continue; }
        }
        if (s.substr(i, 4) == "</C>" || s.substr(i, 4) == "</c>") { i += 4; continue; }
        out += s[i++];
    }
    return out;
}
