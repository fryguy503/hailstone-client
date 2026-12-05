#include "app/soulmark_ui.h"

#include <algorithm>
#include <ctime>

#include <imgui.h>

#include "net/game_connection.h"
#include "platform/local_time.h"

namespace hailstone::app {

namespace {

const char* label(net::SoulmarkCategory category) {
    return category == net::SoulmarkCategory::Praise ? "Praise" : "Warning";
}

std::string local_date(std::uint32_t timestamp) {
    if (const auto tm = platform::local_time(static_cast<std::time_t>(timestamp))) {
        char date[32] = {};
        if (std::strftime(date, sizeof date, "%Y-%m-%d %H:%M", &*tm)) return date;
    }
    return {};
}

void note_input(const char* id, char* data, std::size_t size) {
    ImGui::InputTextMultiline(id, data, size, ImVec2(-1, ImGui::GetTextLineHeight() * 4),
                              ImGuiInputTextFlags_CallbackCharFilter, [](ImGuiInputTextCallbackData* entry) {
                                  return entry->EventChar < 32 || entry->EventChar == 127 ? 1 : 0;
                              });
}

} // namespace

void SoulmarkUi::draw(net::GameConnection& conn) {
    if (conn.zone_change_pending() && conn.in_zone_before_exit()) return;
    const auto& history = conn.soulmarks();
    if (!history.open || !conn.can_use_petitions()) {
        if (revision_ != 0) *this = {};
        return;
    }

    if (history.revision != revision_) {
        revision_ = history.revision;
        selected_.reset();
        removing_ = failed_ = false;
        for (std::size_t i = 0; i < history.records.size(); ++i) dates_[i] = local_date(history.records[i].timestamp);
        category_ = history.compose == net::SoulmarkCategory::Warning ? 1 : 0;
        draft_ = {};
        edit_ = {};
    }

    bool open = true;
    ImGui::SetNextWindowSize(ImVec2(640, 520), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Soulmark history", &open, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::Text("%s · %s", history.character.c_str(), history.account.c_str());
        const bool waiting = history.phase == net::SoulmarkPhase::Waiting;
        const bool ready = history.phase == net::SoulmarkPhase::Ready;
        ImGui::SameLine();
        ImGui::BeginDisabled(waiting);
        if (ImGui::Button("Refresh"))
            failed_ = !conn.open_soulmarks(history.character, history.account, history.compose);
        ImGui::EndDisabled();

        if (waiting) ImGui::TextUnformatted("Waiting for the server…");
        else if (!ready) ImGui::TextUnformatted("No confirmed reply. Refresh to try again.");
        else if (history.records.empty()) ImGui::TextUnformatted("There are no notes on this account.");

        if (!history.records.empty() &&
            ImGui::BeginTable("##soulmarks", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                                ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchSame,
                              ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 8))) {
            ImGui::TableSetupColumn("Category");
            ImGui::TableSetupColumn("Character");
            ImGui::TableSetupColumn("Author");
            ImGui::TableSetupColumn("Recorded");
            ImGui::TableHeadersRow();
            for (std::size_t i = 0; i < history.records.size(); ++i) {
                const auto& note = history.records[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(label(note.category), selected_ == i, ImGuiSelectableFlags_SpanAllColumns)) {
                    selected_ = i;
                    removing_ = failed_ = false;
                    edit_ = {};
                    std::copy_n(note.text.begin(), std::min(note.text.size(), edit_.size() - 1), edit_.begin());
                }
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(note.character.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(note.author.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(dates_[i].c_str());
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        if (selected_ && *selected_ < history.records.size()) {
            const auto& note = history.records[*selected_];
            ImGui::SeparatorText("Selected note");
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(note.text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::BeginDisabled(!ready || waiting);
            note_input("##edit_note", edit_.data(), edit_.size());
            ImGui::BeginDisabled(!net::valid_soulmark_text(edit_.data()) || note.text == edit_.data());
            if (ImGui::Button("Save edit"))
                failed_ = !conn.change_soulmark(*selected_, revision_, false, edit_.data());
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Remove…")) removing_ = true;
            if (removing_) {
                ImGui::TextUnformatted("Remove the selected note?");
                if (ImGui::Button("Confirm removal")) {
                    failed_ = !conn.change_soulmark(*selected_, revision_, true, {});
                    if (!failed_) removing_ = false;
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) removing_ = false;
            }
            ImGui::EndDisabled();
        }

        if (ready) {
            ImGui::SeparatorText("Add a note");
            constexpr const char* categories[] = {"Praise", "Warning"};
            ImGui::SetNextItemWidth(160.0f);
            ImGui::Combo("Category", &category_, categories, 2);
            note_input("##new_note", draft_.data(), draft_.size());
            ImGui::BeginDisabled(!net::valid_soulmark_text(draft_.data()));
            if (ImGui::Button("Submit note")) {
                const auto category = category_ == 0 ? net::SoulmarkCategory::Praise : net::SoulmarkCategory::Warning;
                failed_ = !conn.add_soulmark(category, draft_.data());
            }
            ImGui::EndDisabled();
        }
        if (failed_) ImGui::TextUnformatted("The request could not be sent. Wait before trying again.");
    }
    ImGui::End();
    if (!open) conn.close_soulmarks();
}

} // namespace hailstone::app
