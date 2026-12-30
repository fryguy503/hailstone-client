#include "app/settings_profiles_ui.h"

#include <algorithm>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <imgui.h>

#include "app/settings_profile_store.h"
#include "core/ascii_case.h"
#include "ui/layout_profile.h"

namespace hailstone::app {
namespace {

constexpr const char* kCategories[] = {
    "UI layout", "Chat & filters", "Key bindings", "Hotbars", "Socials",
    "Game options", "Graphics", "Audio", "Add-on settings", "Alerts & triggers",
};
constexpr const char* kEvents[] = {"On login", "Join a group", "Join a raid", "Leave a raid", "Leave a group"};
constexpr const char* kModes[] = {"Disabled", "Ask before applying", "Apply automatically"};
static_assert(IM_ARRAYSIZE(kCategories) == static_cast<int>(ProfileGroup::Count));
static_assert(IM_ARRAYSIZE(kEvents) == static_cast<int>(ProfileEvent::Count));

// A long value or a social with several lines must not change a clipped row's height.
void cell(const std::string& value, const char* label = nullptr) {
    if (value.empty()) {
        ImGui::TextDisabled("(empty)");
        return;
    }
    const auto end = value.data() + std::min(value.size(), value.find_first_of("\r\n"));
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::TextUnformatted(value.data(), end);
    if ((label || end != value.data() + value.size() || ImGui::GetItemRectSize().x > width) &&
        ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        if (label) ImGui::TextDisabled("%s", label);
        ImGui::TextUnformatted(value.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool button(const char* name, bool enabled = true) {
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::Button(name);
    ImGui::EndDisabled();
    return enabled && pressed;
}

} // namespace

void SettingsProfilesUi::open(View view) {
    const bool retry = open_ && view.error && view.character == view_.character && view.source == view_.source &&
                       view.name == view_.name && view.rows.size() == view_.rows.size();
    if (retry) {
        // A failed save, invalid code or stale preview must not widen a hand-picked selection.
        for (std::size_t i = 0; i < view.rows.size(); ++i)
            if (view.rows[i].id == view_.rows[i].id) view.rows[i].selected = view_.rows[i].selected;
    } else {
        close();
        if (!view.code.empty()) page_ = Page::Code;
        else if (view.source == Source::Current || view.source == Source::Code) {
            page_ = Page::Save;
            if (view.source == Source::Code)
                std::copy_n(view.name.begin(), std::min(view.name.size(), name_.size() - 1), name_.begin());
        }
    }
    view_ = std::move(view);
    open_ = true;
    confirm_.reset();
    for (auto& category : categories_) category.rows.clear();
    for (std::size_t i = 0; i < view_.rows.size(); ++i)
        categories_[static_cast<std::size_t>(view_.rows[i].group)].rows.push_back(i);
    recount();
}

void SettingsProfilesUi::close() { *this = {}; }

// The idle window only reads these counts. Rebuild them when a checkbox or the source changes.
void SettingsProfilesUi::recount() {
    selected_ = changes_ = portable_ = automatic_ = 0;
    for (auto& category : categories_) {
        category.selected = category.changes = category.portable = 0;
        for (const auto i : category.rows) {
            const auto& row = view_.rows[i];
            if (!row.selected) continue;
            const bool differs = row.current != row.incoming;
            category.changes += differs;
            category.portable += row.portable;
            ++category.selected;
            ++selected_;
            changes_ += differs;
            portable_ += row.portable;
            automatic_ += row.automatic;
        }
    }
}

void SettingsProfilesUi::select(const ProfileSelection& ids) {
    const std::unordered_set<std::string_view> keys(ids.begin(), ids.end());
    for (auto& row : view_.rows) row.selected = keys.contains(row.id);
    recount();
}

void SettingsProfilesUi::change_page(Page page) {
    if (page_ == Page::Triggers) {
        for (std::size_t i = 0; i < view_.rows.size(); ++i) view_.rows[i].selected = before_rules_[i];
        before_rules_.clear();
        recount();
    }
    page_ = page;
    view_.message.clear();
    view_.error = false;
    if (page == Page::Import) {
        // Leave a spare byte so a paste exceeding the code limit is visibly rejected.
        paste_.assign(kMaxSettingsProfileCode + 2, '\0');
    } else if (page == Page::Group) {
        group_name_.fill(0);
    } else if (page == Page::Triggers) {
        for (const auto& row : view_.rows) before_rules_.push_back(row.selected);
        const auto& rules = view_.preferences.rules;
        const auto found = std::ranges::find_if(rules, [&](const auto& r) { return iequals(r.profile, view_.name); });
        choose_event(found == rules.end() ? ProfileEvent::Login : found->event);
    }
}

std::optional<std::size_t> SettingsProfilesUi::rule_index() const {
    const auto& rules = view_.preferences.rules;
    for (std::size_t i = 0; i < rules.size(); ++i)
        if (rules[i].event == event_) return i;
    return std::nullopt;
}

void SettingsProfilesUi::choose_event(ProfileEvent event) {
    event_ = event;
    mode_ = ProfileMode::Ask;
    if (const auto index = rule_index()) {
        const auto& rule = view_.preferences.rules[*index];
        if (iequals(rule.profile, view_.name)) {
            mode_ = rule.mode;
            select(rule.ids);
            return;
        }
    }
    for (std::size_t i = 0; i < view_.rows.size(); ++i) view_.rows[i].selected = before_rules_[i];
    recount();
}

void SettingsProfilesUi::request(Action action, std::string text, std::size_t index) {
    Request req;
    req.action = action;
    req.text = std::move(text);
    req.index = index;
    req.event = event_;
    req.mode = mode_;
    if (action == Action::Apply || action == Action::Share || action == Action::Save ||
        action == Action::SaveRule || action == Action::SaveGroup) {
        for (const auto& row : view_.rows)
            if (row.selected && (action != Action::Share || row.portable)) req.ids.push_back(row.id);
    }
    if (action == Action::Save)
        req.overwrite = std::ranges::any_of(view_.profiles, [&](const auto& name) { return iequals(name, req.text); });
    if (action == Action::SaveGroup)
        req.overwrite = std::ranges::any_of(view_.preferences.groups, [&](const auto& g) { return iequals(g.name, req.text); });
    if (action == Action::SaveRule) req.overwrite = rule_index().has_value();

    if (req.overwrite || action == Action::Remove || action == Action::RemoveRule || action == Action::RemoveGroup ||
        action == Action::Undo || (action == Action::Apply && !view_.prompted))
        confirm_ = std::move(req);
    else
        submitted_ = std::move(req);
}

void SettingsProfilesUi::draw_sources() {
    ImGui::TextDisabled("PLAYING AS");
    cell(view_.character);
    ImGui::Spacing();
    if (ImGui::Button("+ New profile", ImVec2(-1.0f, 0.0f))) request(Action::Current);
    const auto list = [&](const std::vector<std::string>& items, Source source) {
        const bool saved = source == Source::Saved;
        ImGui::SeparatorText(saved ? "Saved profiles" : "Copy from");
        if (items.empty()) ImGui::TextDisabled("%s", saved ? "None saved yet" : "No other characters");
        ImGui::PushID(saved ? "profiles" : "characters");
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(items.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto index = static_cast<std::size_t>(i);
                const auto& label = items[index];
                ImGui::PushID(i);
                if (ImGui::Selectable(label.c_str(), view_.source == source && iequals(view_.name, label), 0,
                                      ImVec2(0.0f, ImGui::GetFrameHeight())))
                    request(saved ? Action::SelectProfile : Action::SelectCharacter, label, index);
                ImGui::SetItemTooltip("%s", label.c_str());
                ImGui::PopID();
            }
        }
        ImGui::PopID();
    };
    list(view_.profiles, Source::Saved);
    list(view_.characters, Source::Character);
}

void SettingsProfilesUi::draw_fields() {
    if (view_.rows.empty()) {
        ImGui::TextWrapped("No supported settings were found for this source.");
        return;
    }
    bool all = selected_ == view_.rows.size();
    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, selected_ > 0 && !all);
    if (ImGui::Checkbox("Select all", &all)) {
        for (auto& row : view_.rows) row.selected = all;
        recount();
    }
    ImGui::PopItemFlag();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    if (ImGui::BeginCombo("##quick", "Quick groups")) {
        const auto& groups = view_.preferences.groups;
        if (groups.empty()) ImGui::TextDisabled("No quick groups yet");
        for (const auto& group : groups) {
            ImGui::PushID(group.name.c_str());
            if (ImGui::Selectable(group.name.c_str(), false, 0, ImGui::CalcTextSize(group.name.c_str())))
                select(group.ids);
            ImGui::SameLine();
            if (ImGui::SmallButton("Delete")) {
                request(Action::RemoveGroup, group.name);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (page_ == Page::Settings || page_ == Page::Save) {
        ImGui::SameLine();
        if (button("Save group", selected_ > 0)) change_page(Page::Group);
        ImGui::SetItemTooltip("Reuse these checkboxes with other profiles. Values are not saved.");
    }

    const bool current = view_.source == Source::Current;
    const float em = ImGui::GetFontSize();
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(em * 0.38f, em * 0.24f));
    const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
    if (ImGui::BeginTable("##fields", current ? 2 : 3, flags, ImVec2(0, std::max(em * 7.0f, ImGui::GetContentRegionAvail().y)))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Category / setting", ImGuiTableColumnFlags_WidthStretch, 1.8f);
        ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        if (!current) ImGui::TableSetupColumn("Incoming", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();

        const auto values = [&](const Row& row, bool selected) {
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (current && page_ == Page::Share && !row.portable) ImGui::TextDisabled("Local only");
            else cell(row.current, row.label.c_str());
            if (!current) {
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                if (page_ == Page::Share && !row.portable) ImGui::TextDisabled("Local only");
                else if (page_ == Page::Triggers && mode_ == ProfileMode::Automatic && !row.automatic)
                    ImGui::TextDisabled("Needs review");
                else if (selected || page_ == Page::Save) cell(row.incoming, row.label.c_str());
                else ImGui::TextDisabled("Keep current");
            }
        };
        for (std::size_t g = 0; g < categories_.size(); ++g) {
            auto& category = categories_[g];
            if (category.rows.empty()) continue;
            ImGui::PushID(static_cast<int>(g));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            bool whole = category.selected == category.rows.size();
            ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, category.selected != 0 && !whole);
            if (ImGui::Checkbox("##category", &whole)) {
                for (const auto i : category.rows) view_.rows[i].selected = whole;
                recount();
            }
            ImGui::PopItemFlag();
            ImGui::SameLine();
            ImGui::SetNextItemOpen(category.expanded, ImGuiCond_Always);
            category.expanded = ImGui::TreeNodeEx("fields", ImGuiTreeNodeFlags_NoTreePushOnOpen |
                                                             ImGuiTreeNodeFlags_SpanAvailWidth,
                                                  "%s  (%zu/%zu)", kCategories[g], category.selected, category.rows.size());
            if (!category.expanded) {
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                if (page_ == Page::Share) ImGui::TextDisabled("%zu to share", category.portable);
                else if (current) {
                    if (!category.selected) ImGui::TextDisabled("Skipped");
                    else if (!category.portable) ImGui::TextDisabled("Local only");
                    else if (category.portable == category.selected) ImGui::TextDisabled("Shareable");
                    else ImGui::TextDisabled("%zu local only", category.selected - category.portable);
                } else if (category.changes) ImGui::Text("%zu %s", category.changes, category.changes == 1 ? "change" : "changes");
                else ImGui::TextDisabled("No changes");
            } else {
                // Every field is a single line. Hovering reveals long values without measuring hidden rows.
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(category.rows.size()));
                while (clipper.Step()) {
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                        auto& row = view_.rows[category.rows[static_cast<std::size_t>(i)]];
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::PushID(i);
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + em);
                        if (ImGui::Checkbox("##setting", &row.selected)) recount();
                        ImGui::SameLine();
                        cell(row.label);
                        values(row, row.selected);
                        ImGui::PopID();
                    }
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
}

void SettingsProfilesUi::draw_rules() {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
    int event = static_cast<int>(event_);
    if (ImGui::Combo("##event", &event, kEvents, IM_ARRAYSIZE(kEvents)))
        choose_event(static_cast<ProfileEvent>(event));
    ImGui::SameLine();
    int mode = static_cast<int>(mode_);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##mode", &mode, kModes, IM_ARRAYSIZE(kModes))) mode_ = static_cast<ProfileMode>(mode);
    if (const auto index = rule_index()) {
        const auto& rule = view_.preferences.rules[*index];
        ImGui::TextDisabled("Saved for %s  /  %s", rule.profile.c_str(), kModes[static_cast<int>(rule.mode)]);
        if (iequals(rule.profile, view_.name)) {
            if (button("Test saved trigger", rule.mode != ProfileMode::Paused))
                request(Action::TestRule, rule.profile, *index);
            ImGui::SameLine();
        }
        if (ImGui::Button("Delete trigger")) request(Action::RemoveRule, rule.profile, *index);
    } else ImGui::TextDisabled("No trigger for this event on %s.", view_.character.c_str());
    if (mode_ == ProfileMode::Automatic && selected_ != automatic_) {
        ImGui::TextWrapped("%zu selected settings need review before applying.", selected_ - automatic_);
        if (ImGui::Button("Keep automatic settings only")) {
            for (auto& row : view_.rows) row.selected = row.selected && row.automatic;
            recount();
        }
    }
}

void SettingsProfilesUi::draw_editor() {
    if (page_ == Page::Import || page_ == Page::Code) {
        if (page_ == Page::Code) {
            ImGui::SeparatorText("Share selected settings");
            ImGui::TextWrapped("Copy all %zu characters. On the other client, open Settings Profiles and choose Import.",
                               view_.code.size());
            ImGui::InputTextMultiline("##code", view_.code.data(), view_.code.size() + 1,
                                      ImVec2(-1, ImGui::GetFrameHeight() * 8.0f),
                                      ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
        } else {
            ImGui::SeparatorText("Import profile");
            ImGui::TextWrapped("Paste the code and review its settings before saving a local copy.");
            ImGui::InputTextMultiline("##paste", paste_.data(), paste_.size(),
                                      ImVec2(-1, ImGui::GetFrameHeight() * 8.0f), ImGuiInputTextFlags_WordWrap);
            if (ImGui::Button("Paste code")) {
                if (const char* value = ImGui::GetClipboardText()) {
                    const auto size = std::min(std::string_view(value).size(), paste_.size() - 1);
                    std::copy_n(value, size, paste_.begin());
                    paste_[size] = '\0';
                }
            }
        }
        return;
    }

    const bool saved = view_.source == Source::Saved;
    if (page_ == Page::Settings || page_ == Page::Triggers) {
        if (saved) {
            if (button("Settings", page_ != Page::Settings)) change_page(Page::Settings);
            ImGui::SameLine();
            if (button("Triggers", page_ != Page::Triggers)) change_page(Page::Triggers);
            ImGui::SameLine();
        }
        if (page_ == Page::Settings) {
            if (button(saved ? "Duplicate" : "Save as profile", selected_ > 0)) {
                change_page(Page::Save);
                name_.fill(0);
                if (saved) {
                    const auto copy = view_.name.substr(0, 43) + " copy";
                    std::copy(copy.begin(), copy.end(), name_.begin());
                }
            }
            if (saved) {
                ImGui::SameLine();
                if (ImGui::Button("Delete")) request(Action::Remove, view_.name);
            }
        } else {
            ImGui::NewLine();
            draw_rules();
        }
    } else if (page_ == Page::Share) {
        ImGui::TextWrapped("%zu settings to share. %zu selected settings stay local. Triggers stay with your character.",
                           portable_, selected_ - portable_);
    } else {
        const bool group = page_ == Page::Group;
        auto& input = group ? group_name_ : name_;
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint(group ? "##group-name" : "##name", group ? "Quick group name" : "Profile name",
                                 input.data(), input.size(), ImGuiInputTextFlags_AutoSelectAll);
        if (input[0] && !ui::valid_layout_profile_name(input.data()))
            ImGui::TextWrapped("Use up to 48 letters, numbers, spaces, hyphens or underscores. Start and end without spaces.");
        else if (group) ImGui::TextDisabled("Saves this selection for reuse, without the values.");
        else if (view_.source == Source::Code) ImGui::TextWrapped("Review the settings. Saving does not apply them.");
    }
    draw_fields();
}

void SettingsProfilesUi::draw_footer() {
    ImGui::Separator();
    if (confirm_) {
        const auto& req = *confirm_;
        const char* label = "Confirm delete";
        switch (req.action) {
        case Action::Apply:
            ImGui::Text("Apply %zu changes to %s?", changes_, view_.character.c_str());
            label = "Confirm apply";
            break;
        case Action::Undo:
            ImGui::Text("Restore the settings from before the last apply to %s?", view_.character.c_str());
            label = "Confirm undo";
            break;
        case Action::SaveRule:
            ImGui::Text("Replace the %s trigger for %s?", kEvents[static_cast<int>(req.event)], view_.character.c_str());
            label = "Replace trigger";
            break;
        case Action::RemoveRule:
            ImGui::Text("Delete the %s trigger for %s?", kEvents[static_cast<int>(req.event)], view_.character.c_str());
            break;
        case Action::Save:
        case Action::SaveGroup:
            ImGui::Text("Replace the saved %s \"%s\"?", req.action == Action::Save ? "profile" : "quick group", req.text.c_str());
            label = "Confirm overwrite";
            break;
        default:
            ImGui::Text("Delete the %s \"%s\"?", req.action == Action::Remove ? "profile" : "quick group", req.text.c_str());
            break;
        }
        if (ImGui::Button(label)) submitted_ = std::exchange(confirm_, std::nullopt);
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) confirm_.reset();
        return;
    }

    if (!view_.message.empty()) {
        if (view_.error) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.54f, 0.43f, 1.0f));
        cell(view_.message);
        if (view_.error) ImGui::PopStyleColor();
    } else if (page_ == Page::Import && std::string_view(paste_.data()).size() > kMaxSettingsProfileCode)
        ImGui::TextUnformatted("That code is too long. Paste a single profile code.");
    else if (page_ == Page::Import || page_ == Page::Code)
        ImGui::TextDisabled("The code contains a copy of the selected settings.");
    else if (page_ == Page::Settings)
        ImGui::Text("%zu of %zu settings selected    /    %zu changes for %s", selected_, view_.rows.size(), changes_,
                    view_.character.c_str());
    else ImGui::Text("%zu of %zu settings selected", selected_, view_.rows.size());

    const bool capture = view_.source == Source::Current || view_.source == Source::Code;
    const auto home = capture ? Page::Save : Page::Settings;
    if (page_ == Page::Settings) {
        const bool direct = view_.source == Source::Character;
        if (button(view_.prompted ? "Apply now" : direct ? "Copy selected" : "Apply selected", changes_ != 0))
            request(Action::Apply);
    } else if (page_ == Page::Save) {
        if (button("Save profile", selected_ && ui::valid_layout_profile_name(name_.data())))
            request(Action::Save, name_.data());
    } else if (page_ == Page::Group) {
        if (button("Save quick group", selected_ && ui::valid_layout_profile_name(group_name_.data())))
            request(Action::SaveGroup, group_name_.data());
    } else if (page_ == Page::Triggers) {
        if (button("Save trigger", selected_ && (mode_ != ProfileMode::Automatic || selected_ == automatic_)))
            request(Action::SaveRule, view_.name);
    } else if (page_ == Page::Share) {
        if (button("Create code", portable_ != 0)) request(Action::Share, view_.name);
    } else if (page_ == Page::Code) {
        if (ImGui::Button("Copy code")) {
            ImGui::SetClipboardText(view_.code.c_str());
            view_.message = "Profile code copied.";
        }
    } else {
        const auto length = std::string_view(paste_.data()).size();
        if (button("Preview import", length && length <= kMaxSettingsProfileCode))
            request(Action::PreviewCode, paste_.data());
    }

    ImGui::SameLine();
    if (page_ != home) {
        if (ImGui::Button(page_ == Page::Code ? "Done" : "Cancel")) change_page(home);
    } else {
        if (view_.can_undo) {
            if (ImGui::Button("Undo")) request(Action::Undo);
            ImGui::SameLine();
        }
        if (ImGui::Button(view_.prompted ? "Skip" : "Close")) open_ = false;
    }
}

std::optional<SettingsProfilesUi::Request> SettingsProfilesUi::draw() {
    if (!open_) return std::nullopt;
    submitted_.reset();
    const auto* viewport = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    const auto fit = [&](float w, float h) {
        return ImVec2(std::min(em * w, viewport->WorkSize.x), std::min(em * h, viewport->WorkSize.y));
    };
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(fit(62, 42), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(fit(46, 25), viewport->WorkSize);
    if (ImGui::Begin(kWindowName, &open_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() +
                             ImGui::GetStyle().ItemSpacing.y * 2.0f;
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::BeginDisabled(confirm_.has_value());
        if (ImGui::BeginChild("##sources", ImVec2(std::min(15.0f * em, width * 0.26f), -footer), ImGuiChildFlags_Borders))
            draw_sources();
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("##editor", ImVec2(0.0f, -footer))) {
            const auto& style = ImGui::GetStyle();
            const float controls = ImGui::CalcTextSize("Share").x + ImGui::CalcTextSize("Import").x +
                                   style.FramePadding.x * 4.0f + style.ItemSpacing.x * 2.0f;
            const float available = ImGui::GetContentRegionAvail().x;
            const auto pos = ImGui::GetCursorScreenPos();
            ImGui::PushClipRect(pos, ImVec2(pos.x + std::max(0.0f, available - controls), pos.y + ImGui::GetFrameHeight()), true);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s",
                               view_.source == Source::Current ? "New profile" : view_.name.c_str());
            ImGui::PopClipRect();
            ImGui::SameLine(std::max(1.0f, available - controls + style.ItemSpacing.x));
            const bool shareable = page_ == Page::Settings || (page_ == Page::Save && view_.source == Source::Current);
            if (button("Share", shareable && selected_ > 0)) change_page(Page::Share);
            ImGui::SameLine();
            if (button("Import", page_ != Page::Import)) change_page(Page::Import);
            ImGui::Separator();
            draw_editor();
        }
        ImGui::EndChild();
        ImGui::EndDisabled();
        draw_footer();
    }
    ImGui::End();
    if (!open_) close();
    return std::move(submitted_);
}

} // namespace hailstone::app
