#include "app/character_import_ui.h"

#include <cstdint>

#include <algorithm>
#include <string_view>
#include <utility>

#include <imgui.h>

namespace hailstone::app {
namespace {

// The cursor before a table, for clipped_rows: the list's top and the width its text wraps in.
struct ListTop {
    float y;
    float width;
};

ListTop list_top() { return {ImGui::GetCursorScreenPos().y, ImGui::GetContentRegionAvail().x}; }

// Draws the table's rows 0 .. count-1 (after its headers) through `clip`, so a long preview draws only the rows in
// view. draw_row(i, visible) fills row i, already in its first column (`visible` is that column's TableNextColumn).
// Call between the headers and EndTable, then finish_clipped_rows after EndTable.
template <class DrawRow>
void clipped_rows(ui::ClippedRows& clip, const ListTop& top, std::uint64_t revision, std::size_t count,
                  DrawRow&& draw_row) {
    clip.begin(count, top.width, ImGui::GetFontSize(), revision);
    // A few lines past the view, so nothing next to its edge pops in late.
    const float margin = ImGui::GetTextLineHeightWithSpacing() * 4.0f;
    const float view_top = ImGui::GetWindowPos().y - top.y - margin;
    const float view_bottom = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - top.y + margin;
    const ui::ClippedRows::Range range = clip.visible(view_top, view_bottom);
    const auto spacer = [&](float height) {
        ImGui::TableNextRow(ImGuiTableRowFlags_None, height);
        ImGui::TableNextColumn();
        clip.gap_top(ImGui::GetCursorScreenPos().y - top.y);
    };
    const std::size_t lead = ui::ClippedRows::lead_spacers(range.first);
    for (std::size_t i = 0; i < lead; ++i) spacer(range.before / static_cast<float>(lead));
    for (std::size_t i = range.first; i < range.end; ++i) {
        ImGui::TableNextRow();
        const bool visible = ImGui::TableNextColumn();
        clip.row_top(i, ImGui::GetCursorScreenPos().y - top.y);
        draw_row(i, visible);
    }
    if (range.end < count) spacer(range.after);
}

// After EndTable: the table's bottom ends its last drawn row (row tops are taken inside the cell padding).
void finish_clipped_rows(ui::ClippedRows& clip, const ListTop& top) {
    clip.end(ImGui::GetItemRectMax().y + ImGui::GetStyle().CellPadding.y - top.y);
}

void literal(std::string_view text) {
    if (text.empty()) return;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text.data(), text.data() + text.size());
    ImGui::PopTextWrapPos();
}

const char* outcome_label(CharacterImportUi::Outcome outcome) {
    switch (outcome) {
    case CharacterImportUi::Outcome::Add: return "Add";
    case CharacterImportUi::Outcome::Replace: return "Replace";
    case CharacterImportUi::Outcome::Preserve: return "Preserve";
    case CharacterImportUi::Outcome::Match: return "Already matches";
    }
    return "";
}

void setting_value(const std::string& value) {
    literal(value.empty() ? std::string_view("(empty)") : std::string_view(value));
}

} // namespace

void CharacterImportUi::open(std::string target, std::vector<Source> sources, std::string scan_error,
                             bool can_restore) {
    close();
    target_ = std::move(target);
    sources_ = std::move(sources);
    scan_error_ = std::move(scan_error);
    can_restore_ = can_restore;
    show(Page::Source);
    open_ = true;
}

void CharacterImportUi::close() {
    open_ = false;
    can_restore_ = false;
    target_.clear();
    sources_.clear();
    scan_error_.clear();
    preview_error_.clear();
    choice_ = {};
    preview_ = {};
    groups_.clear();
    included_.clear();
    result_ = {};
}

const CharacterImportUi::Source* CharacterImportUi::source() const {
    return choice_.source < sources_.size() ? &sources_[choice_.source] : nullptr;
}

void CharacterImportUi::show(Page page) {
    if (page != Page::Review && page != Page::Overwrite) {
        preview_ = {};
        groups_.clear();
        included_.clear();
    }
    page_ = page;
    reset_scroll_ = true;
    ++revision_;
}

void CharacterImportUi::draw_source() {
    if (!scan_error_.empty()) literal(scan_error_);
    const Source* selected = source();
    if (!selected) {
        if (scan_error_.empty()) literal("No character settings files were found in the configured game data folder.");
        return;
    }

    ImGui::TextUnformatted("Source character");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##source", selected->label.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (std::size_t i = 0; i < sources_.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const bool active = i == choice_.source;
            const std::string item = sources_[i].label + "###character";
            if (ImGui::Selectable(item.c_str(), active) && !active) {
                choice_ = {i};
                preview_error_.clear();
            }
            if (active) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }

    selected = source();
    ImGui::SeparatorText("Detected INI files");
    if (ImGui::BeginTable("##import-files", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 2.5f);
        ImGui::TableSetupColumn("Contents", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (const auto& file : selected->files) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            literal(file.name);
            ImGui::TableNextColumn();
            literal(file.label);
        }
        ImGui::EndTable();
    }

    if (!preview_error_.empty()) {
        ImGui::Spacing();
        literal(preview_error_);
    }
}

bool CharacterImportUi::start_preview(const Callbacks& callbacks) {
    preview_ = callbacks.preview(choice_);
    preview_error_ = preview_.error;
    if (!preview_error_.empty()) return false;

    included_.assign(preview_.rows.size(), true);
    groups_.clear();
    for (std::size_t i = 0; i < preview_.rows.size(); ++i) {
        if (i == 0 || preview_.rows[i].group != preview_.rows[i - 1].group)
            groups_.push_back({i, i + 1, groups_.empty(), {}});
        else
            groups_.back().end = i + 1;
    }
    return true;
}

CharacterImportUi::Counts CharacterImportUi::counts() const {
    Counts count;
    for (std::size_t i = 0; i < preview_.rows.size(); ++i) {
        if (!included_[i]) {
            ++count.skip;
            continue;
        }
        switch (preview_.rows[i].outcome) {
        case Outcome::Add: ++count.add; break;
        case Outcome::Replace: ++count.replace; break;
        case Outcome::Preserve: ++count.preserve; break;
        case Outcome::Match: ++count.match; break;
        }
    }
    return count;
}

CharacterImportUi::Selection CharacterImportUi::selection(bool overwrite) const {
    Selection selected;
    selected.overwrite = overwrite;
    for (std::size_t i = 0; i < included_.size(); ++i)
        if (included_[i]) selected.rows.push_back(i);
    return selected;
}

void CharacterImportUi::draw_review() {
    const Source* selected = source();
    if (selected) literal("From " + selected->label);
    if (preview_.rows.empty()) {
        literal("There are no settings to import.");
        return;
    }
    literal("Clear a checkbox to skip a setting or a whole file.");

    for (auto& group : groups_) {
        ImGui::Spacing();
        ImGui::PushID(static_cast<int>(group.first));
        const auto first = included_.begin() + static_cast<std::ptrdiff_t>(group.first);
        const auto end = included_.begin() + static_cast<std::ptrdiff_t>(group.end);
        const auto checked = std::count(first, end, true);
        bool whole_file = checked == end - first;
        ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, checked > 0 && !whole_file);
        if (ImGui::Checkbox("##include-file", &whole_file)) std::fill(first, end, whole_file);
        ImGui::PopItemFlag();
        ImGui::SetItemTooltip("Include all settings in this file");
        ImGui::SameLine();
        ImGui::SetNextItemOpen(group.expanded, ImGuiCond_Always);
        group.expanded = ImGui::TreeNodeEx("file-settings", ImGuiTreeNodeFlags_NoTreePushOnOpen |
                                                           ImGuiTreeNodeFlags_SpanAvailWidth,
                                           "%s", preview_.rows[group.first].group.c_str());

        const ListTop top = list_top();
        if (group.expanded &&
            ImGui::BeginTable("##import-preview", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("Use", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthStretch, 1.3f);
            ImGui::TableSetupColumn("Incoming", ImGuiTableColumnFlags_WidthStretch, 1.8f);
            ImGui::TableSetupColumn("Result", ImGuiTableColumnFlags_WidthStretch, 0.8f);
            ImGui::TableHeadersRow();
            clipped_rows(group.rows, top, revision_, group.end - group.first, [&](std::size_t n, bool visible) {
                const std::size_t i = group.first + n;
                const auto& row = preview_.rows[i];
                if (visible) {
                    ImGui::PushID(static_cast<int>(i));
                    bool use = included_[i];
                    if (ImGui::Checkbox("##include-setting", &use)) included_[i] = use;
                    ImGui::PopID();
                }
                if (ImGui::TableNextColumn()) literal(row.label);
                if (ImGui::TableNextColumn()) setting_value(row.incoming);
                if (ImGui::TableNextColumn())
                    ImGui::TextUnformatted(included_[i] ? outcome_label(row.outcome) : "Skip");
            });
            ImGui::EndTable();
            finish_clipped_rows(group.rows, top);
        }
        ImGui::PopID();
    }
}

void CharacterImportUi::draw_overwrite() {
    ImGui::SeparatorText("Overwrite existing settings?");
    literal("These settings will be replaced. Hailstone saves a backup before importing.");
    std::vector<std::size_t> shown;
    for (std::size_t i = 0; i < preview_.rows.size(); ++i)
        if (included_[i] && preview_.rows[i].outcome == Outcome::Replace) shown.push_back(i);
    const ListTop top = list_top();
    if (ImGui::BeginTable("##import-overwrite", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthStretch, 1.15f);
        ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Incoming", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        clipped_rows(overwrite_rows_, top, revision_, shown.size(), [&](std::size_t n, bool visible) {
            const auto& row = preview_.rows[shown[n]];
            if (visible) {
                literal(row.label);
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                literal(row.group);
                ImGui::PopStyleColor();
            }
            if (ImGui::TableNextColumn()) setting_value(row.current);
            if (ImGui::TableNextColumn()) setting_value(row.incoming);
        });
        ImGui::EndTable();
        finish_clipped_rows(overwrite_rows_, top);
    }
}

void CharacterImportUi::show_result(Result result) {
    can_restore_ = result.can_restore;
    result_ = std::move(result);
    show(Page::Result);
}

void CharacterImportUi::draw_footer(const Callbacks& callbacks) {
    Counts count;
    if (page_ == Page::Review) {
        count = counts();
        ImGui::Text("%zu to add, %zu to replace, %zu to preserve, %zu already match, %zu skipped",
                    count.add, count.replace, count.preserve, count.match, count.skip);
    }
    ImGui::Separator();
    switch (page_) {
    case Page::Source: {
        const Source* selected = source();
        const bool can_preview = callbacks.preview && selected && !selected->files.empty();
        const bool can_import = can_preview && callbacks.apply;
        ImGui::BeginDisabled(!can_import);
        if (ImGui::Button("Import all") && can_import && start_preview(callbacks)) {
            count = counts();
            if (count.replace) show(Page::Overwrite);
            else if (count.changes()) show_result(callbacks.apply(selection(false)));
            else show(Page::Review);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!can_preview);
        if (ImGui::Button("Preview import") && can_preview && start_preview(callbacks)) show(Page::Review);
        ImGui::EndDisabled();
        break;
    }
    case Page::Review: {
        if (ImGui::Button("Back")) show(Page::Source);
        ImGui::SameLine();
        const bool can_apply = count.changes() && callbacks.apply;
        ImGui::BeginDisabled(!can_apply);
        if (ImGui::Button(count.replace ? "Review overwrites" : "Apply import") && can_apply) {
            if (count.replace) show(Page::Overwrite);
            else show_result(callbacks.apply(selection(false)));
        }
        ImGui::EndDisabled();
        return;
    }
    case Page::Overwrite: {
        if (ImGui::Button("Back to preview")) show(Page::Review);
        ImGui::SameLine();
        ImGui::BeginDisabled(!callbacks.apply);
        if (ImGui::Button("Confirm overwrite and import") && callbacks.apply)
            show_result(callbacks.apply(selection(true)));
        ImGui::EndDisabled();
        return;
    }
    case Page::Result:
        if (ImGui::Button("Back to sources")) show(Page::Source);
        break;
    case Page::Restore: {
        if (ImGui::Button("Cancel")) show(Page::Source);
        ImGui::SameLine();
        const bool can_restore = can_restore_ && callbacks.restore;
        ImGui::BeginDisabled(!can_restore);
        if (ImGui::Button("Confirm restore") && can_restore) show_result(callbacks.restore());
        ImGui::EndDisabled();
        return;
    }
    }
    if (can_restore_ && callbacks.restore) {
        ImGui::SameLine();
        if (ImGui::Button("Restore backup")) show(Page::Restore);
    }
    ImGui::SameLine();
    if (ImGui::Button("Close")) open_ = false;
}

void CharacterImportUi::draw(const Callbacks& callbacks) {
    if (!open_) return;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 57.0f, viewport->WorkSize.x),
                                    std::min(em * 32.0f, viewport->WorkSize.y)), ImGuiCond_Appearing);
    if (ImGui::Begin(kWindowName, &open_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        literal("Import into " + target_);
        ImGui::TextDisabled("Source files are read-only.");
        ImGui::Separator();
        float footer_height = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
        if (page_ == Page::Review) footer_height += ImGui::GetTextLineHeightWithSpacing();
        if (reset_scroll_) {
            ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));
            reset_scroll_ = false;
        }
        if (ImGui::BeginChild("##import-content", ImVec2(0.0f, -footer_height))) {
            switch (page_) {
            case Page::Source: draw_source(); break;
            case Page::Review: draw_review(); break;
            case Page::Overwrite: draw_overwrite(); break;
            case Page::Result:
                ImGui::SeparatorText(result_.ok ? "Changes saved" : "Unable to save changes");
                literal(result_.message);
                break;
            case Page::Restore:
                ImGui::SeparatorText("Restore backup?");
                literal("Restore the settings saved immediately before the last import for this character.");
                break;
            }
        }
        ImGui::EndChild();
        draw_footer(callbacks);
    }
    ImGui::End();
    if (!open_) close();
}

} // namespace hailstone::app
