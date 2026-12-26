#pragma once

// The free ranges of a renderer module's fixed-size memory heaps (the Direct3D 12 module's TextureHeaps), without the
// heaps themselves, so the placement can be tested on every platform.
//
// Best fit: a texture goes in the smallest free range that holds it, over every heap, the lowest heap and offset among
// equals. With first fit in small heaps, the holes a crowd's textures leave were mostly too small for what came next,
// and the heaps they pinned kept twice Vulkan's unused memory (VMA places by size classes, much as best fit).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <vector>

namespace hailstone::render {

class HeapRanges {
public:
    static constexpr std::uint32_t kNone = UINT32_MAX;
    struct Place {
        std::uint32_t heap = kNone;
        std::uint64_t offset = 0, bytes = 0;
    };

    explicit HeapRanges(std::uint64_t heap_bytes) : heap_bytes_(heap_bytes) {}
    std::uint64_t heap_bytes() const { return heap_bytes_; }

    // `bytes` at `alignment` (a power of two or any other positive step) in the best-fitting free range of the heaps
    // there are; none when no heap has room (then add_heap and ask again).
    std::optional<Place> take(std::uint64_t bytes, std::uint64_t alignment) {
        if (!bytes || !alignment || bytes > heap_bytes_) return std::nullopt;
        std::uint32_t best_heap = kNone;
        std::size_t best_range = 0;
        std::uint64_t best_size = UINT64_MAX;
        for (std::uint32_t h = 0; h < heaps_.size(); ++h) {
            if (!heaps_[h].live) continue;
            const auto& free = heaps_[h].free;
            for (std::size_t i = 0; i < free.size(); ++i) {
                if (!fits(free[i], bytes, alignment) || free[i].bytes >= best_size) continue;
                best_heap = h;
                best_range = i;
                best_size = free[i].bytes;
            }
        }
        if (best_heap == kNone) return std::nullopt;
        return Place{best_heap, carve(heaps_[best_heap].free, best_range, bytes, alignment), bytes};
    }

    // A new empty heap's index, a released one's taken again first.
    std::uint32_t add_heap() {
        std::uint32_t index = kNone;
        for (std::uint32_t h = 0; h < heaps_.size() && index == kNone; ++h)
            if (!heaps_[h].live) index = h;
        if (index == kNone) {
            heaps_.push_back({});
            index = static_cast<std::uint32_t>(heaps_.size() - 1);
        }
        heaps_[index].live = true;
        heaps_[index].free.assign(1, Range{0, heap_bytes_});
        return index;
    }

    // A placed range back, joined to its neighbours. True when its heap is empty now and another empty one is kept:
    // the caller releases that heap (the range book forgets it already).
    bool give_back(const Place& place) {
        if (place.heap >= heaps_.size() || !heaps_[place.heap].live || !place.bytes) return false;
        auto& free = heaps_[place.heap].free;
        const Range range{place.offset, place.bytes};
        auto it = std::lower_bound(free.begin(), free.end(), range,
                                   [](const Range& a, const Range& b) { return a.offset < b.offset; });
        it = free.insert(it, range);
        if (std::next(it) != free.end() && it->offset + it->bytes == std::next(it)->offset) {
            it->bytes += std::next(it)->bytes;
            free.erase(std::next(it));
        }
        if (it != free.begin() && std::prev(it)->offset + std::prev(it)->bytes == it->offset) {
            std::prev(it)->bytes += it->bytes;
            free.erase(it);
        }
        if (!empty(place.heap)) return false;
        for (std::uint32_t h = 0; h < heaps_.size(); ++h)
            if (h != place.heap && heaps_[h].live && empty(h)) {
                heaps_[place.heap] = {};
                return true;
            }
        return false;
    }

    bool live(std::uint32_t heap) const { return heap < heaps_.size() && heaps_[heap].live; }
    std::size_t live_count() const {
        return static_cast<std::size_t>(
            std::count_if(heaps_.begin(), heaps_.end(), [](const Heap& h) { return h.live; }));
    }
    // What the live heaps hold, and what of it is placed.
    std::uint64_t reserved() const { return static_cast<std::uint64_t>(live_count()) * heap_bytes_; }
    std::uint64_t used() const {
        std::uint64_t bytes = 0;
        for (const auto& h : heaps_) {
            if (!h.live) continue;
            bytes += heap_bytes_;
            for (const auto& r : h.free) bytes -= r.bytes;
        }
        return bytes;
    }

private:
    struct Range {
        std::uint64_t offset = 0, bytes = 0;
    };
    struct Heap {
        bool live = false;
        std::vector<Range> free; // by offset, none touching
    };
    static std::uint64_t aligned(std::uint64_t offset, std::uint64_t alignment) {
        return (offset + alignment - 1) / alignment * alignment;
    }
    static bool fits(const Range& r, std::uint64_t bytes, std::uint64_t alignment) {
        const std::uint64_t at = aligned(r.offset, alignment);
        return at + bytes <= r.offset + r.bytes;
    }
    // Takes `bytes` at `alignment` out of free[i] (which fits), leaving what is before and after it free.
    static std::uint64_t carve(std::vector<Range>& free, std::size_t i, std::uint64_t bytes, std::uint64_t alignment) {
        const Range range = free[i];
        const std::uint64_t at = aligned(range.offset, alignment);
        free.erase(free.begin() + static_cast<std::ptrdiff_t>(i));
        auto where = free.begin() + static_cast<std::ptrdiff_t>(i);
        if (at + bytes < range.offset + range.bytes)
            where = free.insert(where, {at + bytes, range.offset + range.bytes - at - bytes});
        if (at > range.offset) free.insert(where, {range.offset, at - range.offset});
        return at;
    }
    bool empty(std::uint32_t heap) const {
        const auto& free = heaps_[heap].free;
        return free.size() == 1 && free.front().offset == 0 && free.front().bytes == heap_bytes_;
    }

    std::uint64_t heap_bytes_;
    std::vector<Heap> heaps_;
};

} // namespace hailstone::render
