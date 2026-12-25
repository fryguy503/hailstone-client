#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "app/client_restart.h"

using namespace hailstone::app;

namespace {

bool has(const std::vector<std::string>& args, const std::string& flag, const std::string& value = {}) {
    const auto it = std::find(args.begin(), args.end(), flag);
    if (it == args.end()) return false;
    return value.empty() || (it + 1 != args.end() && *(it + 1) == value);
}

} // namespace

TEST_CASE("Client restart: back in the world where the account logs in again by itself") {
    RestartLogin login{"lazarus", "rekka", true, false, "Rekka", "Project Lazarus"};
    CHECK(restart_resume(login) == RestartResume::World);
    const auto args = restart_args("/opt/hailstone/hailstone", login, "/eq", "");
    REQUIRE(!args.empty());
    CHECK(args.front() == "/opt/hailstone/hailstone");
    CHECK(has(args, "--server", "lazarus"));
    CHECK(has(args, "--account", "rekka"));
    CHECK(has(args, "--world", "Project Lazarus"));
    CHECK(has(args, "--character", "Rekka"));
    CHECK(has(args, "--game-dir", "/eq"));
    CHECK_FALSE(has(args, "--classic-dir"));
    CHECK_FALSE(has(args, "--no-enter"));
    // Never a password or a ticket on the command line: the new process reads the saved password itself.
    CHECK_FALSE(has(args, "--password"));
    CHECK_FALSE(has(args, "--ticket"));

    login.character.clear();
    CHECK(restart_resume(login) == RestartResume::CharacterSelect);
    const auto select = restart_args("hailstone", login, "", "");
    CHECK(has(select, "--no-enter"));
    CHECK_FALSE(has(select, "--character"));
}

TEST_CASE("Client restart: the login screen where it cannot log in again") {
    RestartLogin login{"lazarus", "rekka", false, false, "Rekka", "Project Lazarus"};
    CHECK(restart_resume(login) == RestartResume::LoginScreen); // no saved password
    auto args = restart_args("hailstone", login, "", "");
    CHECK(has(args, "--server", "lazarus")); // the server picked, nothing more
    CHECK_FALSE(has(args, "--account"));
    CHECK_FALSE(has(args, "--character"));

    login.password_saved = true;
    login.ticket = true; // a launcher ticket logs in once
    CHECK(restart_resume(login) == RestartResume::LoginScreen);

    login.ticket = false;
    login.server_id.clear(); // a server given for that run alone
    CHECK(restart_resume(login) == RestartResume::LoginScreen);
    args = restart_args("hailstone", login, "", "/legends");
    CHECK_FALSE(has(args, "--server"));
    CHECK(has(args, "--classic-dir", "/legends"));
}
