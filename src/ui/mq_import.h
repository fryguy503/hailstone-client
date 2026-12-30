#pragma once

// The box set screen's "Import from MQ autologin" (Hailstone's own; docs/layout.md "Box sets"): a MacroQuest
// login.db (core/mq_login_db.h) read, its master password asked for when it has one, the player's choice of groups and
// worlds, then the import. The app opens the file picker and reads the file (ClientApp::update_mq_import); the rest is
// here, on the login view alone.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "core/mq_login_db.h"

namespace hailstone::ui {

struct LoginView;

struct MqImport {
    // Picking: the file picker is open; Reading: the file is read; Failed: error says why; Password: the master
    // password is asked for; Choose: the groups and worlds are shown, Import can go.
    enum class State { Picking, Reading, Failed, Password, Choose };
    struct Group {
        bool on = true;
        // As refresh_mq_import() works them out:
        std::string set;       // the box set it becomes ("" nothing of it can be imported)
        bool replaces = false; // that set is there already, from an import before
        std::size_t count = 0; // the characters that go in
        std::vector<std::string> left_out; // characters that do not, each with why
    };
    struct Server {
        std::string short_name;
        std::string long_name; // as MacroQuest saw it, in lower case ("" not known)
        std::string world;     // the world here ("" left out)
    };

    State state = State::Picking;
    std::string error; // Failed, or a wrong master password
    MqLoginDb db;
    std::string master;      // checked
    bool passwords = false;  // the accounts' passwords are readable, so they are imported
    std::vector<Group> groups; // beside db.groups
    std::vector<Server> servers;

    MqImport() = default;
    MqImport(const MqImport&) = delete;
    MqImport& operator=(const MqImport&) = delete;
    ~MqImport(); // wipes the master password
};

// The file was read: the next question, or Failed.
void begin_mq_import(LoginView& view, MqLoginRead read);
// The master password typed: false (with the error set) when it is wrong. skip: go on without the passwords.
bool unlock_mq_import(LoginView& view, std::string_view master);
void skip_mq_passwords(LoginView& view);
// The world here of one of MacroQuest's servers ("" leaves its characters out), and a group taken or left; false when
// it cannot be.
bool set_mq_import_world(LoginView& view, std::size_t server, std::string_view world);
bool set_mq_import_group(LoginView& view, std::size_t group, bool on);
// Works out again what each group becomes.
void refresh_mq_import(LoginView& view);
// Whether something would be imported.
bool mq_import_ready(const LoginView& view);
// Puts the chosen groups in the picked server's box sets, their accounts and characters in its saved accounts and
// the passwords in the keyring. A set whose name is taken gets "-imported", and replaces the one an earlier import
// left under that name. A password comes from the file only for an account that has none saved or whose saved one is
// from an import before (SavedAccount::password_imported): one the player gave Hailstone stays. Ends the import
// and says in box.status what was done; the caller saves the server and the sets. False when it could not go.
bool apply_mq_import(LoginView& view);

} // namespace hailstone::ui
