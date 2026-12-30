#include "app/camp_prompt.h"

#include <algorithm>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "game/inventory.h"
#include "ui/ui_textures.h"

namespace hailstone::app {

bool CampPrompt::request(const game::Inventory& inventory, std::uint32_t kind, bool enabled,
                         const game::BankSnapshot* last_seen, std::uint64_t bank_revision) {
    if (open()) return true;
    if (!enabled) return false;
    items_ = game::temporary_items(inventory, last_seen);
    if (items_.empty()) return false;
    revision_ = inventory.revision();
    bank_revision_ = bank_revision;
    destination_ = {kind, false};
    options_ = false;
    focus_ = true;
    return true;
}

void CampPrompt::mark_window_close() {
    destination_ = {1, true}; // /camp desktop
    options_ = false;
    focus_ = true; // a click held on the old destination cannot accept the new one
}

namespace {

void warning_heading() {
    const ImVec4 gold{1.0f, 0.8f, 0.36f, 1.0f};
    const auto ink = ImGui::GetColorU32(gold);
    const auto at = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFontSize();
    const float x = at.x + h * 0.56f;
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddTriangle({x, at.y}, {at.x, at.y + h}, {at.x + h * 1.12f, at.y + h}, ink, h * 0.08f);
    draw->AddLine({x, at.y + h * 0.34f}, {x, at.y + h * 0.64f}, ink, h * 0.1f);
    draw->AddCircleFilled({x, at.y + h * 0.8f}, h * 0.07f, ink);
    ImGui::Dummy({h * 1.12f, h});
    ImGui::SameLine();
    ImGui::TextColored(gold, "Temporary items");
}

void item_list(const std::vector<game::TemporaryItem>& items, ui::UiTextures* textures, float height) {
    const auto& style = ImGui::GetStyle();
    const float em = ImGui::GetFontSize();
    const float tile = 2.5f * em;
    if (ImGui::BeginChild("##carried", {0, height}, ImGuiChildFlags_Borders)) {
        for (const auto& item : items) {
            if (&item != &items.front()) ImGui::Separator();
            const auto start = ImGui::GetCursorPos();
            const float right = start.x + ImGui::GetContentRegionAvail().x;
            const auto at = ImGui::GetCursorScreenPos();
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(at, {at.x + tile, at.y + tile}, ImGui::GetColorU32(ImGuiCol_FrameBg), 0.3f * em);
            if (textures && ImGui::IsRectVisible({tile, tile})) {
                // Resolve the cell each draw. An atlas can be evicted or rebuilt after device loss.
                if (auto icon = textures->item_icon(item.icon))
                    draw->AddImage(reinterpret_cast<ImTextureID>(icon->id), at, {at.x + tile, at.y + tile},
                                   {icon->u0, icon->v0}, {icon->u1, icon->v1});
            }
            ImGui::Dummy({tile, tile});
            ImGui::SameLine();
            char count[24];
            ImFormatString(count, sizeof(count), "×%u", static_cast<unsigned>(item.quantity));
            const float count_x = right - ImGui::CalcTextSize(count).x;
            ImGui::BeginGroup();
            ImGui::PushTextWrapPos(count_x - style.ItemSpacing.x);
            ImGui::TextUnformatted(item.name.c_str());
            ImGui::TextDisabled("%s", item.location.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndGroup();
            draw->AddText({at.x + count_x - start.x, at.y + (tile - em) * 0.5f}, ImGui::GetColorU32(ImGuiCol_Text), count);
        }
    }
    ImGui::EndChild();
}

} // namespace

std::optional<CampPrompt::Destination> CampPrompt::draw(const game::Inventory& inventory, ui::UiTextures* textures,
                                                       bool& enabled, const game::BankSnapshot* last_seen,
                                                       std::uint64_t bank_revision) {
    if (!open()) return {};
    if (revision_ != inventory.revision() || bank_revision_ != bank_revision) {
        revision_ = inventory.revision();
        bank_revision_ = bank_revision;
        auto current = game::temporary_items(inventory, last_seen);
        if (current != items_) {
            items_ = std::move(current);
            if (items_.empty()) return {};
            focus_ = true; // never accept a click meant for a different list
        }
    }

    const auto* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    const auto& style = ImGui::GetStyle();
    ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({std::min(29.0f * em, vp->WorkSize.x), 0});
    ImGui::SetNextWindowSizeConstraints({0, 0}, vp->WorkSize);
    ImGui::SetNextWindowBgAlpha(0.95f);
    if (focus_) ImGui::SetNextWindowFocus();
    bool visible = true;
    std::optional<Destination> answer;
    const char* title = options_ ? "Options###camp_warning"
                      : destination_.window_close ? "Camp to desktop###camp_warning" : "Camp out###camp_warning";
    if (ImGui::Begin(title, &visible, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize |
                                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        const auto cancel = ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
        const bool back = !visible || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(cancel, false);
        const bool focus = std::exchange(focus_, false) || ImGui::IsWindowAppearing();
        if (options_) {
            if (focus) ImGui::SetKeyboardFocusHere();
            ImGui::Checkbox("Temporary item warning", &enabled);
            ImGui::TextWrapped("Ask before camping if you have temporary items in your inventory or bank.");
            ImGui::Separator();
            if (ImGui::Button("Done") || back) {
                options_ = false;
                focus_ = true;
            }
        } else {
            warning_heading();
            ImGui::TextWrapped("These items may disappear while you’re offline.");
            const float rows = static_cast<float>(std::min<std::size_t>(items_.size(), 5));
            const float height = rows * (2.5f * em + 2 * style.ItemSpacing.y + 1) + 2 * style.WindowPadding.y;
            item_list(items_, textures, std::min(height, std::max(3 * em, vp->WorkSize.y - 14 * em)));
            bool skip = !enabled;
            if (ImGui::Checkbox("Don’t warn again for this character", &skip)) enabled = !skip;
            ImGui::Separator();
            if (ImGui::Button("Options")) {
                options_ = true;
                focus_ = true;
            }
            const float w = ImGui::CalcTextSize("Camp anyway").x + 2 * style.FramePadding.x + em;
            const float x = ImGui::GetWindowWidth() - style.WindowPadding.x - 2 * w - style.ItemSpacing.x;
            if (x > ImGui::CalcTextSize("Options").x + 2 * style.FramePadding.x + style.WindowPadding.x + style.ItemSpacing.x)
                ImGui::SameLine(x);
            if (focus) ImGui::SetKeyboardFocusHere();
            const bool stay = ImGui::Button("Stay in game", {w, 0});
            if (ImGui::GetContentRegionAvail().x >= 2 * w + style.ItemSpacing.x) ImGui::SameLine();
            // A press on the previous list can stay held across several frames of the new one.
            if (focus && ImGui::GetActiveID() == ImGui::GetID("Camp anyway")) ImGui::ClearActiveID();
            if (ImGui::Button("Camp anyway", {w, 0}) && !focus && !back && !stay) answer = destination_;
            if (answer || back || stay) dismiss();
        }
    }
    ImGui::End();
    return answer;
}

} // namespace hailstone::app
