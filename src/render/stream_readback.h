#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "render/swapchain_size.h"

namespace hailstone::render {

// Fit the whole swapchain (including any black border around a custom viewport), rounding the
// other side to the nearest pixel. Native (0) is the only choice without an upper bound.
inline constexpr Extent kStream720p{1280, 720};
inline constexpr Extent kStream1080p{1920, 1080};
inline constexpr Extent stream_extent(Extent source, int max_height = 720) {
    if (!source.width || !source.height) return {};
    if (max_height == 0) return source;
    if (max_height != 720 && max_height != 1080) return {};
    const auto [w, h] = max_height == 1080 ? kStream1080p : kStream720p;
    if (source.width <= w && source.height <= h) return source;
    const std::uint64_t wide = std::uint64_t{source.width} * h;
    const std::uint64_t tall = std::uint64_t{source.height} * w;
    if (wide >= tall)
        return {w, std::max(1u, static_cast<std::uint32_t>((tall + source.width / 2) / source.width))};
    return {std::max(1u, static_cast<std::uint32_t>((wide + source.height / 2) / source.height)), h};
}

// Tightly packed, top row first. Only the call itself borrows the slot's mapped memory.
using StreamConsumer = std::function<void(std::span<const std::byte> pixels, std::uint32_t width,
                                          std::uint32_t height, bool bgra, std::uint64_t epoch)>;

// A reusable buffer can hold old pixels even after its slot's fence signals. Publish only a copy that was
// recorded before the overlay and submitted in the same stream session. Zero is reserved for capture off.
class StreamSlot {
public:
    void acquired() {
        if (state_ != State::Submitted) epoch_ = 0;
        state_ = State::Open;
    }
    bool open() const { return state_ == State::Open; }
    // Changing the output choice also invalidates copies in slots whose fences have not yet signalled.
    void invalidate() { epoch_ = 0; }
    // Called once in the open slot. Whether the previous frame can be consumed now.
    bool request(bool capture, std::uint64_t epoch) {
        const bool ready = epoch && epoch == epoch_;
        epoch_ = capture ? epoch : 0;
        state_ = epoch_ ? State::Requested : State::Closed;
        return ready;
    }
    bool requested() const { return state_ == State::Requested; }
    void copied() { state_ = State::Copied; }
    void submitted() { state_ = state_ == State::Copied ? State::Submitted : State::Closed; }

private:
    enum class State { Closed, Open, Requested, Copied, Submitted };
    State state_ = State::Closed;
    std::uint64_t epoch_ = 0;
};

} // namespace hailstone::render
