#include <doctest/doctest.h>

#include <type_traits>

#include "core/gpu_memory.h"

namespace profile = hailstone::core::profile;
using profile::GpuMemory;

#ifndef HAILSTONE_TRACY

TEST_CASE("GPU memory by kind: a build without the profiler keeps nothing") {
    static_assert(std::is_empty_v<profile::GpuMemoryScope>);
    const int block = 0;
    const profile::GpuMemoryScope scope(GpuMemory::Zone);
    profile::gpu_memory_taken(&block, 1, GpuMemory::Zone);
    profile::gpu_memory_freed(&block);
}

#else

TEST_CASE("GPU memory by kind: the innermost scope names it") {
    CHECK(profile::gpu_memory_kind(GpuMemory::Textures) == GpuMemory::Textures);
    {
        const profile::GpuMemoryScope zone(GpuMemory::Zone);
        CHECK(profile::gpu_memory_kind(GpuMemory::Textures) == GpuMemory::Zone);
        {
            const profile::GpuMemoryScope shadows(GpuMemory::ShadowMaps);
            CHECK(profile::gpu_memory_kind(GpuMemory::Targets) == GpuMemory::ShadowMaps);
        }
        CHECK(profile::gpu_memory_kind(GpuMemory::Buffers) == GpuMemory::Zone);
    }
    CHECK(profile::gpu_memory_kind(GpuMemory::Buffers) == GpuMemory::Buffers);
}

TEST_CASE("GPU memory by kind: the sums follow what is taken and freed") {
    const int a = 0, b = 0, c = 0;
    const auto plants = profile::gpu_memory_bytes(GpuMemory::Plants);
    const auto sky = profile::gpu_memory_bytes(GpuMemory::Sky);
    const auto host = profile::gpu_memory_bytes(GpuMemory::Host);
    const auto card = profile::gpu_memory_on_card();
    profile::gpu_memory_taken(&a, 100, GpuMemory::Plants);
    profile::gpu_memory_taken(&b, 20, GpuMemory::Plants);
    profile::gpu_memory_taken(&c, 3, GpuMemory::Host);
    CHECK(profile::gpu_memory_bytes(GpuMemory::Plants) == plants + 120);
    CHECK(profile::gpu_memory_bytes(GpuMemory::Host) == host + 3);
    CHECK(profile::gpu_memory_on_card() == card + 120);
    profile::gpu_memory_frame(); // no viewer is connected: nothing is told
    profile::gpu_memory_taken(&a, 7, GpuMemory::Sky); // the same key again: the first one is gone
    CHECK(profile::gpu_memory_bytes(GpuMemory::Plants) == plants + 20);
    CHECK(profile::gpu_memory_bytes(GpuMemory::Sky) == sky + 7);
    for (const int* key : {&a, &b, &c, &a}) profile::gpu_memory_freed(key); // one of them twice
    profile::gpu_memory_freed(nullptr);
    CHECK(profile::gpu_memory_bytes(GpuMemory::Plants) == plants);
    CHECK(profile::gpu_memory_bytes(GpuMemory::Sky) == sky);
    CHECK(profile::gpu_memory_bytes(GpuMemory::Host) == host);
    CHECK(profile::gpu_memory_on_card() == card);
}

#endif
