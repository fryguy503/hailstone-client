// Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT. See THIRD_PARTY.md.
#pragma once

#include "game/pings.h"
#include <imgui.h>

namespace hailstone::app::ping_art {

ImU32 tone(game::pings::Kind kind);
void icon(ImDrawList *draw, game::pings::Kind kind, ImVec2 center, float size);
void wheel(ImDrawList *draw, ImVec2 center, float radius, int hovered, const char *caption);
void marker(ImDrawList *draw, ImVec2 tip, game::pings::Kind kind, float scale, bool last_known);

} // namespace hailstone::app::ping_art
