#pragma once

// /debug_hide: doors and ground objects of chosen types taken out of the world (not drawn, not solid, not
// clickable), to see whether one of them causes a problem in a zone. A debugging aid of Hailstone's; nothing is
// saved, and the server is told nothing (the records stay in the connection).
//
//   /debug_hide                        the types hidden, and how to use it
//   /debug_hide door|ground            the types in this zone, with their counts, the hidden ones marked
//   /debug_hide door|ground <type>     hide that type, or show it again when hidden
//   /debug_hide door|ground <type> on|off   hide (on) or show (off)
//   /debug_hide clear                  show everything again

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::game {
struct Door;
struct GroundObject;
} // namespace hailstone::game

namespace hailstone::app {

class HiddenObjectTypes {
public:
    enum class Kind : std::uint8_t { Door, Ground };

    bool hidden(const game::Door& d) const;
    bool hidden(const game::GroundObject& o) const;
    bool empty() const { return doors_.empty() && ground_.empty(); }

    bool is_hidden(Kind kind, std::int64_t type) const;
    void set(Kind kind, std::int64_t type, bool hide);
    void clear();
    const std::set<std::int64_t>& types(Kind kind) const { return kind == Kind::Door ? doors_ : ground_; }

private:
    std::set<std::int64_t> doors_, ground_;
};

// Runs `/debug_hide <args>` against `hidden`; `present` counts the zone's doors or ground objects by type, for the
// listing of a kind (taken only when asked). The lines for chat, each prefixed "[debug_hide]".
struct ObjectTypeCounts {
    std::map<std::int64_t, std::size_t> doors, ground;
};
std::vector<std::string> run_debug_hide(HiddenObjectTypes& hidden, std::string_view args,
                                        const ObjectTypeCounts& present);

} // namespace hailstone::app
