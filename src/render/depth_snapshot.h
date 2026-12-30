#pragma once

// The opaque scene's depth snapshot at begin_translucent (VkContext::begin_translucent): copied as before, read in
// place where nothing after the split writes depth, or skipped where nothing reads the copies.

namespace hailstone::render {

enum class DepthSnapshot { Copy, InPlace, Skip };

// A tile-memory GPU or more than one sample always copies, as before. At one sample it skips the split where nothing
// reads the copies and leaves depth_ in place where nothing after it writes depth. Else it copies.
constexpr DepthSnapshot depth_snapshot(bool tile_memory, bool single_sample, bool late_depth, bool unread) {
    if (tile_memory || !single_sample) return DepthSnapshot::Copy;
    if (unread) return DepthSnapshot::Skip;
    if (!late_depth) return DepthSnapshot::InPlace;
    return DepthSnapshot::Copy;
}

} // namespace hailstone::render
