// Compiled with HAILSTONE_TRACY=ON only (CMakeLists.txt).
#include "core/gpu_memory.h"

#include <array>
#include <cstddef>
#include <mutex>
#include <unordered_map>

#include <client/TracyProfiler.hpp> // for ConnectionId alone, as core/profile.cpp
#include <tracy/TracyC.h>

namespace hailstone::core::profile {

namespace {

constexpr auto kKinds = static_cast<std::size_t>(GpuMemory::Count);
// Tracy knows a pool by its name's address.
constexpr std::array<const char*, kKinds> kPools{
    "video memory: characters",  "video memory: zone",
    "video memory: plants",      "video memory: objects",
    "video memory: sky",         "video memory: effects",
    "video memory: interface",   "video memory: shadow maps",
    "video memory: targets",     "video memory: swapchain",
    "video memory: other textures", "video memory: other buffers",
    "main memory for the GPU",
};

struct Block {
    std::uint64_t bytes = 0;
    GpuMemory kind = GpuMemory::Buffers;
    bool told = false; // the viewer of Table::viewer has it: Tracy fails on one told twice, or freed and never told
};

struct Table {
    std::mutex mutex; // held while telling too, so that a viewer gets a key's free before its next use
    std::unordered_map<const void*, Block> blocks;
    std::array<std::uint64_t, kKinds> bytes{};
    std::uint64_t viewer = 0; // the connection that was given everything
    bool given = false;
};

// Never destroyed: a renderer may free after the statics went.
Table& table() {
    static Table& made = *new Table;
    return made;
}

thread_local GpuMemory t_scope = GpuMemory::Count;

std::size_t index(GpuMemory kind) { return static_cast<std::size_t>(kind); }

// The viewer that was given everything is still there. With the table's lock.
bool viewer_has_table(const Table& t) {
    return t.given && ___tracy_connected() && tracy::GetProfiler().ConnectionId() == t.viewer;
}

void tell(const void* key, Block& block) {
    ___tracy_emit_memory_alloc_named(key, static_cast<std::size_t>(block.bytes), kPools[index(block.kind)]);
    block.told = true;
}

void drop(Table& t, std::unordered_map<const void*, Block>::iterator at) {
    const auto& [key, block] = *at;
    if (block.told && viewer_has_table(t)) ___tracy_emit_memory_free_named(key, kPools[index(block.kind)]);
    t.bytes[index(block.kind)] -= block.bytes;
    t.blocks.erase(at);
}

} // namespace

GpuMemoryScope::GpuMemoryScope(GpuMemory kind) : before_(t_scope) { t_scope = kind; }
GpuMemoryScope::~GpuMemoryScope() { t_scope = before_; }

GpuMemory gpu_memory_kind(GpuMemory otherwise) { return t_scope == GpuMemory::Count ? otherwise : t_scope; }

void gpu_memory_taken(const void* key, std::uint64_t bytes, GpuMemory kind) {
    if (!key || kind >= GpuMemory::Count) return;
    Table& t = table();
    const std::lock_guard lock(t.mutex);
    if (const auto old = t.blocks.find(key); old != t.blocks.end()) drop(t, old); // its free was never told
    Block& block = t.blocks[key];
    block = {bytes, kind, false};
    t.bytes[index(kind)] += bytes;
    if (viewer_has_table(t)) tell(key, block);
}

void gpu_memory_freed(const void* key) {
    Table& t = table();
    const std::lock_guard lock(t.mutex);
    if (const auto at = t.blocks.find(key); at != t.blocks.end()) drop(t, at);
}

std::uint64_t gpu_memory_bytes(GpuMemory kind) {
    if (kind >= GpuMemory::Count) return 0;
    Table& t = table();
    const std::lock_guard lock(t.mutex);
    return t.bytes[index(kind)];
}

std::uint64_t gpu_memory_on_card() {
    Table& t = table();
    const std::lock_guard lock(t.mutex);
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < kKinds; ++i)
        if (i != index(GpuMemory::Host)) sum += t.bytes[i];
    return sum;
}

void gpu_memory_frame() {
    if (!___tracy_connected()) return;
    Table& t = table();
    const std::lock_guard lock(t.mutex);
    if (viewer_has_table(t)) return;
    t.viewer = tracy::GetProfiler().ConnectionId();
    t.given = true;
    for (auto& [key, block] : t.blocks) tell(key, block);
}

} // namespace hailstone::core::profile
