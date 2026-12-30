// The import of MacroQuest's AutoLogin database (core/mq_login_db.h, ui/mq_import.h): the file, its master password,
// and what goes into the box sets, the accounts and the keyring.
#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>
#include <string>

#include <sqlite3.h>

#include "core/box_sets.h"
#include "core/config.h"
#include "core/mq_login_db.h"
#include "platform/credentials.h"
#include "scratch_dir.h"
#include "ui/dev_screens.h"
#include "ui/mq_import.h"

using namespace hailstone;

namespace {

// Argon2id (m=16, t=4, p=1: MacroQuest's settings) of "hunter2" with the salt "abcdefghijklmnop", made with Python's
// cryptography package.
constexpr const char* kHash = "$argon2id$v=19$m=16,t=4,p=1$YWJjZGVmZ2hpamtsbW5vcA$G/5zHq7oNUJerYRCvk5EYksQLp9quDvuP7rGEfWQb+w";

// MacroQuest's XorEncryptDecrypt, as its source has it.
std::string mq_xor(std::string s, const std::string& key) {
    std::size_t i = 0;
    for (char& c : s) c = static_cast<char>(c ^ key[++i % key.size()]);
    return s;
}

// A database with the tables as MacroQuest's schema version 9 has them.
struct MqFile {
    sqlite3* db = nullptr;
    explicit MqFile(const std::filesystem::path& path) {
        REQUIRE(sqlite3_open(path.string().c_str(), &db) == SQLITE_OK);
        exec(R"(
            CREATE TABLE settings (key text primary key, value text not null, description text);
            CREATE TABLE server_types (type text primary key, eq_path text not null);
            CREATE TABLE accounts (id integer primary key, account text not null, password text not null,
              server_type text default 'import' not null, unique(account, server_type));
            CREATE TABLE characters (id integer primary key, character text not null, server text not null,
              account_id integer not null, visible integer not null default 1, unique (character, server));
            CREATE TABLE profile_groups (id integer primary key, name text not null, eq_path text, sort_order integer,
              last_selected integer not null default 0, unique (name));
            CREATE TABLE profiles (id integer primary key, character_id integer not null, group_id integer not null,
              eq_path text, hotkey text, end_after_select integer, char_select_delay integer, custom_client_ini text,
              sort_order integer, will_load integer not null default 1, additional_eqgame_args text,
              sounds integer not null default 1, unique (character_id, group_id));
            CREATE TABLE servers (id integer primary key, short_name text, long_name text, last_seen text,
              unique (short_name, long_name));)");
    }
    ~MqFile() { sqlite3_close(db); }
    MqFile(const MqFile&) = delete;
    MqFile& operator=(const MqFile&) = delete;
    void exec(const std::string& sql) {
        char* error = nullptr;
        const int code = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error);
        INFO(std::string(error ? error : ""));
        REQUIRE(code == SQLITE_OK);
    }
    void account(int id, const std::string& name, const std::string& password) {
        sqlite3_stmt* s = nullptr;
        REQUIRE(sqlite3_prepare_v2(db, "INSERT INTO accounts (id, account, password) VALUES (?, ?, ?)", -1, &s, nullptr) ==
                SQLITE_OK);
        sqlite3_bind_int(s, 1, id);
        sqlite3_bind_text(s, 2, name.data(), static_cast<int>(name.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(s, 3, password.data(), static_cast<int>(password.size()), SQLITE_TRANSIENT);
        CHECK(sqlite3_step(s) == SQLITE_DONE);
        sqlite3_finalize(s);
    }
    // Two groups: "duo" (cleric then tank, out of row order), "raid" (tank, tank's alt on the same account, one on
    // another server).
    void fill(const std::string& master) {
        const auto pw = [&](const std::string& p) { return master.empty() ? p : mq_xor(p, master); };
        account(1, "acct1", pw("pw-one"));
        account(2, "acct2", pw("hunter2222")); // (longer than the key, with bytes that XOR to NUL)
        account(3, "acct3", pw("three"));
        exec(R"(INSERT INTO characters (id, character, server, account_id) VALUES
                  (1, 'tank', 'one', 1), (2, 'cleric', 'one', 2), (3, 'tankalt', 'one', 1), (4, 'far', 'two', 3);
                INSERT INTO profile_groups (id, name, sort_order) VALUES (1, 'raid', 2), (2, 'duo', 1);
                INSERT INTO profiles (character_id, group_id, sort_order, will_load) VALUES
                  (1, 1, 2, 1), (3, 1, 1, 0), (4, 1, 3, 1), (1, 2, 2, 0), (2, 2, 1, 1);
                INSERT INTO servers (short_name, long_name) VALUES ('one', 'world one'), ('two', 'elsewhere');)");
    }
};

// A login screen on a saved server, with a keyring and one world.
struct Screen {
    test::ScratchDir dir{"mq_import"};
    platform::MemoryCredentials keyring;
    Config config;
    ui::LoginView view;
    Screen() {
        view.credentials = &keyring;
        ui::load_login_settings(view, config, dir.path() / "servers");
        view.name = "Alpha";
        view.host = "play.example.org";
        view.port = 5998;
        view.remember = false;
        save();
        view.worlds = {"World One"};
    }
    void save() { REQUIRE(ui::store_login_settings(view, config)); }
    // Up to the choice of groups.
    ui::MqImport& open(const std::filesystem::path& file) {
        view.box.mq_import = std::make_shared<ui::MqImport>();
        ui::begin_mq_import(view, read_mq_login_db(file));
        return *view.box.mq_import;
    }
    SavedAccount& account(std::string_view name) {
        const auto a = std::find_if(view.accounts.begin(), view.accounts.end(),
                                    [&](const SavedAccount& s) { return s.username == name; });
        REQUIRE(a != view.accounts.end());
        return *a;
    }
    std::string password(std::string_view name) {
        return keyring.load("play.example.org:5998", name).value_or("(none)");
    }
};

} // namespace

TEST_CASE("MQ login.db: the master password is checked as argon2 made its hash") {
    CHECK(check_mq_master_password(kHash, "hunter2"));
    CHECK_FALSE(check_mq_master_password(kHash, "hunter3"));
    CHECK_FALSE(check_mq_master_password(kHash, ""));
    // argon2's own test vector (phc-winner-argon2)
    CHECK(check_mq_master_password("$argon2id$v=19$m=256,t=2,p=1$c29tZXNhbHQ$nf65EOgLrQMR/uIPnA4rEsF5h7TKyQwu9U1bMCHGi/4",
                                   "password"));
    // MacroQuest stores the closing NUL with it
    CHECK(check_mq_master_password(std::string(kHash) + '\0', "hunter2"));
    // malformed, or more work than a login.db ever asks for
    for (const char* bad : {"", "hunter2", "$argon2id$v=19$m=16,t=4,p=1$", "$argon2id$v=19$m=16,t=4,p=1$YWJj$!!",
                            "$argon2id$v=19$m=4,t=4,p=1$YWJjZGVmZ2hpamtsbW5vcA$AAAAAAAAAAA",
                            "$argon2id$v=19$m=4000000,t=4,p=1$YWJjZGVmZ2hpamtsbW5vcA$AAAAAAAAAAA",
                            "$argon2id$v=19$m=16,t=4,p=0$YWJjZGVmZ2hpamtsbW5vcA$AAAAAAAAAAA",
                            "$argon2id$v=19$m=16,t=99999,p=1$YWJjZGVmZ2hpamtsbW5vcA$AAAAAAAAAAA"})
        CHECK_FALSE(check_mq_master_password(bad, "hunter2"));
}

TEST_CASE("MQ login.db: an account's password comes back as it was typed") {
    CHECK(mq_account_password("plain", "") == "plain");
    CHECK(mq_account_password(mq_xor("s3cret pass", "hunter2"), "hunter2") == "s3cret pass");
    CHECK(mq_account_password(mq_xor("abc", "k"), "k") == "abc");
    CHECK(mq_account_password("", "hunter2").empty());
    CHECK(mq_account_password("invalid", "").empty()); // MacroQuest's own mark for none
    CHECK(mq_account_password(std::string("ab\x01"), "").empty()); // noise
}

TEST_CASE("MQ login.db: groups and characters are read in MacroQuest's order") {
    test::ScratchDir dir("mq_login_db");
    const auto path = dir.path() / "my logins #1%20" / "login.db"; // (a path a URI must escape)
    std::filesystem::create_directories(path.parent_path());
    {
        MqFile file(path);
        file.fill("hunter2");
        file.exec(std::string("INSERT INTO settings (key, value) VALUES ('master_pass', '") + kHash + "')");
    }
    const MqLoginRead read = read_mq_login_db(path);
    CHECK(read.error == "");
    CHECK(read.db.master_hash == kHash);
    REQUIRE(read.db.groups.size() == 2);
    CHECK(read.db.groups[0].name == "duo");
    REQUIRE(read.db.groups[0].entries.size() == 2);
    CHECK(read.db.groups[0].entries[0].character == "cleric");
    CHECK(read.db.groups[0].entries[0].on);
    CHECK(mq_account_password(read.db.groups[0].entries[0].password, "hunter2") == "hunter2222");
    CHECK_FALSE(read.db.groups[0].entries[1].on);
    REQUIRE(read.db.groups[1].entries.size() == 3);
    CHECK(read.db.groups[1].entries[0].character == "tankalt");
    CHECK(read.db.servers.size() == 2);
    // read as it is: nothing appears beside it
    CHECK(std::distance(std::filesystem::directory_iterator(path.parent_path()), {}) == 1);
}

TEST_CASE("MQ login.db: changes still in the WAL of a running MacroQuest are read") {
    test::ScratchDir dir("mq_login_wal");
    const auto path = dir.path() / "login.db";
    MqFile file(path);
    file.exec("PRAGMA journal_mode = WAL");
    file.fill("");
    const MqLoginRead read = read_mq_login_db(path);
    CHECK(read.error == "");
    CHECK(read.db.groups.size() == 2);
}

TEST_CASE("MQ login.db: one huge password in many profiles is refused, not copied into each") {
    test::ScratchDir dir("mq_import");
    const auto path = dir.path() / "login.db";
    {
        MqFile file(path);
        file.fill("");
        file.exec("UPDATE accounts SET password = printf('%.*c', 900000, 'x') WHERE id = 1;"
                  "WITH RECURSIVE n(i) AS (SELECT 100 UNION ALL SELECT i + 1 FROM n WHERE i < 140) "
                  "INSERT INTO characters (id, character, server, account_id) SELECT i, 'c' || i, 'one', 1 FROM n;"
                  "INSERT INTO profiles (character_id, group_id) SELECT id, 1 FROM characters WHERE id >= 100;");
    }
    const auto read = read_mq_login_db(path);
    CHECK(read.error.find("more characters than can be imported") != std::string::npos);
    CHECK(read.db.groups.empty());
}

TEST_CASE("MQ login.db: a file that is not one says so") {
    test::ScratchDir dir("mq_login_bad");
    CHECK_FALSE(read_mq_login_db(dir.path() / "none.db").error.empty());
    CHECK_FALSE(read_mq_login_db(dir.path()).error.empty());
    const auto text = dir.path() / "text.db";
    std::ofstream(text) << std::string(4096, 'x');
    CHECK(read_mq_login_db(text).error == "That file is not a MacroQuest login.db.");
    const auto empty = dir.path() / "empty.db";
    std::ofstream(empty).flush();
    CHECK(read_mq_login_db(empty).error == "That file is not a MacroQuest login.db.");
    const auto old = dir.path() / "old.db";
    {
        MqFile file(old);
        file.exec("ALTER TABLE profiles DROP COLUMN sort_order");
    }
    CHECK(read_mq_login_db(old).error.find("another version of MacroQuest") != std::string::npos);
    const auto bare = dir.path() / "bare.db";
    { MqFile file(bare); }
    CHECK(read_mq_login_db(bare).error == "That login.db has no profile groups to import.");
}

TEST_CASE("MQ import: groups become box sets, accounts and keyring passwords") {
    Screen s;
    const auto path = s.dir.path() / "login.db";
    {
        MqFile file(path);
        file.fill("hunter2");
        file.exec(std::string("INSERT INTO settings (key, value) VALUES ('master_pass', '") + kHash + "')");
    }
    ui::MqImport& m = s.open(path);
    CHECK(m.state == ui::MqImport::State::Password);
    CHECK_FALSE(ui::mq_import_ready(s.view));
    CHECK_FALSE(ui::unlock_mq_import(s.view, "wrong"));
    CHECK_FALSE(m.error.empty());
    REQUIRE(ui::unlock_mq_import(s.view, "hunter2"));
    CHECK(m.state == ui::MqImport::State::Choose);
    CHECK(m.passwords);
    // the world MacroQuest knows by its long name is matched, the other is not on this server
    REQUIRE(m.servers.size() == 2);
    CHECK(m.servers[0].world == "World One");
    CHECK(m.servers[1].world == "");
    // raid: the tank for its account (his alt is off), the one elsewhere left out
    REQUIRE(m.groups.size() == 2);
    CHECK(m.groups[0].set == "duo");
    CHECK(m.groups[1].count == 1);
    CHECK(m.groups[1].left_out.size() == 2);
    CHECK(ui::set_mq_import_world(s.view, 1, " Second World "));
    CHECK(m.servers[1].world == "Second World");
    CHECK(m.groups[1].count == 2);
    CHECK_FALSE(ui::set_mq_import_world(s.view, 1, "a|b"));
    CHECK(ui::set_mq_import_world(s.view, 1, ""));

    REQUIRE(ui::apply_mq_import(s.view));
    CHECK_FALSE(s.view.box.mq_import);
    CHECK_FALSE(s.view.box.status.is_error);
    const auto& sets = s.view.box.sets.sets;
    REQUIRE(sets.size() == 2);
    CHECK(s.view.box.selected == 0);
    CHECK(sets[0].name == "duo");
    REQUIRE(sets[0].entries.size() == 2);
    CHECK(sets[0].entries[0].username == "acct2");
    CHECK(sets[0].entries[0].character == "Cleric");
    CHECK(sets[0].entries[0].world == "World One");
    CHECK(sets[0].entries[0].on);
    CHECK_FALSE(sets[0].entries[1].on);
    REQUIRE(sets[1].entries.size() == 1);
    CHECK(sets[1].entries[0].character == "Tank");
    CHECK(s.view.accounts.size() == 2); // acct3 plays nowhere here
    CHECK(s.password("acct1") == "pw-one");
    CHECK(s.password("acct2") == "hunter2222");
    CHECK(s.account("acct1").characters.size() == 1);
    CHECK(s.account("acct1").characters[0].unchecked());
    // kept with the server: the mark, never the password
    s.save();
    const auto saved = load_profile(ui::selected_profile_id(s.view), s.view.servers_dir);
    REQUIRE(saved);
    REQUIRE(find_account(*saved, "acct1"));
    CHECK(find_account(*saved, "acct1")->save_password);
    CHECK(find_account(*saved, "acct1")->password_imported);
}

TEST_CASE("MQ import: a taken name gets -imported, and the next import replaces that set") {
    CHECK(imported_box_set_name("raid") == "raid-imported");
    CHECK(imported_box_set_name(std::string(64, 'x')).size() == kBoxMaxNameBytes);

    Screen s;
    const auto path = s.dir.path() / "login.db";
    {
        MqFile file(path);
        file.fill("");
    }
    BoxSet own;
    own.name = "Raid";
    own.entries.push_back({"mine", "World One", "Mine", "", true, false});
    s.view.box.sets.sets = {own};
    s.open(path);
    CHECK(s.view.box.mq_import->groups[1].set == "raid-imported");
    CHECK_FALSE(s.view.box.mq_import->groups[1].replaces);
    CHECK(ui::set_mq_import_group(s.view, 0, false)); // duo is left
    REQUIRE(ui::apply_mq_import(s.view));
    auto& sets = s.view.box.sets.sets;
    REQUIRE(sets.size() == 2);
    CHECK(sets[1].name == "raid-imported");
    sets[1].entries[0].tag = "gone";

    s.open(path);
    CHECK(ui::set_mq_import_group(s.view, 0, false));
    CHECK(s.view.box.mq_import->groups[1].set == "raid-imported");
    CHECK(s.view.box.mq_import->groups[1].replaces);
    REQUIRE(ui::apply_mq_import(s.view));
    REQUIRE(sets.size() == 2);
    CHECK(sets[0].name == "Raid"); // the player's own is never touched
    CHECK(sets[0].entries[0].username == "mine");
    CHECK(sets[1].entries[0].tag == "");
    CHECK(s.view.box.selected == 1);

    // a group whose own name is the one another needs: both are kept
    {
        MqFile file(s.dir.path() / "two.db");
        file.fill("");
        file.exec("UPDATE profile_groups SET name = 'raid-imported' WHERE name = 'duo'");
    }
    sets.erase(sets.begin() + 1);
    s.open(s.dir.path() / "two.db");
    REQUIRE(ui::apply_mq_import(s.view));
    REQUIRE(sets.size() == 3);
    CHECK(sets[1].name == "raid-imported");
    CHECK(sets[2].name == "raid-imported 2");
}

TEST_CASE("MQ import: a password the player gave Hailstone stays, an imported one is replaced") {
    Screen s;
    const auto path = s.dir.path() / "login.db";
    {
        MqFile file(path);
        file.fill("");
    }
    // acct1's own password, saved before
    s.view.accounts.push_back(SavedAccount{.username = "Acct1"});
    s.view.accounts[0].save_password = true;
    REQUIRE(s.keyring.save("play.example.org:5998", "Acct1", "mine"));
    s.open(path);
    REQUIRE(ui::apply_mq_import(s.view));
    CHECK(s.password("Acct1") == "mine");
    CHECK_FALSE(s.account("Acct1").password_imported);
    CHECK(s.view.box.status.text.find("kept for Acct1") != std::string::npos);
    CHECK(s.view.box.sets.sets[0].entries[1].username == "Acct1"); // as it is saved here
    CHECK(s.password("acct2") == "hunter2222");
    CHECK(s.account("acct2").password_imported);
    s.save();

    // acct2's changed in MacroQuest: replaced
    {
        sqlite3* db = nullptr;
        REQUIRE(sqlite3_open(path.string().c_str(), &db) == SQLITE_OK);
        CHECK(sqlite3_exec(db, "UPDATE accounts SET password = 'changed'", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
    }
    s.open(path);
    REQUIRE(ui::apply_mq_import(s.view));
    CHECK(s.password("Acct1") == "mine");
    CHECK(s.password("acct2") == "changed");
    s.save();

    // a login with the imported password leaves it imported; one typed over it is the player's own
    s.view.remember = true;
    ui::pick_account(s.view, "acct2");
    CHECK(s.view.password == "changed");
    s.save();
    CHECK(ui::save_login_password(s.view));
    CHECK(s.account("acct2").password_imported);
    s.view.password = "typed";
    s.save();
    CHECK(ui::save_login_password(s.view));
    CHECK_FALSE(s.account("acct2").password_imported);
    const auto saved = load_profile(ui::selected_profile_id(s.view), s.view.servers_dir);
    REQUIRE(saved);
    CHECK_FALSE(find_account(*saved, "acct2")->password_imported);
    s.open(path);
    REQUIRE(ui::apply_mq_import(s.view));
    CHECK(s.password("acct2") == "typed");
}

TEST_CASE("MQ import: without the master password, or a keyring, the sets come without passwords") {
    Screen s;
    const auto path = s.dir.path() / "login.db";
    {
        MqFile file(path);
        file.fill("hunter2");
        file.exec(std::string("INSERT INTO settings (key, value) VALUES ('master_pass', '") + kHash + "')");
    }
    s.open(path);
    ui::skip_mq_passwords(s.view);
    REQUIRE(ui::apply_mq_import(s.view));
    CHECK(s.keyring.size() == 0);
    CHECK_FALSE(s.account("acct1").save_password);
    CHECK(s.view.box.status.text.find("No password for") != std::string::npos);

    s.view.credentials = nullptr;
    s.open(path);
    REQUIRE(ui::unlock_mq_import(s.view, "hunter2"));
    REQUIRE(ui::apply_mq_import(s.view));
    CHECK_FALSE(s.account("acct1").save_password);

    // as many sets as a server keeps: nothing is imported, and it says why
    s.view.box.sets.sets.assign(kBoxMaxSets, {});
    for (std::size_t i = 0; i < kBoxMaxSets; ++i) s.view.box.sets.sets[i].name = "set " + std::to_string(i);
    s.open(path);
    ui::skip_mq_passwords(s.view);
    CHECK_FALSE(ui::apply_mq_import(s.view));
    REQUIRE(s.view.box.mq_import);
    CHECK_FALSE(s.view.box.mq_import->error.empty());
    CHECK(s.view.box.sets.sets.size() == kBoxMaxSets);
}

TEST_CASE("MQ import: a password saved through another server with this address stays") {
    Screen s;
    const auto path = s.dir.path() / "login.db";
    {
        MqFile file(path);
        file.fill("");
    }
    REQUIRE(s.keyring.save("play.example.org:5998", "acct1", "mine")); // (this server has no such account yet)
    s.open(path);
    REQUIRE(ui::apply_mq_import(s.view));
    CHECK(s.password("acct1") == "mine");
    CHECK(s.account("acct1").save_password);
    CHECK_FALSE(s.account("acct1").password_imported);
    CHECK(s.view.box.status.text.find("kept for acct1") != std::string::npos);
    CHECK(s.password("acct2") == "hunter2222");
}
