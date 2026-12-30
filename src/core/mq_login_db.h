#pragma once

// Reads the login database of MacroQuest's AutoLogin (config/login.db, SQLite; Hailstone's own import, the original
// client has none). Its profile groups are what box sets are here (core/box_sets.h, ui/mq_import.h). The format is
// MacroQuest's own (its login library), schema version 8 or later (the one with profiles.sort_order):
//   settings        key, value: master_pass is the encoded Argon2id hash of the master password, absent without one
//   accounts        account, password (plain, or with a master password XORed with it), server_type (an EQ install)
//   characters      character, server (the world's short name), account_id
//   profile_groups  name, sort_order; profiles: group_id, character_id, sort_order, will_load
//   servers         short_name, long_name (as the login server listed it)
// MacroQuest keeps every name in lower case. The file is only ever read.

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hailstone {

struct MqLoginEntry {
    std::string account;
    std::string password; // as stored: mq_account_password() makes it readable
    std::string server;   // the world's short name
    std::string character;
    bool on = true; // will_load
};

struct MqLoginGroup {
    std::string name;
    std::vector<MqLoginEntry> entries; // in MacroQuest's order
};

struct MqLoginDb {
    std::vector<MqLoginGroup> groups;
    std::vector<std::pair<std::string, std::string>> servers; // short name, long name; a short name can have several
    std::string master_hash; // "" no master password: the passwords are stored as they are

    MqLoginDb() = default;
    MqLoginDb(MqLoginDb&&) = default;
    MqLoginDb& operator=(MqLoginDb&& other) noexcept; // wipes the passwords it replaces
    MqLoginDb(const MqLoginDb&) = delete;
    MqLoginDb& operator=(const MqLoginDb&) = delete;
    ~MqLoginDb(); // wipes the passwords

private:
    void wipe_passwords();
};

// The file's groups, or `error` for the player (empty when it was read). Reads the disk: not on the frame's thread.
struct MqLoginRead {
    MqLoginDb db;
    std::string error;
};
MqLoginRead read_mq_login_db(const std::filesystem::path& path);

// Whether `password` is the master password `hash` ("$argon2id$v=19$m=..,t=..,p=..$salt$hash") was made from. False
// too for a hash that is malformed or asks for more work than MacroQuest's settings ever would.
bool check_mq_master_password(std::string_view hash, std::string_view password);

// An account's password from what the file stores, with the checked master password ("" none). "" when the account
// has none that can be used.
std::string mq_account_password(std::string_view stored, std::string_view master);

} // namespace hailstone
