#pragma once

// When the GPU device is lost (docs/research/device-loss.md), what ClientApp::recover_device does: make the renderer
// again, make it again with the costlier upscaling switched off, or give up as the client did before recovery came.
// Kept apart from client_app_internal.h so it is testable. Hailstone's own.

#include <chrono>
#include <cstdint>
#include <optional>

namespace hailstone::app {

enum class DeviceLossAction : std::uint8_t {
    Recover,     // the first loss in a while
    RecoverSafe, // the second soon after: frame generation and the temporal and external upscalers off this session
    GiveUp,      // the third soon after: the client ends, as it did on any lost device before
};

class DeviceLossPolicy {
public:
    using Clock = std::chrono::steady_clock;
    // A loss this soon after the last one counts toward giving up.
    static constexpr std::chrono::seconds kWindow{30};
    // Making the device again: a try at once, then one a second for this long (a driver restarts after a GPU reset).
    static constexpr std::chrono::seconds kRetryInterval{1};
    static constexpr std::chrono::seconds kRetryFor{10};
    static constexpr int kTries = 1 + static_cast<int>(kRetryFor / kRetryInterval);

    // A loss at `now`.
    DeviceLossAction on_loss(Clock::time_point now) {
        streak_ = last_ && now - *last_ <= kWindow ? streak_ + 1 : 1;
        last_ = now;
        if (streak_ >= 3) return DeviceLossAction::GiveUp;
        return streak_ == 2 ? DeviceLossAction::RecoverSafe : DeviceLossAction::Recover;
    }

private:
    std::optional<Clock::time_point> last_;
    int streak_ = 0;
};

} // namespace hailstone::app
