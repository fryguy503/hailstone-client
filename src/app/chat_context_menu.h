#pragma once

#include <array>

#include "app/lua_ui.h"

namespace hailstone::app {

// The logical tab slot is one-based. Shortcuts offers the manager followed by the character's short or full menu.
// The one-argument hs.ChatMenu and packs with no manager retain the original full menu.
enum class ChatMenuStyle { Full, Shortcuts };
std::vector<UiHost::MenuRow> chat_context_rows(int tab, ChatMenuStyle style = ChatMenuStyle::Full);

// Hailstone: the size, in pixels at UI scale 1, a chat window's tab strip draws its tab and window names at (the UI
// font's face). The window's own (chat.tabFont.<slot> in the Lua UI's layout settings, kept with the pack's layout),
// kChatTabFontMin to kChatTabFontMax, else 13, UI font 3's, the strip's size before it could be chosen. One for the
// whole strip, so it is the window's (the frame's slot), not a tab's. The menu offers kChatTabFontSizes.
inline constexpr int kChatTabFontDefault = 13, kChatTabFontMin = 10, kChatTabFontMax = 30;
inline constexpr std::array<int, 12> kChatTabFontSizes = {10, 12, 13, 14, 16, 18, 20, 22, 24, 26, 28, 30};
int chat_tab_font(const UiHost& host, int slot);
void set_chat_tab_font(UiHost& host, int slot, int px);

} // namespace hailstone::app
