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
    DeviceLossAction on_loss(Clock::time_point now, bool rebuilding = false) {
        streak_ = last_ && (rebuilding || now - *last_ <= kWindow) ? streak_ + 1 : 1;
        last_ = now;
        if (streak_ >= 3) return DeviceLossAction::GiveUp;
        return streak_ == 2 ? DeviceLossAction::RecoverSafe : DeviceLossAction::Recover;
    }

    // The new device can itself be lost while restoring the scene. Even a slow load is part of the same
    // recovery until a device survives the whole rebuild. Never recursively re-enter the frame loop.
    template<class Now, class Rebuild>
    bool recover(Now now, Rebuild rebuild) {
        bool rebuilding = false;
        for (;;) {
            const auto action = on_loss(now(), rebuilding);
            if (action == DeviceLossAction::GiveUp) return false;
            if (rebuild(action)) return true;
            rebuilding = true;
        }
    }

private:
    std::optional<Clock::time_point> last_;
    int streak_ = 0;
};

// Whether making the device again waits a random 0-1000 ms first. Only Options > Graphics' Apply on a healthy device
// drained on purpose does not. Other requested restarts (the shared GPU cache that goes away, or a failed build) and
// real losses still wait: they hit every client on one GPU at once, which the spread is for.
constexpr bool recovery_waits(bool applying, bool restart_requested) { return !(applying && restart_requested); }

} // namespace hailstone::app
