// hailstone_box: one character played without a window or GPU (app/box_app.h, docs/research/headless-boxes.md).

#include <cstdio>
#include <exception>
#include <string_view>
#include <vector>

#include "app/box_app.h"
#include "core/log.h"
#include "platform/process.h"
#include "platform/shared_library.h"

int main(int argc, char** argv) {
    using namespace hailstone;
    // Windows: no DLL from the current folder or PATH for what is loaded by name (platform/shared_library.h).
    platform::restrict_dll_search();
    // Started by a box set's launcher, its output went to NUL and its console window stayed black.
    platform::use_own_console_for_output();
    std::vector<std::string_view> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    const app::BoxOptions options = app::parse_box_args(args);
    if (options.console) platform::open_own_console();
    if (options.help) {
        if (!options.console) platform::attach_parent_console();
        std::fputs(app::box_usage(), stdout);
        return 0;
    }
    if (!options.error.empty()) {
        if (!options.console) platform::attach_parent_console();
        std::fprintf(stderr, "hailstone_box: %s\n\n%s", options.error.c_str(), app::box_usage());
        return 2;
    }
    try {
        return app::run_box(options);
    } catch (const std::exception& e) {
        log::error("box: {}", e.what());
        return 1;
    }
}
