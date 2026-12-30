#pragma once

// Immutable file bytes, either privately owned or mapped from a content-addressed cache that several clients on one
// machine share (assets.shared_memory, docs/layout.md "Shared archive memory"). Cache failures always leave the
// normal file reader available. Native mappings and locks live in platform/shared_file.h.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "core/sha256.h"

namespace hailstone {

class ImmutableFileBytes {
public:
    ImmutableFileBytes() = default;
    static ImmutableFileBytes owned(std::vector<std::byte> bytes);
    std::span<const std::byte> bytes() const;
    bool mapped() const;

private:
    struct Storage;
    explicit ImmutableFileBytes(std::shared_ptr<const Storage> storage) : storage_(std::move(storage)) {}
    std::shared_ptr<const Storage> storage_;
    friend class SharedFileCache;
};

class SharedFileCache {
public:
    struct Options {
        std::filesystem::path directory;
        std::uint64_t budget_bytes = std::uint64_t{1} << 30;
        // How long acquire() waits for publish.lock (and item_locks' per-key lock) before falling back privately.
        std::chrono::milliseconds wait_timeout{250};
        // Take a per-content-hash OS lock (<hash>.lock) before waiting on publish.lock so concurrent producers of the
        // same key serialize cleanly and waiters map the finished blob once released.
        bool item_locks = false;
    };
    struct Stats {
        std::uint64_t mapped_bytes = 0; // live mapped backing in this cache instance; not measured physical residency
        std::uint64_t hits = 0;
        std::uint64_t builds = 0;
        std::uint64_t fallbacks = 0;
        std::uint64_t evictions = 0; // blobs this instance removed to keep the disk budget
        std::uint64_t hashes = 0;    // contents hashed: sources, blobs found on disk and stored bytes
    };

    // The options hailstone.ini asks for: none (the cache is off) unless `mode` is "auto" and the budget is above 0.
    static std::optional<Options> configured(std::string_view mode, int budget_mib, std::filesystem::path directory);

    explicit SharedFileCache(Options options);
    // A source file's snapshot. The source is hashed once per cache instance while its size, identity and
    // timestamps stay the same, and a blob found on disk is hashed once per instance before it is trusted.
    // Thread-safe.
    std::optional<ImmutableFileBytes> load(const std::filesystem::path& source);
    // What find() knows stored bytes by.
    struct Key {
        Sha256Digest digest{};
        std::uint64_t size = 0;
    };
    // Publishes already-decoded immutable bytes by content digest; a blob found on disk is compared with them.
    // Failed caching returns the supplied bytes privately. `key`, when given, is set to what find() takes, or emptied
    // when the bytes stayed private.
    ImmutableFileBytes store(std::vector<std::byte> bytes, std::optional<Key>* key = nullptr);
    // The bytes stored under `key`, without making or hashing them: this instance's live mapping, else a blob on disk
    // whose content it has already checked. nullopt otherwise (removed since, cache unavailable): store them again.
    std::optional<ImmutableFileBytes> find(const Key& key);
    Stats stats() const;
    // Removes abandoned temporaries, then evicts the least recently used blobs this instance has not mapped until
    // the cache holds at most `target_bytes` (default: the budget). A blob another client maps stays on Windows; on
    // POSIX its readers keep their mapping and only the name goes. Nonblocking: false when another client is
    // publishing, or when the target cannot be reached. Runs by itself on first use and whenever an insertion
    // would exceed the budget.
    bool trim();
    bool trim(std::uint64_t target_bytes);

    // Removes every cache file in `directory`, finished or not (the Options window's clear at the next start, before
    // this client maps any). A file another running client maps stays on Windows; on POSIX only its name goes. True
    // when none is left or there is no folder; false when another client is publishing, the folder is not private,
    // or a file could not be removed. Never creates the folder.
    static bool clear(const std::filesystem::path& directory);
    // The bytes the cache's files take in `directory` (0 with no folder); nullopt when the folder cannot be read.
    static std::optional<std::uint64_t> disk_bytes(const std::filesystem::path& directory);

private:
    struct State;
    std::shared_ptr<State> state_;
};

// A loader for bytes that can be made again at any time and are always the same, such as a member of an open archive.
// `make` runs on the first call; later ones take the bytes from `cache` by the key it gave, and make them again only
// when they are gone from it. Without a cache every call makes them, privately. Copies share the key. Thread-safe when
// `make` is.
std::function<ImmutableFileBytes()> stored_once(std::shared_ptr<SharedFileCache> cache,
                                                std::function<std::vector<std::byte>()> make);

} // namespace hailstone
