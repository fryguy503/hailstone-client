#pragma once

#include <cstdint>
#include <string_view>
#include <variant>

struct lua_State;

namespace hailstone::ui { class UiIni; }

namespace hailstone::app {

struct UiHost;

struct ChatBubbleOptions {
    enum class Preset { Classic, Color, Contrast, Custom };
    enum class ColorMode { Neutral, Channel, Class };
    enum class LongMode { Expand, Wrap, Clip };
    enum class Stack { Replace, Stack };
    enum class Overlap { Shift, Hide };

    bool enabled = false;
    bool channel_say = true, channel_group = false, channel_guild = false, channel_raid = false;
    bool channel_shout = false, channel_tell = false, channel_emote = false, channel_ooc = false;
    bool own = true, players = true, npcs = false, pets = false;

    Preset preset = Preset::Classic;
    int size = 14, width = 234, opacity = 90;
    ColorMode color_mode = ColorMode::Neutral;
    std::uint32_t background = 0x10141a, text_color = 0xf3f7fd, border = 0xb6c4d5;
    bool show_name = true, show_badge = false, tail = true;

    LongMode long_mode = LongMode::Expand;
    int lines = 4, offset = 0, duration = 5; // duration in seconds
    float fade = 0.4f; // seconds after the full-opacity duration
    Stack stack = Stack::Replace;

    int distance = 65, limit = 4;
    Overlap overlap = Overlap::Shift;
    bool los = true, combat = false;

    bool operator==(const ChatBubbleOptions&) const = default;
};

// The character UI.ini owns the data. Renderers read the live value without going through Lua or the file.
class ChatBubbleSettings {
public:
    static constexpr std::string_view kIniSection = "ChatBubbles";
    using Value = std::variant<bool, int, float, std::string_view>;

    void load(ui::UiIni& ini);
    void detach();
    const ChatBubbleOptions& options() const { return options_; }
    std::uint64_t revision() const { return revision_; }
    // True for a valid edit even when the value did not change.
    bool set(std::string_view key, Value value);

private:
    ui::UiIni* ini_ = nullptr;
    ChatBubbleOptions options_;
    std::uint64_t revision_ = 1;
};

void register_chat_bubble_api(lua_State* L, UiHost& host);

} // namespace hailstone::app
