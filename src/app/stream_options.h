#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "core/config.h"

namespace hailstone::app {

// One output per main client. A saved choice survives a run with another renderer or a box child.
struct StreamOptions {
    bool supported = false;
    bool enabled = false;
    bool vitals = true;
    int fps = 30;
    int resolution = 720;

    // The UI uses combo indices. Save the frame rate and resolution cap (0 for native) themselves.
    static constexpr std::array rates{15, 30, 60};
    static constexpr std::array resolutions{720, 1080, 0};

    static StreamOptions load(const Config& config, std::string_view active_renderer, bool box_child) {
        StreamOptions options;
        options.supported = active_renderer == "vulkan" && !box_child;
        options.enabled = options.supported && config.get_bool("streamer.enabled", false);
        options.vitals = config.get_bool("streamer.vitals", true);
        const int saved = config.get_int("streamer.fps", options.fps);
        for (int rate : rates)
            if (rate == saved) options.fps = rate;
        const int cap = config.get_int("streamer.resolution", options.resolution);
        for (int height : resolutions)
            if (height == cap) options.resolution = height;
        return options;
    }

    std::optional<int> option(std::string_view name) const {
        if (name == "streamer_supported") return supported ? 1 : 0;
        if (!supported) return std::nullopt;
        if (name == "streamer_mode") return enabled ? 1 : 0;
        if (name == "streamer_vitals") return vitals ? 1 : 0;
        if (name == "streamer_fps") {
            for (std::size_t i = 0; i < rates.size(); ++i)
                if (rates[i] == fps) return static_cast<int>(i);
        } else if (name == "streamer_resolution") {
            for (std::size_t i = 0; i < resolutions.size(); ++i)
                if (resolutions[i] == resolution) return static_cast<int>(i);
        }
        return std::nullopt;
    }

    bool set(Config& config, std::string_view name, int value) {
        if (!supported) return false;
        if (name == "streamer_fps") {
            if (value < 0 || static_cast<std::size_t>(value) >= rates.size()) return false;
            fps = rates[static_cast<std::size_t>(value)];
            config.set_int("streamer.fps", fps);
        } else if (name == "streamer_resolution") {
            if (value < 0 || static_cast<std::size_t>(value) >= resolutions.size()) return false;
            resolution = resolutions[static_cast<std::size_t>(value)];
            config.set_int("streamer.resolution", resolution);
        } else if (name == "streamer_mode") {
            enabled = value != 0;
            config.set_bool("streamer.enabled", enabled);
        } else if (name == "streamer_vitals") {
            vitals = value != 0;
            config.set_bool("streamer.vitals", vitals);
        } else {
            return false;
        }
        return true;
    }
};

} // namespace hailstone::app
