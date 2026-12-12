// Stand-in for the quitting Windows client and the next starts in updater_test.cpp. Run only from the test copy.
#include <string_view>

#include <SDL3/SDL_version.h>

#include "app/update_install.h"
#include "platform/executable_path.h"

int main(int argc, char** argv) {
    const auto exe = hailstone::platform::process_executable_path();
    if (argc != 2 || !exe || exe->filename() != "hailstone.exe" || !SDL_GetVersion()) return 1;
    const auto dir = exe->parent_path();
    if (!std::filesystem::is_regular_file(dir / "update-probe.fixture")) return 2;

    const std::string_view step(argv[1]);
    using namespace hailstone::app;
    if (step == "install") return install_staged_update(dir, "0.1.0").ok ? 0 : 3;
    if (step == "restored") {
        const auto note = update_at_start(dir, "0.1.0");
        return !note.restart && !note.message.empty() && note.running_claim ? 0 : 4;
    }
    const auto note = update_at_start(dir, "0.2.0");
    if (!note.running_claim) return 5;
    if (step == "rollback") return note.restart ? 0 : 6;
    if (note.restart) return 7;
    if (step == "login") return update_started_fine(dir, "0.2.0") ? 0 : 8;
    // Exit without reaching the login screen to exercise the failed-start counter.
    return step == "early-exit" ? 0 : 9;
}
