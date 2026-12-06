#include "app/debug_hide.h"

#include <charconv>
#include <format>

#include "game/doors.h"

namespace hailstone::app {

namespace {
constexpr std::string_view kPrefix = "[debug_hide] ";

std::vector<std::string> words_of(std::string_view args) {
    std::vector<std::string> out;
    std::string word;
    for (char c : args) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!word.empty()) out.push_back(std::move(word));
            word.clear();
        } else {
            word += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }
    }
    if (!word.empty()) out.push_back(std::move(word));
    return out;
}

std::string kind_name(HiddenObjectTypes::Kind kind) {
    return kind == HiddenObjectTypes::Kind::Door ? "door" : "ground";
}

std::string type_list(const std::set<std::int64_t>& types) {
    if (types.empty()) return "none";
    std::string out;
    for (std::int64_t t : types) out += (out.empty() ? "" : ", ") + std::to_string(t);
    return out;
}

std::string line(std::string_view text) { return std::string(kPrefix) + std::string(text); }
} // namespace

bool HiddenObjectTypes::hidden(const game::Door& d) const { return !doors_.empty() && doors_.contains(d.type); }

bool HiddenObjectTypes::hidden(const game::GroundObject& o) const {
    return !ground_.empty() && ground_.contains(o.type);
}

bool HiddenObjectTypes::is_hidden(Kind kind, std::int64_t type) const { return types(kind).contains(type); }

void HiddenObjectTypes::set(Kind kind, std::int64_t type, bool hide) {
    auto& set = kind == Kind::Door ? doors_ : ground_;
    if (hide) set.insert(type);
    else set.erase(type);
}

void HiddenObjectTypes::clear() {
    doors_.clear();
    ground_.clear();
}

std::vector<std::string> run_debug_hide(HiddenObjectTypes& hidden, std::string_view args,
                                        const ObjectTypeCounts& present) {
    using Kind = HiddenObjectTypes::Kind;
    const auto words = words_of(args);
    std::vector<std::string> out;
    auto usage = [&] {
        out.push_back(line(std::format("hidden: doors {}; ground objects {}",
                                       type_list(hidden.types(Kind::Door)), type_list(hidden.types(Kind::Ground)))));
        out.push_back(line("/debug_hide door|ground: the types in this zone; /debug_hide door|ground <type> [on|off]: "
                           "hide or show a type; /debug_hide clear: show everything"));
    };
    if (words.empty()) {
        usage();
        return out;
    }
    if (words[0] == "clear" && words.size() == 1) {
        hidden.clear();
        out.push_back(line("every door and ground object is shown again"));
        return out;
    }
    Kind kind;
    if (words[0] == "door" || words[0] == "doors") kind = Kind::Door;
    else if (words[0] == "ground" || words[0] == "object" || words[0] == "objects") kind = Kind::Ground;
    else {
        usage();
        return out;
    }
    if (words.size() == 1) {
        const auto& counts = kind == Kind::Door ? present.doors : present.ground;
        if (counts.empty()) out.push_back(line(std::format("no {} objects in this zone", kind_name(kind))));
        for (const auto& [type, n] : counts)
            out.push_back(line(std::format("{} type {}: {}{}", kind_name(kind), type, n,
                                           hidden.is_hidden(kind, type) ? " (hidden)" : "")));
        // A hidden type with none in the zone still shows, so it can be found to show it again.
        for (std::int64_t type : hidden.types(kind))
            if (!counts.contains(type)) out.push_back(line(std::format("{} type {}: 0 (hidden)", kind_name(kind), type)));
        return out;
    }
    std::int64_t type = 0;
    const std::string& t = words[1];
    const auto [end, ec] = std::from_chars(t.data(), t.data() + t.size(), type);
    if (ec != std::errc{} || end != t.data() + t.size() || words.size() > 3) {
        usage();
        return out;
    }
    bool hide = !hidden.is_hidden(kind, type);
    if (words.size() == 3) {
        if (words[2] == "on") hide = true;
        else if (words[2] == "off") hide = false;
        else {
            usage();
            return out;
        }
    }
    hidden.set(kind, type, hide);
    const auto& counts = kind == Kind::Door ? present.doors : present.ground;
    const auto n = counts.contains(type) ? counts.at(type) : 0;
    out.push_back(line(std::format("{} type {} {} ({} in this zone)", kind_name(kind), type,
                                   hide ? "hidden" : "shown again", n)));
    return out;
}

} // namespace hailstone::app
