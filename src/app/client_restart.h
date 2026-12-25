#pragma once

// Restarting the client for what only a start takes (the renderer, display.renderer): the new process's arguments,
// back into the world as the same character where it can log in again by itself, as a box set's window starts
// (app/box_launcher.h box_start_args: --server, --account and the password saved in the system keyring). Hailstone's
// own.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "core/path_utf8.h"

namespace hailstone::app {

// The login this client is playing, as a restart needs it.
struct RestartLogin {
    std::string server_id;       // the saved server's (ServerProfile::id); empty: a server given for this run alone
    std::string account;         // the account logged in with
    bool password_saved = false; // its password is in the system keyring (the account's Save password)
    bool ticket = false;         // logged in with a one-use launcher ticket, which cannot log in again
    std::string character;       // the character played; empty: not in the world
    std::string world;           // its world's name
};

// Where the restarted client comes back.
enum class RestartResume : std::uint8_t { LoginScreen, CharacterSelect, World };

inline RestartResume restart_resume(const RestartLogin& login) {
    if (login.ticket || login.server_id.empty() || login.account.empty() || !login.password_saved)
        return RestartResume::LoginScreen;
    return login.character.empty() || login.world.empty() ? RestartResume::CharacterSelect : RestartResume::World;
}

// The new process's arguments, `exe` first. The asset folders given for this run go again.
inline std::vector<std::string> restart_args(const std::filesystem::path& exe, const RestartLogin& login,
                                             const std::string& game_dir, const std::string& classic_dir) {
    std::vector<std::string> args{path_utf8(exe)};
    switch (restart_resume(login)) {
    case RestartResume::LoginScreen:
        if (!login.server_id.empty()) args.insert(args.end(), {"--server", login.server_id});
        break;
    case RestartResume::CharacterSelect:
        args.insert(args.end(), {"--server", login.server_id, "--account", login.account, "--no-enter"});
        break;
    case RestartResume::World:
        args.insert(args.end(), {"--server", login.server_id, "--account", login.account, "--world", login.world,
                                 "--character", login.character});
        break;
    }
    if (!game_dir.empty()) args.insert(args.end(), {"--game-dir", game_dir});
    if (!classic_dir.empty()) args.insert(args.end(), {"--classic-dir", classic_dir});
    return args;
}

} // namespace hailstone::app
