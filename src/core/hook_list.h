#pragma once

// A short list of hooks registered at start and read from any thread: what an extension (core/extensions.h) adds to
// a loader, such as a texture decoder for another game's format. Registering takes a lock; reading takes none, only
// an acquire load of the count, so a hook point that a loader passes for every file costs one load when nothing is
// registered. Entries are never changed once added; a full list refuses more (add() false).

#include <array>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <span>

namespace hailstone::core {

template <typename T, std::size_t N>
class HookList {
public:
    bool add(const T& entry) {
        std::lock_guard lock(mutex_);
        const std::size_t n = count_.load(std::memory_order_relaxed);
        if (n == N) return false;
        entries_[n] = entry;
        count_.store(n + 1, std::memory_order_release);
        return true;
    }

    // The entries added so far, in order. Safe while another thread adds: it sees the ones added before its load.
    std::span<const T> entries() const { return {entries_.data(), count_.load(std::memory_order_acquire)}; }
    std::size_t size() const { return count_.load(std::memory_order_acquire); }

    // Drops the entries after the first `count`. For tests that add a hook of their own: no other thread may be
    // reading the list meanwhile.
    void truncate_for_tests(std::size_t count) {
        std::lock_guard lock(mutex_);
        const std::size_t n = count_.load(std::memory_order_relaxed);
        for (std::size_t i = count; i < n; ++i) entries_[i] = T{};
        if (count < n) count_.store(count, std::memory_order_release);
    }

private:
    std::mutex mutex_;
    std::array<T, N> entries_{};
    std::atomic<std::size_t> count_{0};
};

} // namespace hailstone::core
