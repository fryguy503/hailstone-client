#include <doctest/doctest.h>

#include <memory>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>

#include "app/character_import_ui.h"

namespace {

using hailstone::app::CharacterImportUi;

struct ImportDialog {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context{ImGui::CreateContext(), ImGui::DestroyContext};
    CharacterImportUi dialog;
    int previews = 0;
    int applications = 0;
    int restores = 0;
    CharacterImportUi::Selection selection;
    std::vector<CharacterImportUi::Row> rows{
        {"character_world.ini", "Social page 1, slot 1", "/example New", "/say Current", CharacterImportUi::Outcome::Replace},
        {"character_world.ini", "Social page 1, slot 2", "/example New", {}, CharacterImportUi::Outcome::Add},
        {"eqclient.ini", "[Other] Example", "unknown", {}, CharacterImportUi::Outcome::Preserve},
        {"eqclient.ini", "[Options] Example", "0", "0", CharacterImportUi::Outcome::Match},
    };

    CharacterImportUi::Callbacks callbacks{
        [this](const CharacterImportUi::Choice& choice) {
            ++previews;
            CHECK(choice.source == 0);
            return CharacterImportUi::Preview{rows, {}};
        },
        [this](const CharacterImportUi::Selection& selected) {
            ++applications;
            selection = selected;
            return CharacterImportUi::Result{true, "Imported settings.", true};
        },
        [this] {
            ++restores;
            return CharacterImportUi::Result{true, "Restored the previous settings.", false};
        },
    };

    ImportDialog() {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(800.0f, 600.0f);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        dialog.open("Current character", {{"Source character", {{"character_world.ini", "Character settings"},
                                                                {"eqclient.ini", "Shared settings"}}}});
        frame();
        frame();
    }

    void frame() {
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        dialog.draw(callbacks);
        ImGui::Render();
    }

    static ImGuiWindow* window() {
        auto* window = ImGui::FindWindowByName(CharacterImportUi::kWindowName);
        REQUIRE(window);
        return window;
    }

    static ImGuiWindow* body() {
        auto* parent = window();
        REQUIRE(parent->DC.ChildWindows.Size == 1);
        return parent->DC.ChildWindows[0];
    }

    void activate(ImGuiID id) {
        ImGui::ActivateItemByID(id);
        frame();
        frame();
    }

    void activate(const char* label) { activate(window()->GetID(label)); }

    void toggle_file(int first) {
        activate(ImHashStr("##include-file", 0, body()->GetID(first)));
    }

    void toggle_expansion(int first) {
        activate(ImHashStr("file-settings", 0, body()->GetID(first)));
    }

    void toggle_row(int first, int index) {
        const auto table = ImHashStr("##import-preview", 0, body()->GetID(first));
        const auto row = ImHashData(&index, sizeof(index), table);
        activate(ImHashStr("##include-setting", 0, row));
    }
};

} // namespace

TEST_CASE("Character import dialog includes every row and asks before overwriting or restoring") {
    ImportDialog ui;
    CHECK(ui.dialog.visible());
    ui.activate("Preview import");
    REQUIRE(ui.previews == 1);
    CHECK(ui.applications == 0);
    ui.activate("Review overwrites");
    CHECK(ui.applications == 0);
    ui.activate("Confirm overwrite and import");
    REQUIRE(ui.applications == 1);
    CHECK(ui.selection.overwrite);
    CHECK((ui.selection.rows == std::vector<std::size_t>{0, 1, 2, 3}));

    ui.activate("Restore backup");
    CHECK(ui.restores == 0);
    ui.activate("Confirm restore");
    CHECK(ui.restores == 1);
    ui.activate("Close");
    CHECK_FALSE(ui.dialog.visible());
}

TEST_CASE("Character import dialog applies only selected rows and files") {
    ImportDialog ui;
    ui.activate("Preview import");
    REQUIRE(ui.previews == 1);
    ui.activate("Review overwrites");
    CHECK(ui.applications == 0);
    ui.activate("Back to preview");
    ui.toggle_row(0, 0);
    ui.toggle_file(2);
    ui.activate("Apply import");
    REQUIRE(ui.applications == 1);
    CHECK_FALSE(ui.selection.overwrite);
    CHECK((ui.selection.rows == std::vector<std::size_t>{1}));
}

TEST_CASE("Character import dialog asks before overwriting from Import all") {
    ImportDialog ui;
    ui.activate("Import all");
    REQUIRE(ui.previews == 1);
    CHECK(ui.applications == 0);
    ui.activate("Confirm overwrite and import");
    REQUIRE(ui.applications == 1);
    CHECK(ui.selection.overwrite);
    CHECK((ui.selection.rows == std::vector<std::size_t>{0, 1, 2, 3}));
}

TEST_CASE("Character import dialog keeps file expansion when returning from overwrite review") {
    ImportDialog ui;
    ui.activate("Preview import");
    ui.toggle_row(2, 2); // The second file starts collapsed, so this setting stays selected.
    ui.toggle_expansion(2);
    ui.activate("Review overwrites");
    ui.activate("Back to preview");
    ui.toggle_row(2, 3);
    ui.activate("Review overwrites");
    ui.activate("Confirm overwrite and import");
    REQUIRE(ui.applications == 1);
    CHECK((ui.selection.rows == std::vector<std::size_t>{0, 1, 2}));
}

TEST_CASE("Character import dialog imports conflict-free selections directly and ignores matches alone") {
    ImportDialog ui;
    SUBCASE("Import all applies additions and preserved entries in one step") {
        ui.rows.erase(ui.rows.begin());
        ui.activate("Import all");
        REQUIRE(ui.previews == 1);
        REQUIRE(ui.applications == 1);
        CHECK_FALSE(ui.selection.overwrite);
        CHECK((ui.selection.rows == std::vector<std::size_t>{0, 1, 2}));
    }
    SUBCASE("Only exact matches are selected") {
        ui.rows.erase(ui.rows.begin(), ui.rows.end() - 1);
        ui.activate("Import all");
        REQUIRE(ui.previews == 1);
        ui.activate("Apply import");
        CHECK(ui.applications == 0);
    }
}

TEST_CASE("Character import dialog disables apply when all settings are skipped") {
    ImportDialog ui;
    ui.activate("Preview import");
    ui.toggle_file(0);
    ui.toggle_file(2);
    ui.activate("Apply import");
    CHECK(ui.applications == 0);
}

TEST_CASE("Character import dialog draws only the preview rows in view") {
    ImportDialog ui;
    ui.rows.clear();
    for (int i = 0; i < 300; ++i) {
        // Every third value wraps, so the rows differ in height.
        std::string value = i % 3 == 0 ? std::string(200, 'x') + " " + std::string(200, 'y') : "1";
        ui.rows.push_back({"eqclient.ini", "[Options] Setting " + std::to_string(i), std::move(value), {},
                           CharacterImportUi::Outcome::Add});
    }
    ui.activate("Preview import");
    REQUIRE(ui.previews == 1);
    ui.frame();
    const float content = ImportDialog::body()->ContentSize.y;
    CHECK(content > ImportDialog::body()->Size.y * 4.0f);

    // A row far below the view is not drawn, so it cannot be toggled; the list keeps its height.
    ui.toggle_row(0, 299);
    CHECK(ImportDialog::body()->ContentSize.y == doctest::Approx(content).epsilon(0.001));

    ImGui::SetScrollY(ImportDialog::body(), ImportDialog::body()->ScrollMax.y);
    ui.frame();
    ui.frame();
    CHECK(ImportDialog::body()->ContentSize.y == doctest::Approx(content).epsilon(0.001));
    ui.toggle_row(0, 299);
    ui.activate("Apply import");
    REQUIRE(ui.applications == 1);
    CHECK(ui.selection.rows.size() == 299);
    CHECK(ui.selection.rows.back() == 298);
}
