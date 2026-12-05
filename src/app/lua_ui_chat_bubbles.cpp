#include "app/chat_bubbles_settings.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <tuple>

#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_record.h"
#include "core/float_chars.h"
#include "core/ui_revision.h"
#include "plugin/lua_keep.h"
#include "ui/ui_ini.h"

namespace hailstone::app {
namespace {

using Options = ChatBubbleOptions;
using namespace std::literals::string_view_literals;

template <typename T> struct Field {
    const char* name;
    T Options::*member;
    bool appearance = false;
};

struct Range {
    const char* name;
    int Options::*member;
    int min;
    int max;
    bool appearance = false;
};

template <typename T, std::size_t Size> struct Choices {
    const char* name;
    T Options::*member;
    std::array<std::string_view, Size> values;
    bool appearance = false;
};

constexpr Field<bool> kFlags[]{
    {"enabled", &Options::enabled},
    {"channelSay", &Options::channel_say}, {"channelGroup", &Options::channel_group},
    {"channelGuild", &Options::channel_guild}, {"channelRaid", &Options::channel_raid},
    {"channelShout", &Options::channel_shout}, {"channelTell", &Options::channel_tell},
    {"channelEmote", &Options::channel_emote}, {"channelOOC", &Options::channel_ooc},
    {"own", &Options::own}, {"players", &Options::players}, {"npcs", &Options::npcs}, {"pets", &Options::pets},
    {"showName", &Options::show_name}, {"showBadge", &Options::show_badge}, {"tail", &Options::tail, true},
    {"los", &Options::los}, {"combat", &Options::combat},
};
constexpr Range kRanges[]{
    {"size", &Options::size, 12, 22, true}, {"width", &Options::width, 150, 330, true},
    {"opacity", &Options::opacity, 45, 100, true}, {"lines", &Options::lines, 2, 6},
    {"offset", &Options::offset, -14, 32}, {"duration", &Options::duration, 2, 12},
    {"distance", &Options::distance, 15, 160}, {"limit", &Options::limit, 1, 10},
};
constexpr Field<std::uint32_t> kColors[]{
    {"background", &Options::background, true}, {"textColor", &Options::text_color, true},
    {"border", &Options::border, true},
};
constexpr auto kChoices = std::tuple{
    Choices{"preset", &Options::preset, std::array{"classic"sv, "color"sv, "contrast"sv, "custom"sv}},
    Choices{"colorMode", &Options::color_mode, std::array{"neutral"sv, "channel"sv, "class"sv}, true},
    Choices{"longMode", &Options::long_mode, std::array{"expand"sv, "wrap"sv, "clip"sv}},
    Choices{"stack", &Options::stack, std::array{"replace"sv, "stack"sv}},
    Choices{"overlap", &Options::overlap, std::array{"shift"sv, "hide"sv}},
};
constexpr Field<float> kFade{"fade", &Options::fade};
constexpr int kMaxRgb = 0xffffff;
constexpr float kMaxFade = 1.5f;

template <typename Fn> void for_choices(Fn fn) {
    std::apply([&](const auto&... field) { (fn(field), ...); }, kChoices);
}

template <typename T, std::size_t Size>
std::optional<T> choice(const Choices<T, Size>& field, std::string_view value) {
    const auto it = std::find(field.values.begin(), field.values.end(), value);
    if (it == field.values.end()) return std::nullopt;
    return static_cast<T>(it - field.values.begin());
}

std::optional<int> ini_integer(const ui::UiIni& ini, const char* key) {
    const auto text = ini.get_own(ChatBubbleSettings::kIniSection, key);
    if (!text) return std::nullopt;
    int value = 0;
    const char* end = text->data() + text->size();
    const auto result = std::from_chars(text->data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end) return std::nullopt;
    return value;
}

bool valid_fade(float value) { return std::isfinite(value) && value >= 0.0f && value <= kMaxFade; }

void apply_preset(Options& next) {
    if (next.preset == Options::Preset::Custom) return;
    const Options classic;
    if (next.preset == Options::Preset::Color) {
        next.size = 15;
        next.width = 254;
        next.opacity = 84;
        next.color_mode = Options::ColorMode::Channel;
        next.background = 0x141923;
        next.text_color = classic.text_color;
        next.border = 0x9dd8ef;
        next.tail = true;
    } else if (next.preset == Options::Preset::Contrast) {
        next.size = 17;
        next.width = 268;
        next.opacity = 100;
        next.color_mode = Options::ColorMode::Neutral;
        next.background = 0x091119;
        next.text_color = 0xffffff;
        next.border = 0xffdf82;
        next.tail = false;
    } else {
        next.size = classic.size;
        next.width = classic.width;
        next.opacity = classic.opacity;
        next.color_mode = classic.color_mode;
        next.background = classic.background;
        next.text_color = classic.text_color;
        next.border = classic.border;
        next.tail = classic.tail;
    }
}

void save_changes(ui::UiIni& ini, const Options& old, const Options& next) {
    constexpr auto section = ChatBubbleSettings::kIniSection;
    // A manually selected preset may have supplied values that were never written individually. Preserve them
    // when editing an appearance field changes the preset to Custom.
    const bool preserve_appearance = old.preset != next.preset && next.preset == Options::Preset::Custom;
    const auto write = [&](const auto& field) {
        return old.*field.member != next.*field.member || (preserve_appearance && field.appearance);
    };
    for (const auto& field : kFlags)
        if (write(field)) ini.put(section, field.name, next.*field.member ? "1" : "0");
    for (const auto& field : kRanges)
        if (write(field)) ini.put(section, field.name, std::to_string(next.*field.member));
    for (const auto& field : kColors)
        if (write(field)) ini.put(section, field.name, std::to_string(next.*field.member));
    for_choices([&](const auto& field) {
        if (write(field)) ini.put(section, field.name, field.values[static_cast<std::size_t>(next.*field.member)]);
    });
    if (old.fade != next.fade) ini.put(section, kFade.name, std::format("{:.1f}", next.fade));
}

std::optional<ChatBubbleSettings::Value> lua_value(lua_State* L) {
    switch (lua_type(L, 2)) {
    case LUA_TBOOLEAN:
        return lua_toboolean(L, 2) != 0;
    case LUA_TNUMBER: {
        int integer = 0;
        const auto value = lua_tointegerx(L, 2, &integer);
        if (!integer) {
            const auto number = lua_tonumber(L, 2);
            if (!std::isfinite(number) || number < 0 || number > kMaxFade) return std::nullopt;
            return static_cast<float>(number);
        }
        if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) return std::nullopt;
        return static_cast<int>(value);
    }
    case LUA_TSTRING: {
        std::size_t length = 0;
        const char* text = lua_tolstring(L, 2, &length);
        return std::string_view(text, length);
    }
    default:
        return std::nullopt;
    }
}

UiHost& bubble_host(lua_State* L) { return *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }

// revision[, settings] = hs.ChatBubbleSettings(revision[, into]); the caller owns the optional reused record.
// RGB fields are 0xRRGGBB integers. Duration and fade are in seconds. The record is filled only on a revision change.
int ChatBubbleSettingsRead(lua_State* L) {
    const auto& settings = bubble_host(L).chat_bubble_settings;
    const lua_Integer revision = static_cast<lua_Integer>(settings.revision());
    const auto previous = lua_tointeger(L, 1);
    lua_pushinteger(L, revision);
    if (revision == previous) return 1;
    const auto& options = settings.options();
    record::push(L, 2, 35);
    for (const auto& field : kFlags) {
        lua_pushboolean(L, options.*field.member);
        lua_setfield(L, -2, field.name);
    }
    for (const auto& field : kRanges) {
        lua_pushinteger(L, options.*field.member);
        lua_setfield(L, -2, field.name);
    }
    for (const auto& field : kColors) {
        lua_pushinteger(L, options.*field.member);
        lua_setfield(L, -2, field.name);
    }
    for_choices([&](const auto& field) {
        record::text(L, field.name, field.values[static_cast<std::size_t>(options.*field.member)]);
    });
    lua_pushnumber(L, options.fade);
    lua_setfield(L, -2, kFade.name);
    return 2;
}

// ok = hs.ChatSetBubbleSetting(key, value); validate and apply a setting to the active character.
int ChatSetBubbleSetting(lua_State* L) {
    UiHost& host = bubble_host(L);
    bool ok = false;
    if (host.in_game && host.ui_ready && lua_type(L, 1) == LUA_TSTRING) {
        std::size_t length = 0;
        const char* key = lua_tolstring(L, 1, &length);
        if (const auto value = lua_value(L))
            plugin::cxx_guard(L, [&] { ok = host.chat_bubble_settings.set({key, length}, *value); });
    }
    lua_pushboolean(L, ok);
    return 1;
}

} // namespace

void ChatBubbleSettings::load(ui::UiIni& ini) {
    ini_ = &ini;
    Options next;
    // Presets apply first so hand-edited files can set only the preset or intentionally override a single value.
    for_choices([&](const auto& field) {
        if (const auto value = ini.get_own(kIniSection, field.name))
            if (const auto item = choice(field, *value)) next.*field.member = *item;
        if (field.name == "preset"sv) apply_preset(next);
    });
    for (const auto& field : kFlags)
        if (const auto value = ini_integer(ini, field.name); value && (*value == 0 || *value == 1))
            next.*field.member = *value == 1;
    for (const auto& field : kRanges)
        if (const auto value = ini_integer(ini, field.name); value && *value >= field.min && *value <= field.max)
            next.*field.member = *value;
    for (const auto& field : kColors)
        if (const auto value = ini_integer(ini, field.name); value && *value >= 0 && *value <= kMaxRgb)
            next.*field.member = static_cast<std::uint32_t>(*value);
    if (const auto text = ini.get_own(kIniSection, kFade.name)) {
        float value = 0.0f;
        const char* end = text->data() + text->size();
        const auto result = float_from_chars(text->data(), end, value);
        if (result.ec == std::errc{} && result.ptr == end && valid_fade(value))
            next.fade = std::round(value * 10.0f) / 10.0f;
    }
    options_ = next;
    ++revision_;
    core::ui_revision::bump(core::ui_revision::Source::Ui);
}

void ChatBubbleSettings::detach() {
    ini_ = nullptr;
    options_ = {};
    ++revision_;
    core::ui_revision::bump(core::ui_revision::Source::Ui);
}

bool ChatBubbleSettings::set(std::string_view key, Value value) {
    if (!ini_) return false;
    Options next = options_;
    bool accepted = false;
    bool appearance = false;
    if (const auto* flag = std::get_if<bool>(&value)) {
        for (const auto& field : kFlags) if (key == field.name) {
            next.*field.member = *flag;
            appearance = field.appearance;
            accepted = true;
        }
    }
    if (const auto* number = std::get_if<int>(&value)) {
        for (const auto& field : kRanges) if (key == field.name && *number >= field.min && *number <= field.max) {
            next.*field.member = *number;
            appearance = field.appearance;
            accepted = true;
        }
        for (const auto& field : kColors) if (key == field.name && *number >= 0 && *number <= kMaxRgb) {
            next.*field.member = static_cast<std::uint32_t>(*number);
            appearance = field.appearance;
            accepted = true;
        }
    }
    if (const auto* name = std::get_if<std::string_view>(&value)) {
        for_choices([&](const auto& field) {
            if (key != field.name) return;
            if (const auto item = choice(field, *name)) {
                next.*field.member = *item;
                appearance = field.appearance;
                accepted = true;
            }
        });
        if (accepted && key == "preset") apply_preset(next);
    }
    if (key == kFade.name) {
        if (const auto* fade = std::get_if<float>(&value); fade && valid_fade(*fade)) {
            next.fade = std::round(*fade * 10.0f) / 10.0f;
            accepted = true;
        } else if (const auto* number = std::get_if<int>(&value); number && valid_fade(static_cast<float>(*number))) {
            next.fade = static_cast<float>(*number);
            accepted = true;
        }
    }
    if (!accepted || next == options_) return accepted;
    if (appearance) next.preset = Options::Preset::Custom;
    save_changes(*ini_, options_, next);
    options_ = next;
    ++revision_;
    core::ui_revision::bump(core::ui_revision::Source::Ui);
    return true;
}

void register_chat_bubble_api(lua_State* L, UiHost& host) {
    static const luaL_Reg bindings[] = {{"ChatBubbleSettings", ChatBubbleSettingsRead},
                                       {"ChatSetBubbleSetting", ChatSetBubbleSetting}, {nullptr, nullptr}};
    lua_pushlightuserdata(L, &host);
    luaL_setfuncs(L, bindings, 1);
}

} // namespace hailstone::app
