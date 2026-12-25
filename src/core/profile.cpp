// Compiled with HAILSTONE_TRACY=ON only (CMakeLists.txt). Only this file and core/gpu_memory.cpp include Tracy.
#include "core/profile.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <client/TracyProfiler.hpp> // for ConnectionId alone, which the C API does not have
#include <tracy/TracyC.h>

#include "core/build_info.h"
#include "core/log.h"

#if !defined(TRACY_ENABLE) || !defined(TRACY_ON_DEMAND)
#error "HAILSTONE_TRACY needs Tracy's own settings (cmake/Dependencies.cmake)"
#endif

namespace hailstone::core::profile {

namespace {

constexpr std::uint8_t kGpuContext = 0;    // the one GPU timeline
constexpr std::uint8_t kGpuTypeVulkan = 2; // tracy::GpuContextType::Vulkan, which the C API takes as a number

// A place in the source by its name alone: Tracy copies it, and one name is one row in its statistics. Freed by the
// call it is handed to.
std::uint64_t place(const char* name) {
    return ___tracy_alloc_srcloc_name(0, "", 0, "", 0, name, std::strlen(name), 0);
}

std::int64_t steady_ns() {
    return std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static_assert(TracyMessageSeverityError - TracyMessageSeverityDebug == static_cast<int>(Severity::Error));

constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::max();
constexpr std::int64_t kSampleNs = 100'000'000; // sampling: every tenth of a second
std::int64_t g_sampled_ns = 0;
bool g_sampling = false;
std::int64_t g_connected_ns = kNever; // when frame_mark first saw this viewer (the main thread's)

std::uint64_t connection() { return tracy::GetProfiler().ConnectionId(); }

constexpr const char* kWaitVariable = "HAILSTONE_TRACY_WAIT";
constexpr int kLongestWaitSeconds = 60;
constexpr auto kWaitStep = std::chrono::milliseconds(5);

void wait_for_viewer() {
    const char* text = std::getenv(kWaitVariable);
    if (!text || !*text) return;
    const char* const end = text + std::strlen(text);
    int seconds = 0;
    if (const auto r = std::from_chars(text, end, seconds); r.ec != std::errc{} || r.ptr != end || seconds < 0) {
        log::warn("{}={} is not a number of seconds: not waiting for a Tracy viewer", kWaitVariable, text);
        return;
    }
    const std::int64_t start = steady_ns();
    const std::chrono::nanoseconds longest = std::chrono::seconds(std::min(seconds, kLongestWaitSeconds));
    while (!connected() && steady_ns() - start < longest.count()) std::this_thread::sleep_for(kWaitStep);
    log::info("{}: {} after {:.2f} s", kWaitVariable, connected() ? "a viewer connected" : "no viewer",
              static_cast<double>(steady_ns() - start) * 1e-9);
}

} // namespace

bool connected() { return ___tracy_connected() != 0; }

void log_start() {
    log::warn("This build has the Tracy profiler in it (HAILSTONE_TRACY): any program on this computer can connect "
              "to it and read what the client does. It is for a developer's own use: do not share it.");
    const std::string build = std::format("Hailstone {}", build_version());
    ___tracy_emit_message_appinfo(build.data(), build.size());
    // The rows of the sections' kinds. Tracy keeps them for a viewer that connects later.
    ___tracy_section_setup(static_cast<std::uint16_t>(SectionKind::Stage), "%s", "Where the player is");
    ___tracy_section_setup(static_cast<std::uint16_t>(SectionKind::ServerWait), "%s", "Waiting for the server");
    wait_for_viewer();
}

void frame_mark() {
    g_sampling = false;
    if (!connected()) {
        g_connected_ns = kNever;
    } else {
        const std::int64_t now = steady_ns();
        if (g_connected_ns == kNever) g_connected_ns = now;
        g_sampling = now - g_sampled_ns >= kSampleNs;
        if (g_sampling) g_sampled_ns = now;
    }
    ___tracy_emit_frame_mark(nullptr);
}

void thread_name(const char* name) { ___tracy_set_thread_name(name); }

void plot(const char* name, float value) { ___tracy_emit_plot_float(name, value); }

bool sampling() { return g_sampling; }

void plot_memory(const char* name, std::uint64_t bytes) {
    if (!connected()) return;
    // Tracy keeps a plot's settings for a viewer that connects later, so once is enough.
    static std::vector<const char*> known;
    if (std::find(known.begin(), known.end(), name) == known.end()) {
        ___tracy_emit_plot_config(name, TracyPlotFormatMemory, 0, 1, 0);
        known.push_back(name);
    }
    ___tracy_emit_plot_int(name, static_cast<std::int64_t>(bytes));
}

void message(Severity severity, std::string_view text) {
    if (!connected() || text.empty()) return;
    constexpr std::size_t kLongest = std::numeric_limits<std::uint16_t>::max() - 1;
    const auto level = static_cast<std::int8_t>(TracyMessageSeverityDebug + static_cast<int>(severity));
    ___tracy_emit_logString(level, 0, 0, std::min(text.size(), kLongest), text.data());
}

void gpu_passes(std::span<const char* const> names, std::span<const std::int64_t> times_ns) {
    // Asked once for the whole frame: a viewer that connects halfway would get ends without their beginnings.
    if (!connected() || times_ns.size() != names.size() + 1) return;
    if (times_ns.front() < g_connected_ns) return;
    // The times are the steady clock's already, so the timeline runs in nanoseconds (period 1) and only the offset
    // between that clock and Tracy's is to be told: at its making, and again each frame against drift.
    static const bool made = [] {
        ___tracy_emit_gpu_new_context_serial({steady_ns(), 1.0f, kGpuContext, 0, kGpuTypeVulkan});
        constexpr const char* kName = "GPU passes";
        ___tracy_emit_gpu_context_name_serial(
            {kGpuContext, kName, static_cast<std::uint16_t>(std::strlen(kName))});
        return true;
    }();
    (void)made;
    ___tracy_emit_gpu_time_sync_serial({steady_ns(), kGpuContext});
    for (std::size_t i = 0; i < names.size(); ++i) {
        // Tracy names a time by a query's number, free again once its time is in.
        const auto begin = static_cast<std::uint16_t>(2 * i);
        const auto end = static_cast<std::uint16_t>(2 * i + 1);
        ___tracy_emit_gpu_zone_begin_alloc_serial({place(names[i]), begin, kGpuContext});
        ___tracy_emit_gpu_zone_end_serial({end, kGpuContext});
        ___tracy_emit_gpu_time_serial({times_ns[i], begin, kGpuContext});
        ___tracy_emit_gpu_time_serial({times_ns[i + 1], end, kGpuContext});
    }
}

Zone::Zone(const char* name) {
    if (!name || !connected()) return;
    const TracyCZoneCtx zone = ___tracy_emit_zone_begin_alloc(place(name), 1);
    active_ = zone.active != 0;
    if (!active_) return; // the viewer went between the two
    id_ = zone.id;
    connection_ = zone.connectionId;
}

Zone::~Zone() {
    if (!active_) return;
    TracyCZoneCtx zone{};
    zone.id = id_;
    zone.active = 1;
    zone.connectionId = connection_;
    ___tracy_emit_zone_end(zone);
}

void Section::set(const char* name) {
    if (!connected()) return; // what was open ended with its viewer: the next one has another connection
    const std::uint64_t viewer = connection();
    if (id_ != 0 && connection_ != viewer) id_ = 0; // this viewer never heard of it
    if (id_ != 0) {
        if (name && name_ == name) return;
        ___tracy_section_leave(id_);
        id_ = 0;
        message(Severity::Info,
                std::format("{}: {:.1f} ms", name_, static_cast<double>(steady_ns() - start_ns_) * 1e-6));
    }
    if (!name) return;
    name_ = name;
    connection_ = viewer;
    start_ns_ = steady_ns();
    id_ = ___tracy_section_enter(static_cast<std::uint16_t>(kind_), "%s", name);
}

} // namespace hailstone::core::profile
