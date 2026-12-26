#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace hailstone::render::metal {

inline bool zone_icb_requested(const char* value) { return value && std::string_view(value) == "1"; }

inline bool zone_icb_vertex(std::string_view name) {
    return name == "hs_zone_vert" || name == "hs_motion_zone_vert";
}

// ZoneVisibility::dispatch writes its pass, chunk count, flags and compacted group count after the matrix,
// eye and grid. Only the last pass of the fixed-length list writes one indexed draw at every chunk's slot.
inline std::uint32_t zone_icb_chunks(std::span<const std::byte> push, std::uint32_t groups) {
    if (push.size() != 112) return 0;
    std::array<std::uint32_t, 4> control{};
    std::memcpy(control.data(), push.data() + 96, sizeof(control));
    const auto count = control[1];
    // Bound this optional allocation, particularly with several clients. Larger lists use the usual draws.
    if (control[0] != 2 || control[3] || count < 2 || count > 65536 || groups != (count + 63) / 64) return 0;
    return count;
}

inline constexpr std::uint32_t kZoneIcbStride = 5 * sizeof(std::uint32_t);

// Each execution inherits one material's pipeline and bindings. Keep the source ranges and order intact
// for depth ties. A single command is already a single call in the normal path.
inline bool zone_icb_range(std::uint32_t chunks, std::uint64_t offset, std::uint32_t count, std::uint32_t stride) {
    if (count < 2 || count > chunks || stride != kZoneIcbStride || offset % kZoneIcbStride) return false;
    return offset / kZoneIcbStride <= chunks - count;
}

} // namespace hailstone::render::metal
