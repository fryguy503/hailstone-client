#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace hailstone::app {

// The native prompt only counts time while the same question is on screen. A pack taking
// over the prompt or a hidden interface leaves a gap in the ImGui frame numbers.
class PluginConsentDelay {
public:
    bool armed(std::uint32_t serial, int frame, std::chrono::steady_clock::time_point now) {
        if (serial_ != serial || (last_frame_ != frame && last_frame_ != frame - 1)) {
            serial_ = serial;
            shown_at_ = now;
        }
        last_frame_ = frame;
        return now - shown_at_ >= std::chrono::seconds(1);
    }

private:
    std::optional<std::uint32_t> serial_;
    int last_frame_ = 0;
    std::chrono::steady_clock::time_point shown_at_{};
};

} // namespace hailstone::app
