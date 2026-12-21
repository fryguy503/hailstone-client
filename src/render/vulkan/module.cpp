#include "render/vulkan/backend.h"

#include <atomic>
#include <cstdint>
#include <string_view>

#include "core/log.h"

namespace {
using namespace hailstone::render::rhi;

// Vulkan validation can log on a driver thread, including during device creation.
// Each installation has one host logger, which outlives the module.
std::atomic<decltype(DeviceOptions::log)> host_log{nullptr};

Device* create(const DeviceOptions& options, Error& error) noexcept {
    host_log.store(options.log, std::memory_order_release);
    return vulkan_backend().create(options, error);
}
} // namespace

namespace hailstone::log {

static_assert(static_cast<unsigned>(Level::Debug) == 0 && static_cast<unsigned>(Level::Info) == 1 &&
              static_cast<unsigned>(Level::Warn) == 2 && static_cast<unsigned>(Level::Error) == 3);

bool enabled(Level) {
    // The host applies the configured level to all forwarded messages.
    return host_log.load(std::memory_order_acquire) != nullptr;
}

void write(Level level, std::string_view message) {
    if (auto send = host_log.load(std::memory_order_acquire))
        send(static_cast<std::uint32_t>(level), message.data(), message.size());
}

} // namespace hailstone::log

extern "C"
#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const hailstone::render::rhi::Backend* hailstone_renderer_v1() noexcept {
    static const auto backend = [] {
        auto table = hailstone::render::rhi::vulkan_backend();
        table.create = create;
        return table;
    }();
    return &backend;
}
