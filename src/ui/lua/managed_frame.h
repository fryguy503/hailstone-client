#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <lua.hpp>

namespace hailstone::ui::lua::managed_frame {

inline constexpr std::string_view kSettingsPrefix = "hud.unitFrames.managed.";
inline constexpr std::size_t kFramesPerOwner = 16;
inline constexpr std::size_t kFramesTotal = 128;

using Value = std::variant<bool, lua_Integer, lua_Number, std::string>;
using Settings = std::map<std::string, Value, std::less<>>;

struct Option {
    std::string key, label, kind;
    Value value = false;
    lua_Integer low = 0, high = 0;
    std::vector<std::string> choices;
};

struct Rect {
    std::array<lua_Number, 4> xywh{};
    std::uint64_t frame = 0; // LuaUi's frame stamp when published (or when its window was last kept)
    std::string window;      // the Lua window that published it
};

struct Descriptor {
    std::string id, owner, key, source, title, kind;
    std::vector<std::string> resources;
    bool follow_presets = true;
    bool open_requested = false;
    bool arrange_requested = false;
    std::vector<Option> options;
    std::optional<Rect> rect;
    // ui.managed_frame_settings' last decode, kept until the settings revision moves (ui/settings_revision.h: a
    // setting written, a character's file or a layout profile loaded), so a window may read it every frame.
    std::optional<Settings> decoded;
    std::uint64_t decoded_revision = 0;
    std::uint64_t registration = 0;
};

std::string key(std::string_view owner, std::string_view id);
std::string_view id_at(lua_State* L, int index);
// Parsing can raise under Lua's memory limit. Keep the output in a box owned by the state.
bool read_descriptor(lua_State* L, int index, Descriptor& out);
void push_descriptor(lua_State* L, const Descriptor& frame);
bool read_settings(lua_State* L, int index, const Descriptor& frame, Settings& out);
Settings decode_settings(std::string_view encoded, const Descriptor& frame);
std::optional<std::string> encode_settings(const Settings& settings);
void push_settings(lua_State* L, const Settings& settings);

} // namespace hailstone::ui::lua::managed_frame
