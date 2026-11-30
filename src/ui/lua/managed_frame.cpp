#include "ui/lua/managed_frame.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <type_traits>

#include "core/lua_keep.h"

namespace hailstone::ui::lua::managed_frame {
namespace {

constexpr std::size_t kIdLength = 48, kTextLength = 96, kStringLength = 256;
constexpr std::size_t kResources = 16, kOptions = 24, kChoices = 24;
constexpr std::size_t kSettingsCount = 256, kSettingsLength = 24576;
constexpr lua_Integer kIntegerLimit = 100000;

bool alpha(unsigned char c) { return c >= 'a' && c <= 'z'; }
bool digit(unsigned char c) { return c >= '0' && c <= '9'; }

// The bars the Modern pack can draw (ui/modern/lib/unit_frames.lua, colorDefaults). Anything else would give the
// pack a bar with no defaults, so a descriptor naming one is refused (docs/plugins.md).
constexpr std::array<std::string_view, 7> kResourceIds{"health", "mana", "endurance", "pet", "cast", "aggro", "totHealth"};

bool resource_id(std::string_view s) {
    return std::find(kResourceIds.begin(), kResourceIds.end(), s) != kResourceIds.end();
}

bool local_id(std::string_view s) {
    return !s.empty() && s.size() <= kIdLength && (alpha(s.front()) || digit(s.front())) &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return alpha(c) || digit(c) || c == '-' || c == '_'; });
}

bool setting_key(std::string_view s) {
    return !s.empty() && s.size() <= kTextLength && s.front() != '.' && s.back() != '.' &&
           s.find("..") == std::string_view::npos && std::all_of(s.begin(), s.end(), [](unsigned char c) {
               return alpha(c) || (c >= 'A' && c <= 'Z') || digit(c) || c == '-' || c == '_' || c == '.';
           });
}

bool plain_text(std::string_view s, std::size_t max) {
    return s.size() <= max && std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool color(std::string_view s) {
    return (s.size() == 7 || s.size() == 9) && s.front() == '#' &&
           std::all_of(s.begin() + 1, s.end(), [](unsigned char c) {
               return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
           });
}

std::string_view string_at(lua_State* L, int index) {
    if (lua_type(L, index) != LUA_TSTRING) return {};
    std::size_t length = 0;
    const char* bytes = lua_tolstring(L, index, &length);
    return {bytes, length};
}

void raw_field(lua_State* L, int table, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, table);
}

std::string_view string_field(lua_State* L, int table, const char* key) {
    raw_field(L, table, key);
    const auto value = string_at(L, -1);
    lua_pop(L, 1);
    return value; // the value remains reachable through the input table
}

std::optional<lua_Integer> integer_field(lua_State* L, int table, const char* key) {
    raw_field(L, table, key);
    const auto value = lua_isinteger(L, -1) ? std::optional{lua_tointeger(L, -1)} : std::nullopt;
    lua_pop(L, 1);
    return value;
}

std::optional<Value> value_at(lua_State* L, int index) {
    switch (lua_type(L, index)) {
    case LUA_TBOOLEAN: return lua_toboolean(L, index) != 0;
    case LUA_TNUMBER:
        if (lua_isinteger(L, index)) return lua_tointeger(L, index);
        if (const auto value = lua_tonumber(L, index); std::isfinite(value)) return value;
        break;
    case LUA_TSTRING:
        if (const auto s = string_at(L, index); plain_text(s, kStringLength)) return std::string(s);
        break;
    }
    return std::nullopt;
}

// Walk only dense arrays. Check raw keys before reading values, without invoking add-on metamethods.
template <typename Read>
bool read_array(lua_State* L, int index, std::size_t max, Read read) {
    if (lua_isnil(L, index)) return true;
    if (!lua_istable(L, index)) return false;
    index = lua_absindex(L, index);
    const auto length = lua_rawlen(L, index);
    if (length > max) return false;
    lua_pushnil(L);
    while (lua_next(L, index)) {
        const auto i = lua_tointeger(L, -2);
        const bool valid = lua_isinteger(L, -2) && i > 0 && static_cast<std::size_t>(i) <= length;
        lua_pop(L, valid ? 1 : 2);
        if (!valid) return false;
    }
    for (std::size_t i = 1; i <= length; ++i) {
        lua_rawgeti(L, index, static_cast<lua_Integer>(i));
        const bool valid = read();
        lua_pop(L, 1);
        if (!valid) return false;
    }
    return true;
}

bool add_unique(lua_State* L, std::vector<std::string>& values, std::string_view value) {
    if (std::find(values.begin(), values.end(), value) != values.end()) return false;
    core::cxx_guard(L, [&] { values.emplace_back(value); });
    return true;
}

bool applies_to(const Option& option, const Value& value) {
    if (option.kind == "toggle") return std::holds_alternative<bool>(value);
    if (option.kind == "integer") {
        const auto* number = std::get_if<lua_Integer>(&value);
        return number && *number >= option.low && *number <= option.high;
    }
    const auto* text = std::get_if<std::string>(&value);
    if (!text) return false;
    if (option.kind == "color") return color(*text);
    return std::find(option.choices.begin(), option.choices.end(), *text) != option.choices.end();
}

bool read_option(lua_State* L, int i, Option& out) {
    if (!lua_istable(L, i)) return false;
    i = lua_absindex(L, i);
    const auto key = string_field(L, i, "key");
    const auto label = string_field(L, i, "label");
    const auto kind = string_field(L, i, "kind");
    if (!local_id(key) || label.empty() || !plain_text(label, kTextLength) ||
        (kind != "toggle" && kind != "integer" && kind != "choice" && kind != "color")) return false;
    core::cxx_guard(L, [&] {
        out.key = key;
        out.label = label;
        out.kind = kind;
    });
    if (kind == "integer") {
        auto low = integer_field(L, i, "low");
        auto high = integer_field(L, i, "high");
        if (!low || !high || *low > *high || *low < -kIntegerLimit || *high > kIntegerLimit) return false;
        out.low = *low;
        out.high = *high;
    } else if (kind == "choice") {
        raw_field(L, i, "options");
        const bool valid = read_array(L, -1, kChoices, [&] {
            const auto text = string_at(L, -1);
            return !text.empty() && plain_text(text, kTextLength) && add_unique(L, out.choices, text);
        });
        lua_pop(L, 1);
        if (!valid || out.choices.empty()) return false;
    }
    raw_field(L, i, "value");
    bool valid = false;
    core::cxx_guard(L, [&] {
        auto value = value_at(L, -1);
        if (value && applies_to(out, *value)) {
            out.value = std::move(*value);
            valid = true;
        }
    });
    lua_pop(L, 1);
    return valid;
}

bool valid_extra(const Descriptor& frame, std::string_view field, const Value& value) {
    if (!field.starts_with("extra.")) return true;
    const auto key = field.substr(6);
    const auto it = std::find_if(frame.options.begin(), frame.options.end(), [&](const Option& o) { return o.key == key; });
    return it != frame.options.end() && applies_to(*it, value);
}

void push_text(lua_State* L, const char* field, const std::string& value) {
    lua_pushlstring(L, value.data(), value.size());
    lua_setfield(L, -2, field);
}

void push_list(lua_State* L, const char* field, const std::vector<std::string>& values) {
    lua_createtable(L, static_cast<int>(values.size()), 0);
    for (std::size_t i = 0; i < values.size(); ++i) {
        lua_pushlstring(L, values[i].data(), values[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, field);
}

void push_value(lua_State* L, const Value& value) {
    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) lua_pushboolean(L, v);
        else if constexpr (std::is_same_v<T, lua_Integer>) lua_pushinteger(L, v);
        else if constexpr (std::is_same_v<T, lua_Number>) lua_pushnumber(L, v);
        else lua_pushlstring(L, v.data(), v.size());
    }, value);
}

} // namespace

std::string key(std::string_view owner, std::string_view id) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string full = "addon:";
    for (unsigned char c : owner) {
        full += hex[c >> 4];
        full += hex[c & 15];
    }
    full += '/';
    full += id;
    return full;
}

std::string_view id_at(lua_State* L, int index) {
    const auto id = string_at(L, index);
    return local_id(id) ? id : std::string_view{};
}

bool read_descriptor(lua_State* L, int i, Descriptor& out) {
    if (!lua_istable(L, i)) return false;
    i = lua_absindex(L, i);
    const auto title = string_field(L, i, "title");
    const auto kind = string_field(L, i, "kind");
    if (title.empty() || !plain_text(title, kTextLength) ||
        (kind != "raid" && kind != "party" && kind != "unit" && kind != "list" && kind != "cast")) return false;
    core::cxx_guard(L, [&] {
        out.title = title;
        out.kind = kind;
    });

    raw_field(L, i, "follow_presets");
    const bool valid_follow = lua_isnil(L, -1) || lua_isboolean(L, -1);
    out.follow_presets = lua_isnil(L, -1) || lua_toboolean(L, -1);
    lua_pop(L, 1);
    if (!valid_follow) return false;

    raw_field(L, i, "resources");
    const bool valid_resources = read_array(L, -1, kResources, [&] {
        const auto resource = string_at(L, -1);
        return resource_id(resource) && add_unique(L, out.resources, resource);
    });
    lua_pop(L, 1);
    if (!valid_resources) return false;

    raw_field(L, i, "options");
    const bool valid_options = read_array(L, -1, kOptions, [&] {
        // The descriptor's Lua-owned box also owns each option while raw field reads can raise.
        core::cxx_guard(L, [&] { out.options.emplace_back(); });
        auto& option = out.options.back();
        return read_option(L, -1, option) && std::none_of(out.options.begin(), out.options.end() - 1,
                [&](const Option& o) { return o.key == option.key; });
    });
    lua_pop(L, 1);
    return valid_options;
}

void push_descriptor(lua_State* L, const Descriptor& frame) {
    lua_createtable(L, 0, 8);
    push_text(L, "id", frame.id);
    push_text(L, "owner", frame.owner);
    push_text(L, "key", frame.key);
    push_text(L, "title", frame.title);
    push_text(L, "kind", frame.kind);
    push_list(L, "resources", frame.resources);
    lua_pushboolean(L, frame.follow_presets);
    lua_setfield(L, -2, "follow_presets");
    lua_createtable(L, static_cast<int>(frame.options.size()), 0);
    for (std::size_t i = 0; i < frame.options.size(); ++i) {
        const auto& option = frame.options[i];
        lua_createtable(L, 0, 7);
        push_text(L, "key", option.key);
        push_text(L, "label", option.label);
        push_text(L, "kind", option.kind);
        push_value(L, option.value);
        lua_setfield(L, -2, "value");
        if (option.kind == "integer") {
            lua_pushinteger(L, option.low);
            lua_setfield(L, -2, "low");
            lua_pushinteger(L, option.high);
            lua_setfield(L, -2, "high");
        } else if (option.kind == "choice") {
            push_list(L, "options", option.choices);
        }
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "options");
}

bool read_settings(lua_State* L, int index, const Descriptor& frame, Settings& out) {
    if (lua_isnil(L, index)) return true; // a reset prepends no inherited values
    if (!lua_istable(L, index)) return false;
    index = lua_absindex(L, index);
    lua_pushnil(L);
    while (lua_next(L, index)) {
        const auto field = string_at(L, -2);
        bool valid = false;
        if (out.size() < kSettingsCount && setting_key(field)) core::cxx_guard(L, [&] {
            auto value = value_at(L, -1);
            if (value && valid_extra(frame, field, *value)) {
                out.emplace(field, std::move(*value));
                valid = true;
            }
        });
        lua_pop(L, valid ? 1 : 2);
        if (!valid) return false;
    }
    return true;
}

Settings decode_settings(std::string_view encoded, const Descriptor& frame) {
    if (encoded.size() > kSettingsLength || !encoded.starts_with("1 ")) return {};
    std::istringstream in{std::string(encoded.substr(2))};
    in.imbue(std::locale::classic());
    Settings out;
    for (std::size_t i = 0; (in >> std::ws).peek() != std::char_traits<char>::eof(); ++i) {
        std::string field;
        char type = 0;
        if (i == kSettingsCount || !(in >> std::quoted(field) >> type) || !setting_key(field)) return {};
        Value value;
        switch (type) {
        case 'b': {
            int v = 0;
            if (!(in >> v) || (v != 0 && v != 1)) return {};
            value = v != 0;
            break;
        }
        case 'i': {
            lua_Integer v = 0;
            if (!(in >> v)) return {};
            value = v;
            break;
        }
        case 'n': {
            lua_Number v = 0;
            if (!(in >> v) || !std::isfinite(v)) return {};
            value = v;
            break;
        }
        case 's': {
            std::string v;
            if (!(in >> std::quoted(v)) || !plain_text(v, kStringLength)) return {};
            value = std::move(v);
            break;
        }
        default: return {};
        }
        // A reloaded add-on can change its custom option schema without resetting its common layout.
        if (valid_extra(frame, field, value)) out.insert_or_assign(std::move(field), std::move(value));
    }
    return out;
}

std::optional<std::string> encode_settings(const Settings& settings) {
    if (settings.empty()) return std::string{};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "1" << std::setprecision(std::numeric_limits<lua_Number>::max_digits10);
    for (const auto& [field, value] : settings) {
        out << ' ' << std::quoted(field);
        std::visit([&](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, bool>) out << " b " << v;
            else if constexpr (std::is_same_v<T, lua_Integer>) out << " i " << v;
            else if constexpr (std::is_same_v<T, lua_Number>) out << " n " << v;
            else out << " s " << std::quoted(v);
        }, value);
    }
    auto text = std::move(out).str();
    if (text.size() > kSettingsLength) return std::nullopt;
    return text;
}

void push_settings(lua_State* L, const Settings& settings) {
    lua_createtable(L, 0, static_cast<int>(settings.size()));
    for (const auto& [field, value] : settings) {
        push_value(L, value);
        lua_setfield(L, -2, field.c_str());
    }
}

} // namespace hailstone::ui::lua::managed_frame
