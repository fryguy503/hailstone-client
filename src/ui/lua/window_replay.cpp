#include "ui/lua/window_replay.h"

#include <algorithm>
#include <cstring>

#include <imgui_internal.h>

#include "ui/texture_ids.h"

namespace hailstone::ui::lua {
namespace {

constexpr ImGuiWindowFlags kTransientWindow =
    ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_Modal | ImGuiWindowFlags_ChildMenu;

bool root_of(const ImGuiWindow* w, const ImGuiWindow* root) {
    return w && w->RootWindow == root;
}

// The draw lists the window keeps when skipped: its own and its visible children's (SetWindowActiveForSkipRefresh).
bool lists_keepable(const ImGuiWindow& w, const ImTextureData* atlas, bool textures_removed, int depth = 0) {
    if (depth > 64) return false;
    for (const ImDrawCmd& cmd : w.DrawListInst.CmdBuffer) {
        if (cmd.UserCallback) return false; // its data may be gone
        if (cmd.ElemCount == 0) continue;
        // Atlas growth during a live draw leaves earlier commands on the old page, even when the record captured
        // the new atlas. That page can be destroyed on a later frame. Compare pointers without reading the old page.
        if (cmd.TexRef._TexData ? cmd.TexRef._TexData != atlas : textures_removed) return false;
    }
    for (const ImGuiWindow* child : w.DC.ChildWindows)
        if (child && !child->Hidden && !lists_keepable(*child, atlas, textures_removed, depth + 1)) return false;
    return true;
}

} // namespace

AtlasSignature atlas_signature() {
    AtlasSignature s;
    if (!ImGui::GetCurrentContext()) return s;
    const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (!atlas) return s;
    s.texture = atlas->TexData;
    if (atlas->TexData) {
        s.texture_unique_id = atlas->TexData->UniqueID;
        s.width = atlas->TexData->Width;
        s.height = atlas->TexData->Height;
    }
    if (atlas->Builder) {
        s.discarded_rects = atlas->Builder->RectsDiscardedCount;
        s.discarded_bakes = atlas->Builder->BakedDiscardedCount;
    }
    return s;
}

PaintChange paint_change(const PaintRecord& record, const PaintRevisions& now, PaintClock::time_point t,
                         PaintScope scope) {
    if (!record.recorded) return PaintChange::NotRecorded;
    if (record.classes & (paint::kVolatile | paint::kEffect)) return PaintChange::Volatile;
    if (scope == PaintScope::Keep && (!record.captured || (record.classes & paint::kFrame))) return PaintChange::NotCaptured;
    if (record.revisions.ui != now.ui) return PaintChange::Ui;
    if (record.revisions.script != now.script) return PaintChange::Script;
    if (record.classes & (paint::kGame | paint::kMotion)) {
        // The areas it read (kAreaDefault for a record made before any were named); the animation area none.
        paint::Classes areas = record.classes & paint::kAreaMask;
        if (!areas) areas = paint::kAreaDefault;
        static constexpr paint::Classes kBits[] = {paint::kAreaOther, paint::kAreaChat, 0, paint::kAreaVitals,
                                                   paint::kAreaSpawnHp}; // kGameAreas' order
        static constexpr PaintChange kChanges[] = {PaintChange::Other, PaintChange::Chat, PaintChange::Animation,
                                                   PaintChange::Vitals, PaintChange::SpawnHp};
        static_assert(std::size(kBits) == std::size(core::ui_revision::kGameAreas));
        for (std::size_t i = 0; i < std::size(kBits); ++i)
            if ((areas & kBits[i]) && record.revisions.game[i] != now.game[i]) return kChanges[i];
    }
    if ((record.classes & paint::kMotion) && record.revisions.motion != now.motion) return PaintChange::Motion;
    if ((record.classes & paint::kSpawnMotion) && record.revisions.spawn_motion != now.spawn_motion)
        return PaintChange::SpawnMotion;
    if (t >= record.redraw_at) return PaintChange::Timed; // a countdown's next second, a blink (paint::note_redraw_in)
    // (The whole HUD's once-a-second repaint covers the windows' ages: PaintScope.)
    if (scope == PaintScope::Keep && t - record.drawn >= record.max_age) return PaintChange::Age;
    return PaintChange::None;
}

bool paint_inputs_changed(const PaintRecord& record, const PaintRevisions& now, PaintClock::time_point t,
                          PaintScope scope) {
    return paint_change(record, now, t, scope) != PaintChange::None;
}

const char* paint_change_name(PaintChange change) {
    switch (change) {
    case PaintChange::None: return "nothing";
    case PaintChange::NotRecorded: return "not drawn yet";
    case PaintChange::Volatile: return "drawn every refresh";
    case PaintChange::NotCaptured: return "not captured";
    case PaintChange::Ui: return "the Ui revision";
    case PaintChange::Script: return "its folder's callbacks";
    case PaintChange::Other: return "game: other";
    case PaintChange::Chat: return "game: chat";
    case PaintChange::Animation: return "game: animation";
    case PaintChange::Vitals: return "game: vitals";
    case PaintChange::SpawnHp: return "game: spawn hp";
    case PaintChange::Motion: return "motion";
    case PaintChange::SpawnMotion: return "a spawn's motion";
    case PaintChange::Timed: return "a timed redraw";
    case PaintChange::Age: return "its age";
    }
    return "?";
}

std::chrono::milliseconds replay_age_for(std::string_view name) {
    std::uint32_t h = 2166136261u; // FNV-1a: no std::hash, which differs between standard libraries
    for (const char c : name) {
        h ^= static_cast<std::uint8_t>(c);
        h *= 16777619u;
    }
    return kMaxReplayAge + std::chrono::milliseconds(h % static_cast<std::uint32_t>(kReplayAgeSpread.count() + 1));
}

int begin_live_draw() {
    const int first = ImGui::GetCurrentContext() ? GImGui->WindowsActiveCount : 0;
    paint::set_begin_floor(first);
    return first;
}

void end_live_draw(PaintRecord& record, int first_order, const paint::Recording& recording, bool ok,
                   const PaintRevisions& before, PaintClock::time_point now) {
    paint::set_begin_floor(-1);
    const paint::Classes classes = recording.classes();
    record.classes = classes;
    record.volatile_call = recording.first_volatile();
    record.redraw_at = recording.redraw_at();
    record.revisions = before;
    record.drawn = now;
    record.recorded = ok;
    record.captured = false;
    record.roots.clear();
    if (!ok || (classes & (paint::kVolatile | paint::kEffect | paint::kFrame)) || !ImGui::GetCurrentContext()) return;
    ImGuiContext& g = *GImGui;
    const int last = g.WindowsActiveCount;
    const ImGuiID marker = layout_profile_marker();
    auto in_range = [&](const ImGuiWindow* w) {
        return w->LastFrameActive == g.FrameCount && w->BeginOrderWithinContext >= first_order &&
               w->BeginOrderWithinContext < last;
    };
    for (const ImGuiWindow* w : g.Windows) {
        if (!in_range(w)) continue;
        // A popup, menu or tooltip is up only while something is open or hovered; a window not yet measured or
        // laid out (hidden this frame) would come back empty from a skipped refresh.
        if ((w->Flags & kTransientWindow) || w->Hidden || w->IsFallbackWindow) return;
        if (w->Flags & ImGuiWindowFlags_ChildWindow) continue;
        record.roots.push_back({w->ID, w->Name, w->Flags, w->StateStorage.GetInt(marker, -1) == g.FrameCount});
    }
    for (const ImGuiWindow* w : g.Windows) {
        if (!in_range(w) || !(w->Flags & ImGuiWindowFlags_ChildWindow)) continue;
        const bool own = std::ranges::any_of(record.roots, [&](const PaintRecord::Root& r) {
            return w->RootWindow && w->RootWindow->ID == r.id;
        });
        if (!own) { // a child of a window someone else began
            record.roots.clear();
            return;
        }
    }
    record.texture_removals = texture_id_removals();
    record.atlas = atlas_signature();
    record.font_frame = g.IO.Fonts && g.IO.Fonts->Builder ? g.IO.Fonts->Builder->FrameCount : 0;
    record.display_w = g.IO.DisplaySize.x;
    record.display_h = g.IO.DisplaySize.y;
    record.captured = true;
}

Interaction current_interaction() {
    if (!ImGui::GetCurrentContext()) return {};
    const ImGuiContext& g = *GImGui;
    auto root = [](const ImGuiWindow* w) { return w && w->RootWindow ? w->RootWindow->ID : ImGuiID{0}; };
    return {root(g.HoveredWindow), root(g.ActiveIdWindow), root(g.NavWindow)};
}

bool draw_lists_keepable(const ImGuiWindow& window, const ImTextureData* atlas, bool textures_removed) {
    return lists_keepable(window, atlas, textures_removed);
}

bool can_replay(const PaintRecord& record, std::uint64_t texture_removals, const Interaction& last) {
    if (!record.captured || !ImGui::GetCurrentContext()) return false;
    ImGuiContext& g = *GImGui;
    const Interaction now = current_interaction();
    if (record.display_w != g.IO.DisplaySize.x || record.display_h != g.IO.DisplaySize.y) return false;
    if (!(record.atlas == atlas_signature())) return false;
    const bool textures_removed = texture_removals != record.texture_removals;
    for (const PaintRecord::Root& root : record.roots) {
        const ImGuiWindow* w = ImGui::FindWindowByID(root.id);
        if (!w || std::strcmp(w->Name, root.name.c_str()) != 0) return false;
        // ImGui keeps a window only if it was up, laid out and visible on the last frame (UpdateWindowSkipRefresh);
        // one begun already this frame, or more than once on the last, has another's content in its list.
        if (w->LastFrameActive != g.FrameCount - 1 || !w->WasActive || w->Hidden || w->HiddenFramesCannotSkipItems > 0)
            return false;
        if (w->BeginCountPreviousFrame != 1) return false;
        if (root_of(g.HoveredWindow, w) || root_of(g.ActiveIdWindow, w) || root_of(g.MovingWindow, w)) return false;
        if (g.NavCursorVisible && root_of(g.NavWindow, w)) return false;
        // The window the mouse left or let go of; focus moved to or from it.
        if (root.id == last.hovered || root.id == last.active) return false;
        if (now.focused != last.focused && (root.id == now.focused || root.id == last.focused)) return false;
        if (!draw_lists_keepable(*w, record.atlas.texture, textures_removed)) return false;
    }
    return true;
}

bool replay(const PaintRecord& record) {
    ImGuiContext& g = *GImGui;
    const ImGuiID marker = layout_profile_marker();
    bool kept = true;
    for (const PaintRecord::Root& root : record.roots) {
        ImGui::SetNextWindowRefreshPolicy(ImGuiWindowRefreshFlags_TryToAvoidRefresh);
        ImGui::Begin(root.name.c_str(), nullptr, root.flags);
        ImGuiWindow* w = ImGui::GetCurrentWindow();
        kept = kept && w->SkipRefresh;
        if (root.profile_marker) w->StateStorage.SetInt(marker, g.FrameCount);
        ImGui::End();
    }
    return kept;
}

void keep_font_bakes(int font_frame) {
    if (!ImGui::GetCurrentContext()) return;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (!atlas || !atlas->Builder) return;
    ImFontAtlasBuilder& builder = *atlas->Builder;
    for (int i = 0; i < builder.BakedPool.Size; ++i) {
        ImFontBaked& baked = builder.BakedPool[i];
        if (!baked.WantDestroy && baked.LastUsedFrame >= font_frame) baked.LastUsedFrame = builder.FrameCount;
    }
}

bool other_hud_windows(int first_order, int last_order, std::vector<HudOtherWindow>& out) {
    out.clear();
    if (!ImGui::GetCurrentContext()) return false;
    ImGuiContext& g = *GImGui;
    bool drawn = false;
    for (const ImGuiWindow* w : g.Windows) {
        // (A window hidden for its first frame while ImGui measures it shows on the next. One kept as drawn, ImGui's
        // skip-refresh, shows nothing new: a plugin keeping its windows asks for the repaint it needs itself,
        // PluginHostApi::request_ui_refresh.)
        if (w->LastFrameActive != g.FrameCount || w->IsFallbackWindow) continue;
        if (w->Flags & ImGuiWindowFlags_ChildWindow) continue; // drawn with its root
        if (w->BeginOrderWithinContext >= first_order && w->BeginOrderWithinContext < last_order) continue;
        out.push_back({w->ID, w->SkipRefresh});
        drawn = drawn || !w->SkipRefresh;
    }
    for (const ImDrawList* list : {ImGui::GetForegroundDrawList(), ImGui::GetBackgroundDrawList()})
        if (list && !list->VtxBuffer.empty()) drawn = true;
    return drawn;
}

bool foreign_windows_drawn(int first_order, int last_order) {
    std::vector<HudOtherWindow> windows;
    return other_hud_windows(first_order, last_order, windows);
}

} // namespace hailstone::ui::lua
