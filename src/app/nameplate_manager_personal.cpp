#include "app/nameplate_manager_personal.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>

#include <imgui.h>

#include "app/lua_ui.h"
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

void draw_nameplate_personal(const UiHost& host) {
    if (!host.conn || !host.nameplate_settings.enabled()) return;
    const auto& layout = host.nameplate_settings.settings();
    if (!layout.boolean("personal_bar")) return;
    const float width = static_cast<float>(layout.number("personal_width"));
    const float height = static_cast<float>(layout.number("personal_height"));
    auto flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;
    if (layout.boolean("personal_locked")) flags |= ImGuiWindowFlags_NoMove;
    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, 4096});
    if (ImGui::Begin("Personal Resources", nullptr, flags)) {
        const auto& connection = *host.conn;
        const auto hp = connection.own_hp();
        const auto& status = connection.player_status();
        bar("HP", hp.cur, hp.max, height, static_cast<std::uint32_t>(layout.number("group_color")));
        if (layout.boolean("personal_mana"))
            bar("Mana", status.mana, status.max_mana, 0, static_cast<std::uint32_t>(layout.number("mana_color")));
        if (layout.boolean("personal_endurance"))
            bar("Endurance", status.endurance, status.max_endurance, 0, static_cast<std::uint32_t>(layout.number("endurance_color")));
        const auto& cast = connection.spell_state().casting;
        if (cast.casting()) {
            if (const auto* spell = connection.spell_table().get(cast.spell)) {
                ImGui::TextUnformatted("Casting");
                ImGui::SameLine();
                ImGui::TextUnformatted(spell->name.c_str());
            }
        }
    }
    ImGui::End();
}

} // namespace hailstone::app
