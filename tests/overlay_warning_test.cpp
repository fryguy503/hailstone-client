#include <doctest/doctest.h>

#include "app/overlay_warning.h"
#include "core/config.h"
#include "platform/process.h"

using namespace hailstone;
using namespace hailstone::app;

TEST_CASE("Overlay warning: check only known loaded modules and group aliases") {
    CHECK(loaded_overlays([](const wchar_t* name) {
        return std::wstring_view(name) == L"amdvlk64.dll";
    }).empty());
    const auto names = loaded_overlays([](const wchar_t* name) {
        const std::wstring_view dll(name);
        return dll == L"RTSSVkLayer64.dll" || dll == L"RTSSHooks64.dll" || dll == L"SteamOverlayVulkanLayer64.dll"
            || dll == L"amdihk64.dll";
    });
    CHECK(names == "AMD Radeon overlay/capture, RivaTuner Statistics Server, Steam Overlay");
    CHECK_FALSE(platform::loaded_dll(L"hailstone-nonexistent-test-module.dll"));
#if defined(_WIN32)
    CHECK(platform::loaded_dll(L"KERNEL32.dll"));
#else
    CHECK(loaded_overlays(platform::loaded_dll).empty());
#endif
}

TEST_CASE("Tracy environment: line names build, GPU, validation and known tools") {
    CHECK(tracy_environment("0.1.0-test (abc1234)", "AMD Radeon RX 7900 XTX", true, "Steam Overlay")
          == "Hailstone environment: build 0.1.0-test (abc1234); GPU AMD Radeon RX 7900 XTX; "
             "validation on; overlays: Steam Overlay");
    CHECK(tracy_environment("0.1.0-test (abc1234)", "AMD Radeon RX 7900 XTX", false, "")
          == "Hailstone environment: build 0.1.0-test (abc1234); GPU AMD Radeon RX 7900 XTX; "
             "validation off; overlays: none");
    CHECK(tracy_environment("0.1.0-test (abc1234)", "AMD Radeon RX 7900 XTX", true)
          == "Hailstone environment: build 0.1.0-test (abc1234); GPU AMD Radeon RX 7900 XTX; "
             "validation on; overlays: none");
    CHECK(tracy_environment("0.1.0-test (abc1234)", "AMD Radeon RX 7900 XTX", false, "Steam Overlay")
          == "Hailstone environment: build 0.1.0-test (abc1234); GPU AMD Radeon RX 7900 XTX; "
             "validation off; overlays: Steam Overlay");
}

TEST_CASE("Overlay warning: interactive AMD launches respect a shared dismissal for the last list") {
    ClientOptions opts;
    CHECK(Config::is_shared_key(kDismissedOverlays));
    CHECK_FALSE(warn_about_overlays(opts, 0x1002, "", "Discord"));
    CHECK_FALSE(warn_about_overlays(opts, 0x10de, "Discord", ""));
    CHECK_FALSE(warn_about_overlays(opts, 0x1002, "Discord", "Discord"));
    CHECK(warn_about_overlays(opts, 0x1002, "Discord, Steam Overlay", "Discord"));
    CHECK(warn_about_overlays(opts, 0x1002, "Discord", ""));
    SUBCASE("box child") { opts.box_child = true; }
    SUBCASE("minimized") { opts.start_minimized = true; }
    SUBCASE("timed run") { opts.frames = 1; }
    SUBCASE("benchmark") { opts.bench_frames = 1; }
    SUBCASE("soak") { opts.soak = true; }
    SUBCASE("screenshot") { opts.screenshot = "frame.png"; }
    SUBCASE("automatic login") { opts.auto_user = "test"; }
    SUBCASE("saved account") { opts.account = "test"; }
    SUBCASE("launcher") { opts.login_launch.token_requested = true; }
    SUBCASE("input script") { opts.input_script = "test"; }
    SUBCASE("keys") { opts.auto_keys = "test"; }
    SUBCASE("commands") { opts.auto_commands = "test"; }
    CHECK_FALSE(warn_about_overlays(opts, 0x1002, "Discord", ""));
}
