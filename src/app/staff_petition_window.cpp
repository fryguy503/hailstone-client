#include "app/staff_petition_window.h"

#include <algorithm>
#include <cstddef>
#include <tuple>
#include <vector>

#include <imgui.h>

#include "net/game_connection.h"

namespace hailstone::app {

namespace {

constexpr const char* kPriorities[] = {"Routine", "Elevated", "Urgent"};
constexpr ImVec4 kPriorityColors[] = {{0.40f, 0.77f, 0.63f, 1}, {0.93f, 0.76f, 0.35f, 1}, {1, 0.53f, 0.50f, 1}};

} // namespace

void StaffPetitionWindow::draw(net::GameConnection& conn, bool& open) {
    if (!conn.in_zone_before_exit()) {
        if (was_open_ || draft_number_ || selected_) *this = {};
        open = false;
        return;
    }
    if (conn.zone_change_pending()) return;
    if (open && !was_open_) conn.refresh_petitions();
    was_open_ = open;
    if (!open) return;

    const auto& desk = conn.petitions();
    if (!desk.checkout) {
        draft_number_ = draft_timestamp_ = 0;
        draft_note_.fill('\0');
        unavailable_ = false;
        confirm_.reset();
    }

    ImGui::SetNextWindowSize(ImVec2(760, 520), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(550, 355), ImVec2(2000, 1600));
    if (ImGui::Begin("Petition Queue###StaffPetitions", &open)) {
        if (ImGui::Button("Refresh")) conn.refresh_petitions();
        ImGui::SameLine();
        if (desk.server_queue_seen) {
            ImGui::Text("%zu available / %u total", desk.available.size(), desk.queue_total);
        } else {
            ImGui::TextDisabled("Guide queue not received");
        }
        if (!desk.status.empty()) ImGui::TextWrapped("%s", desk.status.c_str());
        ImGui::Separator();

        if (ImGui::BeginTable("##petition-columns", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn("Queue", ImGuiTableColumnFlags_WidthStretch, 0.40f);
            ImGui::TableSetupColumn("Details", ImGuiTableColumnFlags_WidthStretch, 0.60f);
            ImGui::TableNextColumn();
            if (ImGui::BeginChild("##petition-list", ImVec2(0, 0))) {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##priority-filter", &priority_filter_, "All priorities\0Routine\0Elevated\0Urgent\0");
                std::vector<const net::PetitionQueueUpdate*> rows;
                rows.reserve(desk.available.size());
                for (const auto& item : desk.available) {
                    const auto& row = item.second;
                    if (priority_filter_ == 0 || row.priority + 1 == static_cast<std::uint32_t>(priority_filter_))
                        rows.push_back(&row);
                }
                std::sort(rows.begin(), rows.end(), [](const auto* lhs, const auto* rhs) {
                    if (lhs->priority != rhs->priority) return lhs->priority > rhs->priority;
                    return std::tie(lhs->sent_at, lhs->number) < std::tie(rhs->sent_at, rhs->number);
                });
                for (const auto* row : rows) {
                    ImGui::PushID(static_cast<int>(row->number));
                    if (ImGui::Selectable(row->character.c_str(), selected_ == row->number)) selected_ = row->number;
                    ImGui::TextColored(kPriorityColors[row->priority], "%s", kPriorities[row->priority]);
                    ImGui::Spacing();
                    ImGui::PopID();
                }
                if (rows.empty() && desk.server_queue_seen) ImGui::TextDisabled("No petitions match this filter.");
            }
            ImGui::EndChild();
            ImGui::TableNextColumn();
            if (ImGui::BeginChild("##petition-detail", ImVec2(0, 0))) {
                if (desk.checkout) {
                    draw_detail(conn, *desk.checkout);
                } else if (auto row = desk.available.find(selected_); row != desk.available.end()) {
                    ImGui::TextUnformatted(row->second.character.c_str());
                    ImGui::TextColored(kPriorityColors[row->second.priority], "%s", kPriorities[row->second.priority]);
                    ImGui::BeginDisabled(desk.requested.has_value());
                    if (ImGui::Button("Check out")) conn.checkout_petition(selected_);
                    ImGui::EndDisabled();
                } else if (!desk.requested) {
                    ImGui::TextDisabled("Select a petition to check it out.");
                }
            }
            ImGui::EndChild();
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

void StaffPetitionWindow::draw_detail(net::GameConnection& conn, const net::PetitionDetails& petition) {
    if (draft_number_ != petition.number || draft_timestamp_ != petition.sent_at) {
        draft_number_ = petition.number;
        draft_timestamp_ = petition.sent_at;
        draft_priority_ = static_cast<int>(petition.urgency);
        draft_note_.fill('\0');
        std::copy_n(petition.guide_note.begin(), std::min(petition.guide_note.size(), draft_note_.size() - 1),
                    draft_note_.begin());
        unavailable_ = false;
        confirm_.reset();
    }

    ImGui::TextUnformatted(petition.character.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Soulmarks")) conn.open_soulmarks(petition.character, petition.account);
    ImGui::TextWrapped("%s", petition.text.c_str());
    ImGui::Spacing();
    const auto send = [&](net::PetitionAction action) {
        return conn.submit_petition_action(action, petition.number, static_cast<std::uint32_t>(draft_priority_),
                                           draft_note_.data(), unavailable_);
    };
    ImGui::BeginDisabled(conn.petitions().finishing.has_value());
    ImGui::TextUnformatted("Guide notes");
    ImGui::InputTextMultiline("##guide-note", draft_note_.data(), draft_note_.size(), ImVec2(-1, 90));
    ImGui::Combo("Priority", &draft_priority_, kPriorities, IM_ARRAYSIZE(kPriorities));
    ImGui::Checkbox("Player unavailable", &unavailable_);
    if (petition.unavailable) ImGui::TextDisabled("Previously unavailable %u times", petition.unavailable);
    if (ImGui::Button("Check in")) send(net::PetitionAction::CheckIn);
    ImGui::SameLine();
    if (ImGui::Button("Release")) send(net::PetitionAction::Uncheckout);
    if (ImGui::Button("Resolve")) confirm_ = net::PetitionAction::Resolve;
    ImGui::SameLine();
    if (ImGui::Button("Delete")) confirm_ = net::PetitionAction::Delete;
    ImGui::SameLine();
    ImGui::PushID(static_cast<int>(petition.number));
    ImGui::PushID(static_cast<int>(petition.sent_at));
    if (ImGui::Button("Log as...")) ImGui::OpenPopup("Petition log");
    if (ImGui::BeginPopup("Petition log")) {
        if (ImGui::MenuItem("Bug report")) send(net::PetitionAction::LogBug);
        if (ImGui::MenuItem("Player feedback")) send(net::PetitionAction::LogFeedback);
        if (ImGui::MenuItem("Guide event")) send(net::PetitionAction::LogGuideEvent);
        ImGui::EndPopup();
    }
    ImGui::PopID();
    ImGui::PopID();
    if (confirm_) {
        ImGui::Separator();
        const char* action = *confirm_ == net::PetitionAction::Resolve ? "Resolve" : "Delete";
        const char* button = *confirm_ == net::PetitionAction::Resolve ? "Confirm resolve" : "Confirm deletion";
        ImGui::TextWrapped("%s the petition from %s?", action, petition.character.c_str());
        if (ImGui::Button(button) && send(*confirm_)) confirm_.reset();
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) confirm_.reset();
    }
    ImGui::EndDisabled();
}

} // namespace hailstone::app
