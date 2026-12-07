#include <doctest/doctest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "core/atomic_file.h"
#include "core/character_import_transaction.h"
#include "platform/shared_file.h"
#include "scratch_dir.h"

namespace fs = std::filesystem;
using namespace hailstone;

namespace {

struct Profile {
    test::ScratchDir scratch{"ini_migration"};
    fs::path root = fs::canonical(scratch.path());
    fs::path active = root / "active";
    fs::path backup = active / "import-backups";
    fs::path actions = active / "hotbuttons.ini";
    fs::path options = active / "options.ini";
    fs::path lua = active / "socials" / "social.lua";
    fs::path shared = root / "hailstone.ini";

    std::optional<fs::path> resolve(std::string_view id) const {
        if (id == "actions") return actions;
        if (id == "options") return options;
        if (id == "lua") return lua;
        if (id == "shared") return shared;
        return std::nullopt;
    }

    CharacterImportDestination destinations() const {
        return [this](std::string_view id) { return resolve(id); };
    }
};

} // namespace

TEST_CASE("INI import transaction distinguishes missing and empty files and restores original bytes") {
    Profile profile;
    REQUIRE(write_file_atomic(profile.actions, "old\r\n"));
    REQUIRE(write_file_atomic(profile.options, ""));
    REQUIRE(write_file_atomic(profile.lua, "return true"));
    const std::array changes{
        CharacterImportChange{"actions", profile.actions, "old\r\n", "new\n"},
        CharacterImportChange{"options", profile.options, "", "settings"},
        CharacterImportChange{"lua", profile.lua, "return true", std::nullopt},
        CharacterImportChange{"shared", profile.shared, std::nullopt, ""},
    };
    std::string error;
    CHECK_FALSE(character_import_has_history(profile.backup));
    REQUIRE(commit_character_import(profile.backup, changes, error));
    CHECK(error.empty());
    CHECK(read_text_file(profile.actions) == "new\n");
    CHECK(read_text_file(profile.options) == "settings");
    CHECK_FALSE(fs::exists(profile.lua));
    CHECK(read_text_file(profile.shared) == "");
    CHECK(character_import_has_history(profile.backup));
    CHECK(has_character_import_backup(profile.backup, profile.destinations()));

    std::vector<std::string> ids;
    REQUIRE(restore_character_import(profile.backup, profile.destinations(), error, &ids));
    const std::vector<std::string> expected_ids{"actions", "options", "lua", "shared"};
    CHECK(ids == expected_ids);
    CHECK(read_text_file(profile.actions) == "old\r\n");
    CHECK(read_text_file(profile.options) == "");
    CHECK(read_text_file(profile.lua) == "return true");
    CHECK_FALSE(fs::exists(profile.shared));
    CHECK_FALSE(has_character_import_backup(profile.backup, profile.destinations()));
}

TEST_CASE("INI import refuses stale preview, duplicate destinations and disallowed restore IDs") {
    Profile profile;
    REQUIRE(write_file_atomic(profile.actions, "old"));
    REQUIRE(write_file_atomic(profile.options, "old settings"));
    std::array changes{
        CharacterImportChange{"actions", profile.actions, "old", "new"},
        CharacterImportChange{"options", profile.options, "old settings", "new settings"},
    };
    std::string error;
    REQUIRE(write_file_atomic(profile.options, "edited after preview"));
    CHECK_FALSE(commit_character_import(profile.backup, changes, error));
    CHECK(read_text_file(profile.actions) == "old");
    CHECK_FALSE(character_import_has_history(profile.backup));
    REQUIRE(write_file_atomic(profile.options, "old settings"));

    auto duplicate = changes;
    duplicate[1].path = profile.actions;
    CHECK_FALSE(commit_character_import(profile.backup, duplicate, error));
    duplicate = changes;
    duplicate[1].id = "actions";
    CHECK_FALSE(commit_character_import(profile.backup, duplicate, error));

    REQUIRE(commit_character_import(profile.backup, changes, error));
    const auto only_actions = [&](std::string_view id) {
        return id == "actions" ? profile.resolve(id) : std::nullopt;
    };
    CHECK_FALSE(has_character_import_backup(profile.backup, only_actions));
    CHECK_FALSE(restore_character_import(profile.backup, only_actions, error));
    CHECK(read_text_file(profile.actions) == "new");
    CHECK(read_text_file(profile.options) == "new settings");
    REQUIRE(write_file_atomic(profile.options, "edited after import"));
    CHECK_FALSE(has_character_import_backup(profile.backup, profile.destinations()));
    CHECK_FALSE(restore_character_import(profile.backup, profile.destinations(), error));
    CHECK(read_text_file(profile.actions) == "new");
    CHECK(read_text_file(profile.options) == "edited after import");
}

TEST_CASE("INI import recovers an interrupted multi-file migration only from known revisions") {
    Profile profile;
    REQUIRE(write_file_atomic(profile.actions, "old"));
    const std::array changes{
        CharacterImportChange{"actions", profile.actions, "old", "new"},
        CharacterImportChange{"options", profile.options, std::nullopt, "new settings"},
        CharacterImportChange{"lua", profile.lua, std::nullopt, std::nullopt},
    };
    std::string error;
    REQUIRE(commit_character_import(profile.backup, changes, error));

    const auto pending = profile.backup / "migration-pending.hsbak";
    fs::rename(profile.backup / "migration-latest.hsbak", pending);
    REQUIRE(fs::remove(profile.options));
    REQUIRE(has_character_import_backup(profile.backup, profile.destinations()));

    // The Lua guard was checked at the commit and is not in the record: a script added since is left alone.
    REQUIRE(write_file_atomic(profile.lua, "lua added during the interruption"));
    REQUIRE(write_file_atomic(profile.options, "unrelated edit"));
    CHECK_FALSE(restore_character_import(profile.backup, profile.destinations(), error));
    CHECK(read_text_file(profile.actions) == "new");
    CHECK(read_text_file(profile.options) == "unrelated edit");
    CHECK(fs::exists(pending));
    REQUIRE(fs::remove(profile.options));
    REQUIRE(restore_character_import(profile.backup, profile.destinations(), error));
    CHECK(read_text_file(profile.actions) == "old");
    CHECK_FALSE(fs::exists(profile.options));
    CHECK(read_text_file(profile.lua) == "lua added during the interruption");
    CHECK_FALSE(fs::exists(pending));
}

TEST_CASE("INI import guards absent Lua files without writing or restoring them") {
    Profile profile;
    REQUIRE(write_file_atomic(profile.actions, "old"));
    REQUIRE(write_file_atomic(profile.options, "layout"));
    const std::array changes{
        CharacterImportChange{"actions", profile.actions, "old", "new"},
        CharacterImportChange{"lua", profile.lua, std::nullopt, std::nullopt},
        CharacterImportChange{"options", profile.options, "layout", "layout"},
    };
    std::string error;
    REQUIRE(write_file_atomic(profile.lua, "script added after preview"));
    CHECK_FALSE(commit_character_import(profile.backup, changes, error));
    CHECK(read_text_file(profile.actions) == "old");
    CHECK(read_text_file(profile.lua) == "script added after preview");
    REQUIRE(fs::remove(profile.lua));
    REQUIRE(commit_character_import(profile.backup, changes, error));
    CHECK_FALSE(fs::exists(profile.lua));
    REQUIRE(has_character_import_backup(profile.backup, profile.destinations()));

    // The guards are checked at the commit only: files the import did not write may change afterwards (a script
    // added, the layout saving itself) and Restore still puts back the ones it wrote, leaving those alone.
    REQUIRE(write_file_atomic(profile.lua, "script added after import"));
    REQUIRE(write_file_atomic(profile.options, "layout moved"));
    REQUIRE(has_character_import_backup(profile.backup, profile.destinations()));
    std::vector<std::string> ids;
    REQUIRE(restore_character_import(profile.backup, profile.destinations(), error, &ids));
    CHECK(ids == std::vector<std::string>{"actions"});
    CHECK(read_text_file(profile.actions) == "old");
    CHECK(read_text_file(profile.lua) == "script added after import");
    CHECK(read_text_file(profile.options) == "layout moved");
}

TEST_CASE("INI import rejects corrupt records and preserves old backups after a rejected retry") {
    Profile profile;
    REQUIRE(write_file_atomic(profile.actions, "old"));
    const std::array changes{CharacterImportChange{"actions", profile.actions, "old", "new"}};
    std::string error;
    REQUIRE(commit_character_import(profile.backup, changes, error));
    CHECK_FALSE(commit_character_import(profile.backup, changes, error));
    CHECK(has_character_import_backup(profile.backup, profile.destinations()));
    const auto latest = profile.backup / "migration-latest.hsbak";
    auto bytes = read_text_file(latest);
    REQUIRE(bytes);
    bytes->back() ^= 1;
    REQUIRE(write_file_atomic(latest, *bytes));
    CHECK(character_import_has_history(profile.backup));
    CHECK_FALSE(has_character_import_backup(profile.backup, profile.destinations()));
    CHECK_FALSE(restore_character_import(profile.backup, profile.destinations(), error));
    CHECK(read_text_file(profile.actions) == "new");
}

TEST_CASE("INI import target snapshots reject links and distinguish absent parents") {
    Profile profile;
    std::optional<std::string> bytes = "previous";
    std::string error;
    REQUIRE(read_character_import_target(profile.actions, bytes, error));
    CHECK_FALSE(bytes);
    CHECK_FALSE(fs::exists(profile.active));
    REQUIRE(write_file_atomic(profile.actions, ""));
    REQUIRE(read_character_import_target(profile.actions, bytes, error));
    CHECK(bytes == "");
    CHECK_FALSE(read_character_import_target(profile.active, bytes, error));
    CHECK_FALSE(read_character_import_target(profile.root / "active" / ".." / "hailstone.ini", bytes, error));

    REQUIRE(write_file_atomic(profile.shared, "unchanged"));
    std::error_code ec;
    fs::create_hard_link(profile.shared, profile.options, ec);
    if (!ec) {
        CHECK_FALSE(read_character_import_target(profile.options, bytes, error));
        CHECK_FALSE(read_character_import_target(profile.shared, bytes, error));
        REQUIRE(fs::remove(profile.options));
    }
    // Under Wine a link can be made that is_symlink does not take for one (docs/ci.md): nothing to check then.
    fs::create_symlink(profile.shared, profile.options, ec);
    if (!ec && fs::is_symlink(profile.options)) CHECK_FALSE(read_character_import_target(profile.options, bytes, error));
    fs::create_directory_symlink(profile.active, profile.root / "redirect", ec);
    if (!ec && fs::is_symlink(profile.root / "redirect"))
        CHECK_FALSE(read_character_import_target(profile.root / "redirect" / "hotbuttons.ini", bytes, error));
    CHECK(read_text_file(profile.shared) == "unchanged");
}

TEST_CASE("INI import commit respects the character backup lock") {
    Profile profile;
    REQUIRE(write_file_atomic(profile.actions, "old"));
    fs::create_directory(profile.backup);
    const auto lock = platform::ScopedFileLock::try_acquire(profile.backup / "migration.lock",
        platform::FileLockMode::Exclusive, platform::LockFolder::Ordinary);
    REQUIRE(lock);
    const std::array changes{CharacterImportChange{"actions", profile.actions, "old", "new"}};
    std::string error;
    CHECK_FALSE(commit_character_import(profile.backup, changes, error));
    CHECK(read_text_file(profile.actions) == "old");
    CHECK_FALSE(character_import_has_history(profile.backup));
}

#ifdef _WIN32
TEST_CASE("INI import rolls back files already written when a later replace fails") {
    Profile profile;
    REQUIRE(write_file_atomic(profile.actions, "old"));
    REQUIRE(write_file_atomic(profile.options, "locked"));
    const std::array changes{
        CharacterImportChange{"actions", profile.actions, "old", "new"},
        CharacterImportChange{"options", profile.options, "locked", "updated"},
    };
    std::string error;
    {
        std::ifstream open_options(profile.options, std::ios::binary);
        REQUIRE(open_options);
        CHECK_FALSE(commit_character_import(profile.backup, changes, error));
        CHECK(error.find("original settings were retained") != std::string::npos);
        CHECK(read_text_file(profile.actions) == "old");
        CHECK(read_text_file(profile.options) == "locked");
        CHECK_FALSE(character_import_has_history(profile.backup));
    }
    REQUIRE(commit_character_import(profile.backup, changes, error));
    CHECK(read_text_file(profile.actions) == "new");
    CHECK(read_text_file(profile.options) == "updated");
}
#endif
