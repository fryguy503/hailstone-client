#include <doctest/doctest.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "app/settings_profile_store.h"
#include "app/settings_profiles_ui.h"

namespace {

using namespace hailstone::app;
using Action = SettingsProfilesUi::Action;
using Source = SettingsProfilesUi::Source;

struct ProfilesDialog {
    std::string clipboard;
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context{ImGui::CreateContext(), ImGui::DestroyContext};
    SettingsProfilesUi dialog;
    SettingsProfilesUi::View view;
    std::optional<SettingsProfilesUi::Request> sent;

    ProfilesDialog() {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1280, 800);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        auto& platform = ImGui::GetPlatformIO();
        platform.Platform_ClipboardUserData = &clipboard;
        platform.Platform_GetClipboardTextFn = [](ImGuiContext*) {
            return static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData)->c_str();
        };
        platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
            *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = text;
        };
        view.character = "Ranger";
        view.source = Source::Saved;
        view.name = "Raid night";
        view.profiles = {"Raid night", "Solo play"};
        view.characters = {"Warrior", "Cleric"};
        view.rows = {
            {ProfileGroup::Layout, "scale", "Scale", "90%", "110%", true, true},
            {ProfileGroup::Layout, "target", "Target", "Left", "Top", false, false},
            {ProfileGroup::Audio, "music", "Music", "25%", "0%", true, true},
        };
        view.preferences.groups = {{"Sound", {"music"}}};
        view.can_undo = true;
        open();
    }

    void frame() {
        ImGui::NewFrame();
        if (auto request = dialog.draw()) {
            REQUIRE_FALSE(sent);
            sent = std::move(request);
        }
        ImGui::Render();
    }

    void open() {
        sent.reset();
        dialog.open(view);
        frame();
        frame();
    }

    static ImGuiWindow* window() {
        auto* w = ImGui::FindWindowByName(SettingsProfilesUi::kWindowName);
        REQUIRE(w);
        return w;
    }

    static ImGuiWindow* editor() {
        REQUIRE(window()->DC.ChildWindows.Size >= 2);
        return window()->DC.ChildWindows[1];
    }

    void activate(ImGuiID id) {
        sent.reset();
        ImGui::ActivateItemByID(id);
        frame();
        frame();
    }

    void footer(const char* label) { activate(window()->GetID(label)); }
    void edit(const char* label) { activate(editor()->GetID(label)); }
    void enter(const char* label, const char* value) {
        edit(label);
        ImGui::GetIO().AddInputCharactersUTF8(value);
        frame();
    }

    void category(ProfileGroup group, const char* control, int field = -1) {
        const auto table = editor()->GetID("##fields");
        const auto number = static_cast<int>(group);
        auto id = ImHashData(&number, sizeof(number), table);
        if (field >= 0) id = ImHashData(&field, sizeof(field), id);
        activate(ImHashStr(control, 0, id));
    }

    void choose(const char* list, int index, const char* label) {
        const auto parent = window()->DC.ChildWindows[0]->GetID(list);
        activate(ImHashStr(label, 0, ImHashData(&index, sizeof(index), parent)));
    }

    void expect(Action action) const {
        REQUIRE(sent);
        CHECK(sent->action == action);
    }
};

} // namespace

TEST_CASE("Settings profiles: mixed category and field selections reach Apply only after confirmation") {
    ProfilesDialog ui;
    ui.category(ProfileGroup::Audio, "##category");
    ui.category(ProfileGroup::Layout, "fields");
    ui.category(ProfileGroup::Layout, "##setting", 1);
    ui.footer("Apply selected");
    CHECK_FALSE(ui.sent);
    ui.footer("Cancel");
    CHECK_FALSE(ui.sent);
    ui.footer("Apply selected");
    ui.footer("Confirm apply");
    ui.expect(Action::Apply);
    CHECK(ui.sent->ids == ProfileSelection{"scale"});
}

TEST_CASE("Settings profiles: a preview error preserves the selected subset") {
    ProfilesDialog ui;
    ui.category(ProfileGroup::Layout, "##category");
    ui.view.error = true;
    ui.view.message = "Settings changed.";
    ui.open();
    ui.footer("Apply selected");
    ui.footer("Confirm apply");
    ui.expect(Action::Apply);
    CHECK(ui.sent->ids == ProfileSelection{"music"});
}

TEST_CASE("Settings profiles: source selection and character copy use the chosen source") {
    ProfilesDialog ui;
    ui.choose("profiles", 1, "Solo play");
    ui.expect(Action::SelectProfile);
    CHECK(ui.sent->text == "Solo play");
    ui.choose("characters", 1, "Cleric");
    ui.expect(Action::SelectCharacter);
    CHECK(ui.sent->index == 1);
    ui.view.source = Source::Character;
    ui.view.name = "Cleric";
    ui.open();
    ui.edit("Select all");
    ui.footer("Copy selected");
    ui.footer("Confirm apply");
    CHECK_FALSE(ui.sent);
    ui.category(ProfileGroup::Audio, "##category");
    ui.footer("Copy selected");
    ui.footer("Confirm apply");
    ui.expect(Action::Apply);
    CHECK(ui.sent->ids == ProfileSelection{"music"});
}

TEST_CASE("Settings profiles: duplicate carries only the selection and never applies it") {
    ProfilesDialog ui;
    ui.category(ProfileGroup::Layout, "##category");
    ui.edit("Duplicate");
    ui.footer("Save profile");
    ui.expect(Action::Save);
    CHECK_FALSE(ui.sent->overwrite);
    CHECK(ui.sent->text == "Raid night copy");
    CHECK(ui.sent->ids == ProfileSelection{"music"});
}

TEST_CASE("Settings profiles: save the current character or reuse just the selected keys") {
    ProfilesDialog ui;
    ui.activate(ProfilesDialog::window()->DC.ChildWindows[0]->GetID("+ New profile"));
    ui.expect(Action::Current);
    ui.view.source = Source::Current;
    ui.view.name.clear();
    ui.open();
    ui.category(ProfileGroup::Layout, "##category");
    SUBCASE("New profile") {
        ui.enter("##name", "Sounds");
        ui.footer("Save profile");
        ui.expect(Action::Save);
        CHECK(ui.sent->text == "Sounds");
    }
    SUBCASE("New quick group") {
        ui.edit("Save group");
        ui.enter("##group-name", "Volumes");
        ui.footer("Save quick group");
        ui.expect(Action::SaveGroup);
        CHECK(ui.sent->text == "Volumes");
    }
    CHECK_FALSE(ui.sent->overwrite);
    CHECK(ui.sent->ids == ProfileSelection{"music"});
}

TEST_CASE("Settings profiles: quick groups match by ID and give an empty result if the setting is absent") {
    ProfilesDialog ui;
    SUBCASE("No matching settings") {
        ui.view.preferences.groups[0].ids = {"missing"};
        ui.open();
    }
    SUBCASE("Present") {}
    ui.edit("##quick");
    REQUIRE(GImGui->OpenPopupStack.Size == 1);
    auto* list = GImGui->OpenPopupStack[0].Window;
    REQUIRE(list);
    ui.activate(ImHashStr("Sound", 0, list->GetID("Sound")));
    ui.footer("Apply selected");
    ui.footer("Confirm apply");
    if (ui.view.preferences.groups[0].ids.front() == "missing") CHECK_FALSE(ui.sent);
    else {
        ui.expect(Action::Apply);
        CHECK(ui.sent->ids == ProfileSelection{"music"});
    }
}

TEST_CASE("Settings profiles: sharing filters out local fields and copies only on request") {
    ProfilesDialog ui;
    SUBCASE("Saved profile") {}
    SUBCASE("Current settings can be shared without naming or saving a profile") {
        ui.view.source = Source::Current;
        ui.view.name.clear();
        ui.open();
    }
    ui.edit("Share");
    ui.footer("Create code");
    ui.expect(Action::Share);
    CHECK((ui.sent->ids == ProfileSelection{"scale", "music"}));
    ui.view.code = "HSP1:" + std::string(1000, 'a');
    ui.open();
    CHECK(ui.clipboard.empty());
    ui.footer("Copy code");
    CHECK(ui.clipboard == ui.view.code);
    CHECK_FALSE(ui.sent);
}

TEST_CASE("Settings profiles: imported code can be previewed and saved but never applied directly") {
    ProfilesDialog ui;
    ui.edit("Import");
    ui.clipboard.assign(kMaxSettingsProfileCode + 1, 'x');
    ui.edit("Paste code");
    ui.footer("Preview import");
    CHECK_FALSE(ui.sent);
    ui.clipboard = "test code";
    ui.edit("Paste code");
    ui.footer("Preview import");
    ui.expect(Action::PreviewCode);
    CHECK(ui.sent->text == "test code");

    ui.view.source = Source::Code;
    ui.view.name = "RAID NIGHT";
    ui.open();
    ui.edit("Share");
    ui.footer("Create code");
    CHECK_FALSE(ui.sent);
    ui.footer("Apply selected");
    CHECK_FALSE(ui.sent);
    ui.category(ProfileGroup::Layout, "##category");
    ui.footer("Save profile");
    CHECK_FALSE(ui.sent);
    ui.footer("Confirm overwrite");
    ui.expect(Action::Save);
    CHECK(ui.sent->overwrite);
    CHECK(ui.sent->ids == ProfileSelection{"music"});
}

TEST_CASE("Settings profiles: triggers apply only the reviewed fields and use the character event") {
    ProfilesDialog ui;
    ui.view.preferences.rules = {
        {ProfileEvent::JoinRaid, ProfileMode::Automatic, "Raid night", {"scale", "target"}, "snapshot"},
    };
    ui.open();
    ui.category(ProfileGroup::Layout, "##category");
    ui.edit("Triggers");
    SUBCASE("Automatic mode requires eligible settings") {
        ui.footer("Save trigger");
        ui.footer("Replace trigger");
        CHECK_FALSE(ui.sent);
        ui.edit("Keep automatic settings only");
        ui.footer("Save trigger");
        CHECK_FALSE(ui.sent);
        ui.footer("Replace trigger");
        ui.expect(Action::SaveRule);
        CHECK(ui.sent->event == ProfileEvent::JoinRaid);
        CHECK(ui.sent->mode == ProfileMode::Automatic);
        CHECK(ui.sent->overwrite);
        CHECK(ui.sent->ids == ProfileSelection{"scale"});
    }
    SUBCASE("Cancel restores the settings selection") {
        ui.footer("Cancel");
        ui.footer("Apply selected");
        ui.footer("Confirm apply");
        ui.expect(Action::Apply);
        CHECK(ui.sent->ids == ProfileSelection{"music"});
    }
    SUBCASE("Delete requires confirmation") {
        ui.edit("Delete trigger");
        CHECK_FALSE(ui.sent);
        ui.footer("Confirm delete");
        ui.expect(Action::RemoveRule);
        CHECK(ui.sent->event == ProfileEvent::JoinRaid);
    }
}

TEST_CASE("Settings profiles: a new trigger asks by default and a saved one can be tested") {
    ProfilesDialog ui;
    ui.edit("Triggers");
    ui.footer("Save trigger");
    ui.expect(Action::SaveRule);
    CHECK(ui.sent->mode == ProfileMode::Ask);
    CHECK(ui.sent->event == ProfileEvent::Login);
    CHECK_FALSE(ui.sent->overwrite);

    ui.view.preferences.rules = {
        {ProfileEvent::LeaveRaid, ProfileMode::Paused, "Solo play", {"target"}, "first"},
        {ProfileEvent::JoinRaid, ProfileMode::Ask, "Raid night", {"scale"}, "second"},
    };
    ui.open();
    ui.edit("Triggers");
    ui.edit("Test saved trigger");
    ui.expect(Action::TestRule);
    CHECK(ui.sent->index == 1);
}

TEST_CASE("Settings profiles: undo, removal and a trigger prompt are distinct operations") {
    ProfilesDialog ui;
    SUBCASE("Undo") {
        ui.footer("Undo");
        CHECK_FALSE(ui.sent);
        ui.footer("Confirm undo");
        ui.expect(Action::Undo);
    }
    SUBCASE("Delete") {
        ui.edit("Delete");
        CHECK_FALSE(ui.sent);
        ui.footer("Confirm delete");
        ui.expect(Action::Remove);
        CHECK(ui.sent->text == "Raid night");
    }
    SUBCASE("Skip") {
        ui.view.prompted = true;
        ui.open();
        ui.footer("Skip");
        CHECK_FALSE(ui.sent);
        CHECK_FALSE(ui.dialog.visible());
    }
    SUBCASE("Apply the requested trigger selection") {
        ui.view.prompted = true;
        ui.view.rows[1].selected = false;
        ui.open();
        ui.footer("Apply now");
        ui.expect(Action::Apply);
        CHECK((ui.sent->ids == ProfileSelection{"scale", "music"}));
    }
}
