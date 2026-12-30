#include "app/nameplate_manager_personal.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>

#include <imgui.h>

#include "app/lua_ui.h"
#include "app/nameplate_manager_observation.h"
#include "core/ui_revision.h"
#include "net/game_connection.h"

namespace hailstone::app {
namespace {

void bar(const char* label, std::int64_t current, std::int64_t maximum, float height, std::uint32_t color) {
    if (maximum <= 0) return;
    const auto fraction = std::clamp(static_cast<float>(current) / static_cast<float>(maximum), 0.0f, 1.0f);
    std::array<char, 96> text{};
    std::snprintf(text.data(), text.size(), "%s  %lld / %lld", label,
                  static_cast<long long>(current), static_cast<long long>(maximum));
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
        ImVec4{static_cast<float>((color >> 16) & 255) / 255,
               static_cast<float>((color >> 8) & 255) / 255,
               static_cast<float>(color & 255) / 255, 1});
    ImGui::ProgressBar(fraction, {-1, height}, text.data());
    ImGui::PopStyleColor();
}

} // namespace

void draw_nameplate_personal(const UiHost& host, PersonalFade& state, bool draw_hud, bool visible,
                             std::chrono::steady_clock::time_point paint_at) {
    // A reused image is still visible. There is no ImGui frame to draw into.
    if (visible && !draw_hud) return;
    const auto& layout = host.nameplate_settings.settings();
    if (!visible || !host.conn || !host.nameplate_settings.enabled() || !layout.boolean("personal_bar")) {
        state = {};
        return;
    }
    const auto& connection = *host.conn;
    const auto hp = connection.own_hp();
    const auto& status = connection.player_status();
    const auto& cast = connection.spell_state().casting;
    const auto input = nameplates::observe_fade(host, connection);
    bool check_hover = false;
    if (input.settings) {
        const nameplates::FadeSettings settings(*input.settings, connection.in_combat() || input.auto_attack,
                                                input.target, input.pet);
        check_hover = settings.hover;
        nameplates::FadeContent content;
        content.hp = static_cast<double>(hp.cur);
        if (layout.boolean("personal_mana")) content.mana = status.mana;
        if (layout.boolean("personal_endurance")) content.endurance = status.endurance;
        if (cast.casting()) content.cast = cast.spell;
        using Milliseconds = std::chrono::duration<double, std::milli>;
        const auto now = Milliseconds(paint_at.time_since_epoch()).count();
        const float alpha = state.fade.step(settings, now, state.hovered, content);
        // A static hold only needs a paint at its deadline. An animation needs the next HUD paint.
        if (state.fade.from != state.fade.to && now < state.fade.since + settings.duration) {
            core::ui_revision::request_refresh_by(paint_at);
        } else if (!state.fade.held && state.fade.to != settings.opacity) {
            const auto delay = std::chrono::ceil<std::chrono::steady_clock::duration>(Milliseconds(state.fade.until - now));
            core::ui_revision::request_refresh_by(paint_at + delay);
        }
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.001f, alpha * ImGui::GetStyle().Alpha));
    } else state = {};
    const float width = static_cast<float>(layout.number("personal_width"));
    const float height = static_cast<float>(layout.number("personal_height"));
    auto flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;
    if (layout.boolean("personal_locked")) flags |= ImGuiWindowFlags_NoMove;
    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, 4096});
    if (ImGui::Begin("Personal Resources", nullptr, flags)) {
        bar("HP", hp.cur, hp.max, height, static_cast<std::uint32_t>(layout.number("group_color")));
        if (layout.boolean("personal_mana"))
            bar("Mana", status.mana, status.max_mana, 0, static_cast<std::uint32_t>(layout.number("mana_color")));
        if (layout.boolean("personal_endurance"))
            bar("Endurance", status.endurance, status.max_endurance, 0, static_cast<std::uint32_t>(layout.number("endurance_color")));
        if (cast.casting()) {
            if (const auto* spell = connection.spell_table().get(cast.spell)) {
                ImGui::TextUnformatted("Casting");
                ImGui::SameLine();
                ImGui::TextUnformatted(spell->name.c_str());
            }
        }
    }
    if (input.settings) {
        const bool hovered = check_hover && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        if (hovered != state.hovered) core::ui_revision::request_refresh_by(paint_at);
        state.hovered = hovered;
        ImGui::PopStyleVar();
    }
    ImGui::End();
}

} // namespace hailstone::app
