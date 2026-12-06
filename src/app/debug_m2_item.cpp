#include "app/debug_m2_item.h"

#include <charconv>
#include <system_error>
#include <vector>

namespace hailstone::app {

namespace {

constexpr std::string_view kUsage = "usage: /debug_m2_item_change <n | primary | secondary> <itemdbc row | M2 name> "
                                    "[key=value ...], /debug_m2_item_change <n | primary | secondary> off, or "
                                    "/debug_m2_item_change off";

std::vector<std::string_view> words_of(std::string_view s) {
    std::vector<std::string_view> out;
    for (std::size_t at = 0; at < s.size();) {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t')) ++at;
        std::size_t end = at;
        while (end < s.size() && s[end] != ' ' && s[end] != '\t') ++end;
        if (end > at) out.push_back(s.substr(at, end - at));
        at = end;
    }
    return out;
}

std::optional<std::uint32_t> number_of(std::string_view s) {
    std::uint32_t v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size()) return std::nullopt;
    return v;
}

} // namespace

std::optional<ItemChange> parse_item_change(std::string_view args, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<ItemChange> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    const auto words = words_of(args);
    if (words.empty()) return fail(std::string(kUsage));
    ItemChange c;
    if (words.size() == 1 && words[0] == "off") {
        c.which = ItemChange::Which::All;
        c.off = true;
        return c;
    }
    if (words.size() < 2) return fail(std::string(kUsage));
    if (words[0] == "primary") {
        c.which = ItemChange::Which::Primary;
    } else if (words[0] == "secondary") {
        c.which = ItemChange::Which::Secondary;
    } else if (const auto n = number_of(words[0]); n && *n >= 1) {
        c.number = *n;
    } else {
        return fail("the item is an item model number (the n of IT<n>), primary or secondary");
    }
    if (words[1] == "off") {
        if (words.size() > 2) return fail(std::string(kUsage));
        c.off = true;
        return c;
    }
    // The look: an Item.dbc row, else an M2's name.
    if (words[1].find('=') != std::string_view::npos)
        return fail("the look comes first: an itemdbc row or an M2's name, then key=value");
    if (const auto row = number_of(words[1])) {
        if (*row < 1) return fail("an itemdbc row is 1 or more");
        c.keys = "itemdbc = " + std::string(words[1]) + "\n";
    } else {
        c.keys = "m2model = " + std::string(words[1]) + "\n";
    }
    // key=value, a value running on over the words with no '=' after it (offset=0 0 1).
    std::string line;
    for (std::size_t i = 2; i < words.size(); ++i) {
        const std::string_view w = words[i];
        if (const auto eq = w.find('='); eq != std::string_view::npos) {
            if (eq == 0) return fail("key=value: a key before the '='");
            if (!line.empty()) c.keys += line + "\n";
            line = std::string(w.substr(0, eq)) + " = " + std::string(w.substr(eq + 1));
        } else if (line.empty()) {
            return fail("after the look, key=value (scale=1.2, turn=90, offset=0 0 1 ...)");
        } else {
            line += " " + std::string(w);
        }
    }
    if (!line.empty()) c.keys += line + "\n";
    return c;
}

} // namespace hailstone::app
