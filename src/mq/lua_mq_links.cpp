// MacroQuest's chat link functions for the MQ-style scripts (docs/plugins.md "Chat links"): mq.ExtractLinks,
// mq.ParseItemLink, mq.StripTextLinks and mq.LinkTypes, as MacroQuest's Lua binds them (lua_EQBindings.cpp, "Text
// Links") over eqlib's ExtractLink / ParseItemLink (game/ItemLinks.cpp) in its emulator (RoF2) build: a link's text
// is found by its tag code as there, and an item link's body is RoF2's (game/item_links.h; also the wide form).

#include "mq/lua_script.h"

#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

#include "game/item_links.h"
#include "plugin/lua_keep.h"

namespace hailstone::mq {

namespace {

constexpr char kTagChar = '\x12';
// eqlib's ETagCodes.
enum LinkType : int {
    kItem = 0, kPlayer, kSpam, kAchievement, kDialog, kCommand, kSpell, kFaction, kCommand2, kUnknown9,
    kInvalid = -1,
};
// eqlib's MAX_EXTRACT_LINKS: ExtractLinks gives at most this many.
constexpr int kMaxLinks = 11;
// RoF2's item tag: the marker, the code and the 55-character body come before the item's name (eqlib's TagSizes,
// "58 on emu", less the closing marker).
constexpr std::size_t kItemTextOffset = 57;

struct Found {
    int type = kInvalid;
    std::size_t begin = 0, end = 0;           // the whole link, both markers included
    std::size_t text_begin = 0, text_end = 0; // its visible text
};

// The first link in `s` from `from` (eqlib's ExtractLink): kInvalid when there is none or it is not closed.
Found extract_link(std::string_view s, std::size_t from) {
    Found f;
    if (s.size() < from + 4) return f;
    const std::size_t i = s.find(kTagChar, from);
    if (i == std::string_view::npos || i + 2 > s.size()) return f;
    const std::size_t close = s.find(kTagChar, i + 2);
    if (close == std::string_view::npos) return f;
    f.begin = i;
    f.end = close + 1;
    f.type = s[i + 1] - '0';
    f.text_begin = f.text_end = close;
    auto text_from = [&](std::size_t at) {
        f.text_begin = at < close ? at : close;
        f.text_end = close;
    };
    switch (f.type) {
    case kItem: {
        // The wide (8-digit) body too: game/item_links.h knows where its name starts.
        if (const auto link = game::parse_item_link(s.substr(i + 1, close - i - 1)))
            text_from(close - link->text.size());
        else
            text_from(i + kItemTextOffset);
        break;
    }
    case kPlayer:
        text_from(i + 2);
        if (f.text_begin < close && s[f.text_begin] == ':') ++f.text_begin;
        break;
    case kSpam: break; // "(SPAM)", below
    case kAchievement:
    case kSpell:
    case kFaction:
        if (const std::size_t q = s.find('\'', i + 1); q != std::string_view::npos && q < close) text_from(q + 1);
        break;
    case kDialog: {
        text_from(i + 2);
        const std::size_t colon = s.find(':', f.text_begin);
        if (colon != std::string_view::npos && colon < close) f.text_end = colon;
        break;
    }
    case kCommand2:
        if (const std::size_t colon = s.find(':', i + 1); colon != std::string_view::npos && colon < close) {
            text_from(colon + 1);
            break;
        }
        text_from(i + 2);
        break;
    case kCommand:
    case kUnknown9: text_from(i + 2); break;
    default: break; // a code eqlib does not know: counted, with no text
    }
    return f;
}

void push_link(lua_State* L, std::string_view s, const Found& f) {
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, f.type);
    lua_setfield(L, -2, "type");
    lua_pushlstring(L, s.data() + f.begin, f.end - f.begin);
    lua_setfield(L, -2, "link");
    if (f.type == kSpam) lua_pushliteral(L, "(SPAM)");
    else lua_pushlstring(L, s.data() + f.text_begin, f.text_end - f.text_begin);
    lua_setfield(L, -2, "text");
}

// mq.ExtractLinks(text): the links in the text, in order, each {type = mq.LinkTypes.*, link = the whole link with its
// markers, text = what it shows}.
int l_extract_links(lua_State* L) {
    std::size_t n = 0;
    const char* text = luaL_checklstring(L, 1, &n);
    const std::string_view s(text, n);
    lua_newtable(L);
    std::size_t at = 0;
    for (int count = 0; count < kMaxLinks; ++count) {
        const Found f = extract_link(s, at);
        if (f.type == kInvalid) break;
        push_link(L, s, f);
        lua_rawseti(L, -2, count + 1);
        at = f.end;
    }
    return 1;
}

// What an item link holds, kept out of the C function's frame (a push may raise: Lua is built as C).
struct ItemFields {
    bool ok = false, has_name = false;
    game::ItemLink link;
};

int l_is_socketed(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "sockets");
    bool any = false;
    if (lua_istable(L, -1))
        for (lua_Integer i = 1; i <= 6 && !any; ++i) {
            lua_rawgeti(L, -1, i);
            any = lua_tointeger(L, -1) != 0;
            lua_pop(L, 1);
        }
    lua_pushboolean(L, any);
    return 1;
}

// mq.ParseItemLink(link): a whole item link (with its markers and name) or its body alone, as {itemID, sockets
// (6 augment ids), socketLuck, isEvolving, evolutionGroup, evolutionLevel, ornamentationIconID, luck, itemHash,
// itemName (a whole link's only), IsSocketed()}; nil for anything else. RoF2 links have no luck: socketLuck and luck
// are 0, as eqlib's emulator build leaves them unread.
int l_parse_item_link(lua_State* L) {
    std::size_t n = 0;
    const char* text = luaL_checklstring(L, 1, &n);
    const std::string_view s(text, n);
    ItemFields& out = plugin::lua_keep<ItemFields>(L);
    plugin::cxx_guard(L, [&] {
        if (!s.empty() && s.front() == kTagChar) {
            const Found f = extract_link(s, 0);
            if (f.type != kItem || f.begin != 0) return;
            auto link = game::parse_item_link(s.substr(1, f.end - 2));
            if (!link) return;
            out.link = std::move(*link);
            out.has_name = true;
            out.ok = true;
            return;
        }
        // The body alone: no name may follow it.
        auto link = game::parse_item_link(std::string("0") + std::string(s));
        if (!link || !link->text.empty()) return;
        out.link = std::move(*link);
        out.ok = true;
    });
    if (!out.ok) {
        lua_pushnil(L);
        return 1;
    }
    const game::ItemLink& l = out.link;
    lua_createtable(L, 0, 11);
    lua_pushinteger(L, l.item_id);
    lua_setfield(L, -2, "itemID");
    lua_createtable(L, 6, 0);
    for (std::size_t i = 0; i < l.augments.size(); ++i) {
        lua_pushinteger(L, l.augments[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
    }
    lua_setfield(L, -2, "sockets");
    lua_createtable(L, 6, 0);
    for (lua_Integer i = 1; i <= 6; ++i) {
        lua_pushinteger(L, 0);
        lua_rawseti(L, -2, i);
    }
    lua_setfield(L, -2, "socketLuck");
    lua_pushboolean(L, l.is_evolving != 0);
    lua_setfield(L, -2, "isEvolving");
    lua_pushinteger(L, l.evolve_group);
    lua_setfield(L, -2, "evolutionGroup");
    lua_pushinteger(L, l.evolve_level);
    lua_setfield(L, -2, "evolutionLevel");
    lua_pushinteger(L, l.ornament_icon);
    lua_setfield(L, -2, "ornamentationIconID");
    lua_pushinteger(L, 0);
    lua_setfield(L, -2, "luck");
    lua_pushinteger(L, l.hash);
    lua_setfield(L, -2, "itemHash");
    if (out.has_name) {
        lua_pushlstring(L, l.text.data(), l.text.size());
        lua_setfield(L, -2, "itemName");
    }
    lua_pushcfunction(L, l_is_socketed);
    lua_setfield(L, -2, "IsSocketed");
    lua_remove(L, -2); // the box
    return 1;
}

// mq.StripTextLinks(text): the text as the player reads it, each link replaced by what it shows.
int l_strip_text_links(lua_State* L) {
    std::size_t n = 0;
    const char* text = luaL_checklstring(L, 1, &n);
    std::string& out = plugin::lua_keep<std::string>(L);
    plugin::cxx_guard(L, [&] { out = game::strip_links(std::string_view(text, n)); });
    lua_pushlstring(L, out.data(), out.size());
    lua_remove(L, -2); // the box
    return 1;
}

} // namespace

void add_link_functions(lua_State* L) {
    for (auto [n, fn] : std::initializer_list<std::pair<const char*, lua_CFunction>>{
             {"ExtractLinks", l_extract_links}, {"ParseItemLink", l_parse_item_link},
             {"StripTextLinks", l_strip_text_links}}) {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, n);
    }
    lua_createtable(L, 0, 9);
    for (auto [n, v] : std::initializer_list<std::pair<const char*, int>>{
             {"Item", kItem}, {"Player", kPlayer}, {"Spam", kSpam}, {"Achievement", kAchievement},
             {"Dialog", kDialog}, {"Command", kCommand}, {"Spell", kSpell}, {"Faction", kFaction},
             {"Invalid", kInvalid}}) {
        lua_pushinteger(L, v);
        lua_setfield(L, -2, n);
    }
    lua_setfield(L, -2, "LinkTypes");
}

} // namespace hailstone::mq
