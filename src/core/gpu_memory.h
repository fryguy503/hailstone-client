#pragma once

// Where the video memory goes, by kind, for a profiler's memory view (docs/dev-ui.md "A Tracy build"). Like the marks of
// core/profile.h it exists only in a build configured with HAILSTONE_TRACY=ON; in every other build it is empty.
//
// The renderer's allocator tells what it takes and frees (render/vma_impl.cpp). The kind is the one the code around it
// named with a GpuMemoryScope, and without one what the thing is used for.

#include <cstdint>

namespace hailstone::core::profile {

enum class GpuMemory : std::uint8_t {
    Characters,
    Zone,
    Plants,
    Objects,
    Sky,
    Effects,
    Interface,
    ShadowMaps,
    Targets,
    Swapchain,
    Textures, // no scope named it
    Buffers,  // no scope named it
    Host,     // main memory the GPU reads: uploads, and what is written again each frame
    Count,
};

#ifdef HAILSTONE_TRACY

// The kind of what this thread takes until the scope's end. The innermost counts.
class GpuMemoryScope {
public:
    explicit GpuMemoryScope(GpuMemory kind);
    ~GpuMemoryScope();
    GpuMemoryScope(const GpuMemoryScope&) = delete;
    GpuMemoryScope& operator=(const GpuMemoryScope&) = delete;

private:
    GpuMemory before_;
};

// The kind the calling thread's innermost scope names, or `otherwise`.
GpuMemory gpu_memory_kind(GpuMemory otherwise);
// `bytes` were taken, known by `key` until they are freed. Any thread. Told before the memory itself goes, a free lets
// the next one have the same key. A key that is not known is let be.
void gpu_memory_taken(const void* key, std::uint64_t bytes, GpuMemory kind);
void gpu_memory_freed(const void* key);
// What lives now of `kind`, in bytes.
std::uint64_t gpu_memory_bytes(GpuMemory kind);
// What lives now on the card: every kind but Host.
std::uint64_t gpu_memory_on_card();
// Once a frame: gives a viewer that connected meanwhile everything that lives.
void gpu_memory_frame();

#else

class [[maybe_unused]] GpuMemoryScope {
public:
    explicit GpuMemoryScope(GpuMemory) {}
    GpuMemoryScope(const GpuMemoryScope&) = delete;
    GpuMemoryScope& operator=(const GpuMemoryScope&) = delete;
};

inline void gpu_memory_taken(const void*, std::uint64_t, GpuMemory) {}
inline void gpu_memory_freed(const void*) {}

#endif

} // namespace hailstone::core::profile
