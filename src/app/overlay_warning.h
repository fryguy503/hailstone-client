#pragma once

#include "app/client_app.h"

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace hailstone::app {

inline constexpr std::string_view kDismissedOverlays = "display.dismissed_overlays";

// A Vulkan layer can be installed without loading, and loaded without drawing anything.
// Check only known DLL names in our process. Keep one label per tool in a stable order
// so a second DLL from the same tool doesn't bring back a dismissed warning.
inline std::string loaded_overlays(bool (*loaded)(const wchar_t*)) {
    static constexpr struct {
        const char* label;
        const wchar_t* module;
        const wchar_t* alternate;
    } tools[] = {
        {"AMD Radeon overlay/capture", L"amdihk64.dll", L"amddvr64.dll"},
        {"Discord", L"DiscordHook64.dll", L"DiscordOverlay.dll"},
        {"OBS-compatible capture", L"graphics-hook64.dll", L"obs-vulkan64.dll"},
        {"RivaTuner Statistics Server", L"RTSSHooks64.dll", L"RTSSVkLayer64.dll"},
        {"Steam Overlay", L"GameOverlayRenderer64.dll", L"SteamOverlayVulkanLayer64.dll"},
    };
    std::string names;
    for (const auto& tool : tools) {
        if (!loaded(tool.module) && !loaded(tool.alternate)) continue;
        if (!names.empty()) names += ", ";
        names += tool.label;
    }
    return names;
}

// The environment a .tracy trace was made in, as one message: the layers loaded are the known tools'
// names only (never an enumeration of the driver's layers).
inline std::string tracy_environment(std::string_view build, std::string_view gpu, bool validation,
                                     std::string_view overlays = {}) {
    return std::format("Hailstone environment: build {}; GPU {}; validation {}; overlays: {}", build, gpu,
                       validation ? "on" : "off", overlays.empty() ? "none" : overlays);
}

inline bool warn_about_overlays(const ClientOptions& opts, std::uint32_t vendor, std::string_view loaded,
                                std::string_view dismissed) {
    return vendor == 0x1002 && !loaded.empty() && loaded != dismissed && !opts.box_child && !opts.start_minimized
        && !opts.frames && !opts.bench_frames && !opts.soak && opts.screenshot.empty() && opts.auto_user.empty()
        && opts.account.empty() && !opts.login_launch.token_requested && opts.input_script.empty()
        && opts.auto_keys.empty() && opts.auto_commands.empty();
}

} // namespace hailstone::app
