#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "game/chat_windows.h"

namespace hailstone::app::chat_tabs {

inline constexpr int kMaxSlots = game::kChatWindowSlots;
inline constexpr std::uint32_t kDefaultHighlightColor = 0xff0000;

enum class ClassLabel { Off, Abbreviation, FullName };
enum class ChannelTags { Standard, Full, Short };

struct Formatting {
    bool show_level = false;
    ClassLabel class_label = ClassLabel::Off;
    bool class_color = false;
    bool mentions = false;
    ChannelTags tags = ChannelTags::Standard;
    std::optional<std::uint32_t> stamp_color;

    bool operator==(const Formatting&) const = default;
};

// Groups are visible frames. Tabs keep their identity, filters, and lines independently of those frames.
// Group and tab slots are one-based, with zero denoting absence. Views remain valid until the next mutation.
struct Group {
    int slot = 0;
    std::string_view title;
    std::span<const int> tabs;
    int selected = 0;
    bool main = false;
    bool tells = false;
    bool select = false;
};

struct Tab {
    int slot = 0;
    std::uint32_t serial = 0;
    std::string_view title;
    bool tell = false;
    bool unread = false;
    bool highlight = true;
    std::optional<std::uint32_t> highlight_color;
    std::uint64_t tells_in = 0;
    bool scrollbar = true;
};

Group group(int host);
Tab tab(int slot);
int group_of(int tab);
int active_group();
int active_tab();
void consume_selection(int host);
// Mark changes to a chat setting that is visible to the manager's retained view.
void settings_changed();

int new_window(std::string_view title = {});
int new_tab(int host, std::string_view title = {});
bool select(int host, int tab);
bool close(int tab);
bool close_group(int host);
int detach(int tab);
bool move(int tab, int host);
bool reorder(int tab, int delta);
int combine(int host);
bool combine_into(int source, int destination);
bool rename_group(int host, std::string_view title);
bool rename_tab(int tab, std::string_view title);
bool prompt_rename_group(int host);
bool prompt_rename_tab(int tab);
bool clear(int tab);
bool set_highlight(int tab, bool on);
bool set_color(int tab, std::optional<std::uint32_t> rgb);
bool set_scrollbar(int tab, bool on);
Formatting formatting(int tab);
bool set_formatting(int tab, const Formatting& style);
std::string_view timestamps(int tab);
bool set_timestamps(int tab, std::string_view value);
std::vector<std::string> formatting_preview(int tab);
bool highlight_visible(int tab, double now);
// Seconds from `now` until highlight_visible changes (it blinks every half second for 5 s, then stays lit); none when
// it no longer changes.
std::optional<double> highlight_next_change(int tab, double now);

} // namespace hailstone::app::chat_tabs
