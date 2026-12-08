#include "app/debug_m2_spell.h"

#include <charconv>
#include <system_error>
#include <vector>

namespace hailstone::app {

namespace {

constexpr std::string_view kUsage = "usage: /debug_m2_spell_change [effect] <n> [key=value ... | off], "
                                    "/debug_m2_spell_change off, or nothing for the spells last cast";
constexpr std::string_view kPlayUsage = "usage: /debug_m2_spell_play <spell> [casting | landing]";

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
    if (ec != std::errc{} || end != s.data() + s.size() || v < 1 || v > 2'147'483'647u) return std::nullopt;
    return v;
}

} // namespace

std::optional<SpellChange> parse_spell_change(std::string_view args, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<SpellChange> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    auto words = words_of(args);
    SpellChange c;
    if (words.empty()) return c; // Recent
    if (words.size() == 1 && words[0] == "off") {
        c.action = SpellChange::Action::AllOff;
        return c;
    }
    std::size_t at = 0;
    if (words[0] == "effect") {
        c.effect = true;
        at = 1;
    }
    if (at >= words.size()) return fail(std::string(kUsage));
    const auto n = number_of(words[at]);
    if (!n) return fail(c.effect ? "an effect is its number, 1 or more" : "a spell is its id, 1 or more");
    c.number = *n;
    ++at;
    if (at == words.size()) {
        c.action = SpellChange::Action::Describe;
        return c;
    }
    if (words[at] == "off") {
        if (at + 1 != words.size()) return fail(std::string(kUsage));
        c.action = SpellChange::Action::Off;
        return c;
    }
    // key=value, a value running on over the words with no '=' after it (offset=0 0 1, sound=a.wav 50, b.wav 50).
    c.action = SpellChange::Action::Try;
    std::string line;
    for (; at < words.size(); ++at) {
        const std::string_view w = words[at];
        if (const auto eq = w.find('='); eq != std::string_view::npos) {
            if (eq == 0) return fail("key=value: a key before the '='");
            if (!line.empty()) c.keys += line + "\n";
            line = std::string(w.substr(0, eq)) + " = " + std::string(w.substr(eq + 1));
        } else if (line.empty()) {
            return fail("after the number, key=value (spell_visual=1007, landing_scale=2, offset=0 0 1 ...) or off");
        } else {
            line += " " + std::string(w);
        }
    }
    if (!line.empty()) c.keys += line + "\n";
    return c;
}

std::optional<SpellPlay> parse_spell_play(std::string_view args, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<SpellPlay> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    const auto words = words_of(args);
    if (words.empty() || words.size() > 2) return fail(std::string(kPlayUsage));
    const auto n = number_of(words[0]);
    if (!n) return fail("a spell is its id, 1 or more");
    SpellPlay p;
    p.spell = *n;
    if (words.size() == 2) {
        if (words[1] == "casting") {
            p.landing = false;
        } else if (words[1] == "landing") {
            p.casting = false;
        } else if (words[1] == "flight" || words[1] == "lasting") {
            return fail(std::string(words[1]) + " is not played by this command yet: casting or landing");
        } else {
            return fail(std::string(kPlayUsage));
        }
    }
    return p;
}

} // namespace hailstone::app
