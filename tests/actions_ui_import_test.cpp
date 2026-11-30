#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>

#include "app/actions_ui.h"
#include "core/atomic_file.h"
#include "core/character_import_transaction.h"
#include "core/config.h"
#include "core/sha256.h"
#include "game/character_import.h"
#include "scratch_dir.h"

namespace {
using namespace hailstone;
namespace fs = std::filesystem;

constexpr std::string_view kOriginal = "# Previous settings\r\n[Other]\r\nKeep=123\r\n";
constexpr std::string_view kSocialCommand = "/example ${Target.Name}; raw=payload  ";
constexpr std::string_view kIncoming =
    "[Socials]\r\nPage1Button1Name=Ready\r\nPage1Button1Line1=/example ${Target.Name}; raw=payload  \r\n"
    "[HotButtons]\r\nPage1Button1=M087,@-1,123456789abcdef0,2443,Unresolved click\r\n";

struct ImportFixture {
    test::ScratchDir dir{"action_import"};
    Config config;
    fs::path target = fs::canonical(dir.path()) / "settings" / "hotbuttons.ini";
    std::unique_ptr<app::ActionsUi> actions = std::make_unique<app::ActionsUi>(config, dir.path() / "hailstone.ini");
};

std::string contents(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

TEST_CASE("Blind character imports reload the original actions without running them") {
    ImportFixture fixture;
    REQUIRE(write_file_atomic(fixture.target, kOriginal));
    fixture.actions->enter_zone(fixture.target);
    std::string error;
    REQUIRE_MESSAGE(fixture.actions->ready_for_import(error), error);
    const std::vector<CharacterImportInput> input{
        {{CharacterImportFileKind::Settings, "Source_world.ini"}, std::string(kIncoming)},
    };
    game::CharacterImportFiles current;
    for (const auto& path : game::character_import_destinations(input))
        REQUIRE_MESSAGE(read_character_import_target(fixture.target.parent_path() / path, current[path], error), error);
    const auto plan = game::plan_character_import(input, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 2);
    CHECK(contents(fixture.target) == kOriginal);
    const std::size_t selection[] = {0, 1};
    const auto selected = game::select_character_import(plan, current, selection, false, error);
    REQUIRE_MESSAGE(selected, error);
    const CharacterImportChange change{"hotbuttons.ini", fixture.target, current.at("hotbuttons.ini"),
                                       selected->at("hotbuttons.ini")};
    const auto backup = fixture.target.parent_path() / "import-backups";
    REQUIRE_MESSAGE(commit_character_import(backup, std::span(&change, 1), error), error);
    fixture.actions->reload_imported_actions();
    REQUIRE_MESSAGE(fixture.actions->ready_for_import(error), error);
    CHECK(fixture.actions->hot_buttons().social(0).name == "Ready");
    CHECK(fixture.actions->hot_buttons().social(0).lines[0] == kSocialCommand);
    CHECK(fixture.actions->hot_buttons().at(0, 0, 0).item_id == 2443);
    CHECK(fixture.actions->current_social() < 0);
    CHECK(fixture.actions->char_ini_string("Other", "Keep") == "123");

    const CharacterImportDestination resolve = [&](std::string_view id) -> std::optional<fs::path> {
        return id == "hotbuttons.ini" ? std::optional(fixture.target) : std::nullopt;
    };
    REQUIRE(has_character_import_backup(backup, resolve));
    REQUIRE_MESSAGE(restore_character_import(backup, resolve, error), error);
    fixture.actions->reload_imported_actions();
    CHECK(fixture.actions->hot_buttons().social(0).empty());
    CHECK(fixture.actions->hot_buttons().at(0, 0, 0).empty());
    CHECK(contents(fixture.target) == kOriginal);

    REQUIRE(write_file_atomic(fixture.target, kIncoming));
    fixture.actions->reload_imported_actions();
    REQUIRE(fixture.actions->set_hot_button_spec(0, 0, 1, "G9,@-1,0000000000000000,0,Inventory"));
    fixture.actions->save_character();
    CHECK(fixture.actions->char_ini_string("Socials", "Page1Button1Line1") == kSocialCommand);
    CHECK(fixture.actions->char_ini_string("HotButtons", "Page1Button1") == "M087,@-1,123456789abcdef0,2443,Unresolved click");
}

TEST_CASE("Character imports wait for unsaved actions and reject outside edits") {
    ImportFixture fixture;
    REQUIRE(write_file_atomic(fixture.target, kOriginal));
    fixture.actions->enter_zone(fixture.target);
    std::string error;
    REQUIRE_MESSAGE(fixture.actions->ready_for_import(error), error);
    SUBCASE("unsaved action") {
        REQUIRE(fixture.actions->set_hot_button_spec(0, 0, 1, "G9,@-1,0000000000000000,0,Inventory"));
        CHECK_FALSE(fixture.actions->ready_for_import(error));
        fixture.actions->save_character();
        error.clear();
        CHECK_MESSAGE(fixture.actions->ready_for_import(error), error);
    }
    SUBCASE("external edit") {
        REQUIRE(write_file_atomic(fixture.target, kIncoming));
        CHECK_FALSE(fixture.actions->ready_for_import(error));
        CHECK(contents(fixture.target) == kIncoming);
    }
}

TEST_CASE("Legacy character import backups still restore after upgrading") {
    ImportFixture fixture;
    REQUIRE(write_file_atomic(fixture.target, kIncoming));
    fixture.actions->enter_zone(fixture.target);
    const auto digest = to_hex(sha256(kIncoming));
    const auto backup = fixture.target.parent_path() / "import-backups" / (digest.substr(0, 24) + ".ini");
    REQUIRE(write_file_atomic(backup, "Hailstone character import 1\n" + digest + '\n' +
                              to_hex(sha256(kOriginal)) + '\n' + std::string(kOriginal)));
    REQUIRE(fixture.actions->has_legacy_import_backup());
    std::string error;
    REQUIRE_MESSAGE(fixture.actions->restore_legacy_import(error), error);
    CHECK(contents(fixture.target) == kOriginal);
    CHECK(fixture.actions->hot_buttons().social(0).empty());
}
} // namespace
