#pragma once

// Lifetime rules shared by the real and generated presentations of a frame.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include "render/swapchain_size.h"
#include "render/vk_util.h"

namespace hailstone::render {

// A new surface, unlike a new size, also requires checking present support and every format-sensitive pipeline.
class SurfaceChanged : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// vkQueuePresentKHR still enqueues the wait and fence when the presentation engine rejects an image.
// A host/device allocation failure does not enqueue a presentation. Never wait on that unused fence.
constexpr bool presentation_enqueued(VkResult result) {
    return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR ||
           result == VK_ERROR_SURFACE_LOST_KHR || result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
}

// An OUT_OF_DATE presentation may enqueue its fence yet leave it unsignalled (NVIDIA 610.57.04). Such a fence
// must not block retirement or be waited for forever; only that result can stall its fence.
constexpr bool presentation_fence_may_stall(VkResult result) {
    return result == VK_ERROR_OUT_OF_DATE_KHR;
}

constexpr bool presentation_fence_blocks_retirement(bool pending, bool may_stall) {
    return pending && !may_stall;
}

// A bounded wait that timed out cannot prove presentation finished. Any other result is either reusable or an
// error for vk_check (DeviceLost or another failure), never a replacement.
constexpr bool presentation_fence_needs_replacement(VkResult result) {
    return result == VK_TIMEOUT;
}

inline void check_surface(VkResult result, const char* operation) {
    if (result == VK_ERROR_SURFACE_LOST_KHR) throw SurfaceChanged(operation);
    vk_check(result, operation);
}

// Between querying the count and reading the entries the display may change. Never inspect a failed call's
// outputs or publish a partial list. Bound retries so a constantly changing display cannot hang the window.
template <typename T, typename Query>
std::vector<T> enumerate_vk(Query query, const char* operation) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::uint32_t count = 0;
        const VkResult sized = query(&count, nullptr);
        if (sized == VK_INCOMPLETE) continue;
        check_surface(sized, operation);
        if (!count) return {};
        std::vector<T> entries(count);
        const VkResult filled = query(&count, entries.data());
        if (filled == VK_INCOMPLETE) continue;
        check_surface(filled, operation);
        if (count > entries.size()) throw SurfaceChanged(operation);
        entries.resize(count);
        return entries;
    }
    throw SurfaceChanged(operation);
}

template <typename T, typename Query>
std::vector<T> surface_entries(Query query, const char* operation) {
    auto entries = enumerate_vk<T>(query, operation);
    if (entries.empty()) throw SurfaceChanged(operation);
    return entries;
}

// A platform may leave currentExtent up to the application yet report no drawable area while minimised.
inline bool surface_paused(const VkSurfaceCapabilitiesKHR& caps, VkExtent2D framebuffer) {
    return !framebuffer.width || !framebuffer.height || !caps.maxImageExtent.width || !caps.maxImageExtent.height ||
           surface_extent_empty({caps.currentExtent.width, caps.currentExtent.height});
}

inline VkCompositeAlphaFlagBitsKHR surface_alpha(VkCompositeAlphaFlagsKHR supported) {
    for (auto mode : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
        if (supported & mode) return mode;
    throw SurfaceChanged("no composite alpha mode");
}

inline VkSurfaceFormatKHR surface_format(std::span<const VkSurfaceFormatKHR> formats, VkFormat current) {
    if (formats.empty()) throw SurfaceChanged("no surface formats");
    if (current != VK_FORMAT_UNDEFINED) {
        for (const auto& f : formats)
            if (f.format == current && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return f;
        for (const auto& f : formats)
            if (f.format == current) return f;
        throw SurfaceChanged("swapchain color format changed");
    }
    for (const auto& f : formats)
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            return f;
    return formats.front();
}

// Persistent SUBOPTIMAL on acquire or present must not cause a complete rebuild every frame. A clean frame
// re-arms the hint. Window size changes and OUT_OF_DATE always request a rebuild independently.
class SuboptimalSurface {
public:
    bool observe() {
        seen_ = true;
        if (rebuilt_) return false;
        rebuilt_ = true;
        return true;
    }
    void frame_finished() {
        if (!seen_) rebuilt_ = false;
        seen_ = false;
    }

private:
    bool seen_ = false, rebuilt_ = false;
};

// Without a present fence, the proof that a replacement chain has actually presented is reacquiring one of
// its presented images AND completing the submission that waited on that acquire. By then the old chain has
// left presentation too (Khronos swapchain_recreation sample). Each intervening resize starts a fresh proof
// for the whole backlog. The same frame's two images may be presented in either order.
class PresentationProgress {
public:
    void begin_chain(std::size_t count) {
        presented_.assign(count, 0);
        proof_ = 0;
    }
    void on_present(std::uint32_t image) { presented_[image] = 1; }
    void on_submit(std::uint64_t serial, std::uint32_t image, std::optional<std::uint32_t> generated) {
        if (!proof_ && (presented_[image] || (generated && presented_[*generated]))) proof_ = serial;
    }
    bool completed(std::uint64_t done) const { return proof_ != 0 && done >= proof_; }

private:
    std::vector<std::uint8_t> presented_;
    std::uint64_t proof_ = 0;
};

// Rebuilding on every pixel of a drag can prevent any replacement from presenting
// twice. Once several chains are waiting, let the requested configuration settle.
// There is deliberately no timeout that would release unproven presentations.
struct ReplacementGate {
    struct Request {
        Extent window, surface;
        int vsync;
        bool generating;
        bool operator==(const Request&) const = default;
    };
    static constexpr std::size_t pressure = 3;
    static constexpr std::size_t limit = 12;
    bool ready(std::size_t retired, Request request) {
        if (retired >= pressure) {
            if (!last || !(request == *last)) {
                last = request;
                stable = 0;
            }
            if (++stable < 4) return false;
        }
        last.reset();
        return true;
    }

private:
    std::optional<Request> last;
    unsigned stable = 0;
};

} // namespace hailstone::render
