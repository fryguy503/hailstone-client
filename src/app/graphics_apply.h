#pragma once

// Options > Graphics' Apply: the settings the renderer takes only when it is made (the MSAA sample count, the
// upscaler, the rendering quality set, ray-traced light) applied in the game. ClientApp::recover_device makes the
// renderer again as after a lost GPU device (docs/research/device-loss.md), but a requested Apply on a healthy device
// counts toward neither of its give-up limits. A real loss soon after an Apply puts the settings back as they were.
// Kept apart from client_app_internal.h so it is testable. Hailstone's own.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/anti_aliasing_option.h"
#include "app/addon_upscaler_policy.h"
#include "core/addon_switch.h"
#include "core/config.h"
#include "render/render_quality.h"
#include "render/temporal.h"

namespace hailstone::app {

// What the renderer is made with, from hailstone.ini (and the run's own overrides).
struct RestartGraphics {
    std::uint32_t msaa = 4; // display.msaa: samples per pixel
    render::RenderQuality quality;
    render::Upscaler upscaler = render::Upscaler::Fsr1;
    std::string provider; // External is a mode shared by every upscaler add-on.
    bool ray_light = false; // display.ray_light: asked for when the device is made (render::DeviceOptions)
    bool operator==(const RestartGraphics&) const = default;
};

// `off`: the player's add-on switches; an upscaler switched off is the renderer's fallback (upscaler_setting_when_on).
inline RestartGraphics restart_graphics(const Config& c, std::uint32_t max_msaa, const AddonSwitches& off = {}) {
    RestartGraphics g;
    g.msaa = static_cast<std::uint32_t>(std::clamp(c.get_int("display.msaa", kDefaultAntiAliasing.msaa_samples), 1, static_cast<int>(max_msaa)));
    std::array<int, render::quality_keys.size()> values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto key = render::quality_keys[i];
        values[i] = std::clamp(c.get_int("display." + std::string(key), 0), 0, render::quality_limit(key));
    }
    g.quality = render::quality_from_environment(render::render_quality(values));
    const auto setting = upscaler_setting_when_on(c.get_string("display.upscaler", "off"), off);
    g.upscaler = render::upscaler_from_setting(setting);
    if (g.upscaler == render::Upscaler::External) g.provider = setting;
    g.ray_light = c.get_bool("display.ray_light", false);
    return g;
}

// The keys behind RestartGraphics as saved, with display.smaa: the Anti-aliasing choice is the pair of them
// (app/anti_aliasing_option.h), so a failed Apply puts back the choice the player had, not only its sample count.
struct GraphicsSnapshot {
    std::vector<std::pair<std::string, std::optional<std::string>>> values; // a key, and its value or none
};

inline GraphicsSnapshot snapshot_graphics(const Config& c) {
    GraphicsSnapshot s;
    auto keep = [&](std::string key) {
        auto value = c.get(key);
        s.values.emplace_back(std::move(key), std::move(value));
    };
    for (const char* key : {"display.msaa", "display.smaa", "display.upscaler", "display.ray_light"}) keep(key);
    for (const auto key : render::quality_keys) keep("display." + std::string(key));
    return s;
}

inline void restore_graphics(Config& c, const GraphicsSnapshot& s) {
    for (const auto& [key, value] : s.values) {
        if (c.get(key) == value) continue; // leaves a key that did not change unwritten (and a run's override)
        if (value) c.set(key, *value);
        else c.erase(key);
    }
}

enum class GraphicsApply : std::uint8_t {
    None,         // the renderer runs with the saved settings
    Ready,        // Apply makes the renderer again with them
    NeedsRestart, // they wait for the next start (below)
};

// What a renderer module (Direct3D 12, OpenGL) takes of them: neither ray-traced light (the Vulkan device's) nor an
// upscaler add-on (the module has its own upscaling, by the mode).
inline RestartGraphics portable_graphics(RestartGraphics g) {
    g.ray_light = false;
    g.provider.clear();
    return g;
}

// What Apply can do with the saved settings against the running ones. An upscaler add-on is no exception: the
// renderer made again unloads the running one and loads the one display.upscaler names, from its first call
// (ClientApp::rebuild_device). Safe graphics (a second lost device soon after the first) wait for a restart:
// SceneOptions::limit_after_device_loss holds the sample count, the quality set and the upscaler down until then.
inline GraphicsApply graphics_apply_state(const RestartGraphics& running, const RestartGraphics& saved,
                                          bool safe_graphics) {
    if (saved == running) return GraphicsApply::None;
    return safe_graphics ? GraphicsApply::NeedsRestart : GraphicsApply::Ready;
}

// The settings as they were before the last Apply, while a lost device would still be blamed on it: a driver that
// cannot take the new ones (another sample count loses the device on some, Intel on Windows) would otherwise lose it
// again at every recovery and at every start.
class GraphicsApplyGuard {
public:
    using Clock = std::chrono::steady_clock;
    // From the end of the Apply's rebuild (the zone loaded again). A loss during that rebuild is within it too.
    static constexpr std::chrono::seconds kWindow{20};

    void begin(GraphicsSnapshot previous) {
        previous_ = std::move(previous);
        at_.reset();
    }
    bool rebuilding() const { return previous_ && !at_; }
    void completed(Clock::time_point at) { at_ = at; }
    // A lost device at `now`: the settings to go back to, once, when it is soon enough after the Apply.
    std::optional<GraphicsSnapshot> take_revert(Clock::time_point now) {
        std::optional<GraphicsSnapshot> previous = std::exchange(previous_, std::nullopt);
        if (previous && at_ && now - *at_ > kWindow) previous.reset();
        return previous;
    }

private:
    std::optional<GraphicsSnapshot> previous_;
    std::optional<Clock::time_point> at_;
};

enum class ApplyOutcome : std::uint8_t {
    Applied,
    Lost,   // the device was lost, or could not be made, on the way
    Undone, // the renderer cannot be made with the settings: the ones before are back
};

// An Apply's rebuild. `make` makes the renderer with the settings just applied; false: its device was lost. An error
// it throws (a pipeline the driver refuses) is those settings' doing and no reason to end the game: `undo` puts the
// ones before back and asks for the renderer again. With none to go back to it says false, and the error goes on.
template<class Make, class Undo>
ApplyOutcome apply_graphics(Make make, Undo undo) {
    try {
        return make() ? ApplyOutcome::Applied : ApplyOutcome::Lost;
    } catch (const std::exception& e) {
        if (!undo(std::string_view(e.what()))) throw;
        return ApplyOutcome::Undone;
    }
}

} // namespace hailstone::app
