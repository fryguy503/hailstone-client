#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "core/ui_revision.h"
#include "ui/lua/paint_tracking.h"

struct ImGuiWindow;

// A cached HUD's Lua windows drawn only when what they show may have changed (docs/dev-ui.md "UI refresh rate").
// A window's live draw records what it read (ui/lua/paint_tracking.h) and which ImGui windows it began. On a later
// HUD refresh with nothing it read changed, its Lua does not run: its ImGui windows are begun again with ImGui's
// skip-refresh policy (ImGuiWindowRefreshFlags_TryToAvoidRefresh), which keeps their draw lists, children, layout and
// scroll as they were last drawn, and still takes part in hovering, focus and z-order.
namespace hailstone::ui::lua {

using PaintClock = std::chrono::steady_clock;

// The core::ui_revision counters, and the window's script folder's own (its callbacks run outside a draw).
struct PaintRevisions {
    std::array<std::uint64_t, std::size(core::ui_revision::kGameAreas)> game{}; // in kGameAreas' order
    std::uint64_t motion = 0, ui = 0, script = 0;
    std::uint64_t spawn_motion = 0; // Source::SpawnMotion (paint::kSpawnMotion)
    bool operator==(const PaintRevisions&) const = default;
};

// A window that may be kept still draws at least this often: what it read but no classification caught (a Lua
// table another window changes, a value that changes with the clock and was not marked) is never older than this
// plus its share of kReplayAgeSpread. Each window has its own limit (replay_age_for, PaintRecord::max_age): the
// windows a repaint drew together (after a click, a command) reach theirs on different refreshes, not all on one,
// which would draw nearly the whole HUD in one frame once a second. 3 to 5 s: a read that changes with the clock asks
// for its own redraw (paint::note_redraw_in), so this only bounds what no classification catches.
inline constexpr std::chrono::milliseconds kMaxReplayAge{3000};
inline constexpr std::chrono::milliseconds kReplayAgeSpread{2000};
// kMaxReplayAge plus 0 .. kReplayAgeSpread by the window's name: the same on every run and every platform.
std::chrono::milliseconds replay_age_for(std::string_view name);

// The font atlas's texture and packing: a kept draw list's glyph coordinates hold only while it is the same.
struct AtlasSignature {
    const ImTextureData* texture = nullptr;
    int texture_unique_id = 0, width = 0, height = 0, discarded_rects = 0, discarded_bakes = 0;
    bool operator==(const AtlasSignature&) const = default;
};
AtlasSignature atlas_signature();

struct PaintRecord {
    paint::Classes classes = paint::kVolatile; // what the last live draw read
    std::string volatile_call;                 // the first call that made it Volatile (Recording::first_volatile)
    bool recorded = false;                     // classes and revisions are from a live draw with the cache on
    bool captured = false;                     // its ImGui windows can be kept as drawn
    PaintRevisions revisions;                  // as the last live draw began
    PaintClock::time_point drawn{};
    std::chrono::milliseconds max_age = kMaxReplayAge; // the window's own (replay_age_for)
    PaintClock::time_point redraw_at = PaintClock::time_point::max(); // a read asked to draw again then
    std::uint64_t texture_removals = 0;
    AtlasSignature atlas;
    int font_frame = 0; // the atlas builder's frame of the live draw (keep_font_bakes)
    float display_w = 0.0f, display_h = 0.0f;
    struct Root {
        ImGuiID id = 0;
        std::string name;
        ImGuiWindowFlags flags = 0;
        bool profile_marker = false; // the pack's layout-profile marker was set (lua_imgui.cpp Begin)
    };
    std::vector<Root> roots;
};

// What the window's inputs say, without ImGui: true when it must draw (never recorded, volatile, a revision it reads
// moved, or kMaxReplayAge passed). Keep: while other windows draw, which a frame-stamped one (paint::kFrame) or one
// with nothing captured cannot do. WholeHud: on a refresh the whole HUD skips; a window's own age does not count
// there (with the windows' ages spread, one would come due on nearly every refresh), as the HUD repaints at least once
// a second anyway (app/hud_refresh.h kMaxHudIdle) and that repaint draws every window past its age.
enum class PaintScope { Keep, WholeHud };
bool paint_inputs_changed(const PaintRecord& record, const PaintRevisions& now, PaintClock::time_point t,
                          PaintScope scope = PaintScope::Keep);
// paint_inputs_changed's first reason (None: it need not draw), for /debug_hudstats: what wakes a routine refresh.
enum class PaintChange : std::uint8_t {
    None, NotRecorded, Volatile, NotCaptured, Ui, Script, Other, Chat, Animation, Vitals, SpawnHp, Motion, SpawnMotion,
    Timed, Age
};
PaintChange paint_change(const PaintRecord& record, const PaintRevisions& now, PaintClock::time_point t,
                         PaintScope scope = PaintScope::Keep);
const char* paint_change_name(PaintChange change);

// Around a live draw: where the frame's window count stood, then what it began. The record is captured only for a
// draw that ran to its end with no volatile read.
int begin_live_draw();
void end_live_draw(PaintRecord& record, int first_order, const paint::Recording& recording, bool ok,
                   const PaintRevisions& before, PaintClock::time_point now);

// The root windows hovered, holding the active item and focused, as LuaUi saw them on its last repaint: the window
// the mouse left must draw its hover away, and focus moving draws both windows again.
struct Interaction {
    ImGuiID hovered = 0, active = 0, focused = 0;
    bool operator==(const Interaction&) const = default;
};
Interaction current_interaction();

// A window and its visible children can keep their draw lists only while they use the current atlas page.
bool draw_lists_keepable(const ImGuiWindow& window, const ImTextureData* atlas, bool textures_removed = false);

// Whether ImGui still has the windows as captured, none is hovered, held, moved or holds the navigation cursor, nor
// was hovered or held on the last repaint, nor gained or lost focus since (`last`), the display and font atlas are the
// same and every texture they draw is alive.
bool can_replay(const PaintRecord& record, std::uint64_t texture_removals, const Interaction& last = {});
// False when ImGui refreshed one of them after all (can_replay mirrors its rules): the window then draws live, its
// ImGui windows begun again (appended to) by its own draw.
bool replay(const PaintRecord& record);
// The atlas may drop a font size not used for two frames (ImFontAtlasTextureMakeSpace); a kept window's glyphs are
// in use, so every bake used since `font_frame` is marked used now.
void keep_font_bakes(int font_frame);

// After the frame's Render: the ImGui windows begun outside the Lua windows' range [first, last) (a C++ window, a
// plugin's, a script's), each drawn or kept as drawn (ImGui's skip-refresh), into `out` (its storage reused). True
// when something new was drawn: such a window drawn, or anything on ImGui's foreground or background list.
struct HudOtherWindow {
    ImGuiID id = 0;
    bool kept = false;
};
bool other_hud_windows(int first_order, int last_order, std::vector<HudOtherWindow>& out);
bool foreign_windows_drawn(int first_order, int last_order);

// The ImGuiStorage key lua_imgui.cpp's Begin sets for the layout profiles' snapshot (snapshot_pack_window_rects).
ImGuiID layout_profile_marker();

} // namespace hailstone::ui::lua
