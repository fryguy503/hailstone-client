#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/sha256.h"
#include "core/shared_file_cache.h"
#include "platform/shared_file.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {
std::vector<std::byte> payload(std::string_view text) {
    const auto bytes = std::as_bytes(std::span(text.data(), text.size()));
    return {bytes.begin(), bytes.end()};
}

std::string contents(const ImmutableFileBytes& bytes) {
    const auto data = bytes.bytes();
    if (data.empty()) return {};
    return {reinterpret_cast<const char*>(data.data()), data.size()};
}

std::filesystem::path only_blob(const std::filesystem::path& cache) {
    std::filesystem::path blob;
    for (const auto& entry : std::filesystem::directory_iterator(cache))
        if (entry.path().extension() == ".blob") blob = entry.path();
    return blob;
}
} // namespace

TEST_CASE("shared cache store: decoded bytes share content identity with file snapshots") {
    test::ScratchDir dir("shared_store_identity");
    const auto root = std::filesystem::canonical(dir.path());
    const auto source = root / "source.bin";
    {
        std::ofstream out(source, std::ios::binary);
        out << "decoded immutable payload";
        REQUIRE(static_cast<bool>(out));
    }
    SharedFileCache cache({root / "cache", 1024});
    auto stored = cache.store(payload("decoded immutable payload"));
    REQUIRE(stored.mapped());
    CHECK(contents(stored) == "decoded immutable payload");
    auto again = cache.store(payload("decoded immutable payload"));
    REQUIRE(again.mapped());
    CHECK(again.bytes().data() == stored.bytes().data());
    auto loaded = cache.load(source);
    REQUIRE(loaded);
    CHECK(loaded->bytes().data() == stored.bytes().data());
    CHECK(cache.stats().builds == 1);
    CHECK(cache.stats().hits == 2);
    CHECK(cache.stats().mapped_bytes == stored.bytes().size());
    CHECK_FALSE(cache.trim(0)); // mapped here, so kept

    auto changed = cache.store(payload("decoded immutable payloaD"));
    REQUIRE(changed.mapped());
    CHECK(contents(stored) == "decoded immutable payload");
    CHECK(contents(changed) == "decoded immutable payloaD");
    CHECK(cache.stats().builds == 2);
}

TEST_CASE("shared cache store: unavailable and undersized caches preserve decoded payloads privately") {
    test::ScratchDir dir("shared_store_fallback");
    const auto root = std::filesystem::canonical(dir.path());
    SharedFileCache disabled({root / "disabled", 0});
    auto original = disabled.store(payload("keep decoded bytes"));
    CHECK_FALSE(original.mapped());
    CHECK(contents(original) == "keep decoded bytes");
    CHECK(disabled.stats().fallbacks == 1);
    CHECK_FALSE(std::filesystem::exists(root / "disabled"));

    SharedFileCache small({root / "small", 4});
    auto too_big = small.store(payload("larger than disk budget"));
    CHECK_FALSE(too_big.mapped());
    CHECK(contents(too_big) == "larger than disk budget");
    auto empty = small.store({});
    CHECK_FALSE(empty.mapped());
    CHECK(empty.bytes().empty());
    CHECK(small.stats().fallbacks == 2);
}

TEST_CASE("shared cache store: a decoded mapping outlives the cache service") {
    test::ScratchDir dir("shared_store_lifetime");
    const auto cache_path = std::filesystem::canonical(dir.path()) / "cache";
    std::optional<ImmutableFileBytes> survivor;
    {
        SharedFileCache first({cache_path, 1024});
        survivor = first.store(payload("reader survives cache service"));
        REQUIRE(survivor->mapped());
    }
    SharedFileCache second({cache_path, 1024});
    CHECK(contents(*survivor) == "reader survives cache service");
    auto warm = second.store(payload("reader survives cache service"));
    REQUIRE(warm.mapped());
    CHECK(contents(warm) == contents(*survivor));
    CHECK(second.stats().hits == 1);
    survivor.reset();
    CHECK_FALSE(second.trim(0));
    warm = {};
    CHECK(second.trim(0));
}

TEST_CASE("shared cache store: corrupt existing snapshots are never replaced under a content key") {
    test::ScratchDir dir("shared_store_corrupt");
    const auto cache_path = std::filesystem::canonical(dir.path()) / "cache";
    SharedFileCache cache({cache_path, 1024});
    {
        auto first = cache.store(payload("immutable"));
        REQUIRE(first.mapped());
    }
    std::filesystem::path blob;
    for (const auto& entry : std::filesystem::directory_iterator(cache_path))
        if (entry.path().extension() == ".blob") blob = entry.path();
    REQUIRE_FALSE(blob.empty());
    // The same instance compares a found blob with the bytes it was given, so even one it wrote is checked.
    std::filesystem::permissions(blob, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    {
        std::ofstream corrupt(blob, std::ios::binary | std::ios::trunc);
        corrupt << "corrupted";
        REQUIRE(static_cast<bool>(corrupt));
    }
    auto retained = cache.store(payload("immutable"));
    CHECK_FALSE(retained.mapped());
    CHECK(contents(retained) == "immutable");
    std::ifstream read_back(blob, std::ios::binary);
    std::string disk(9, '\0');
    read_back.read(disk.data(), static_cast<std::streamsize>(disk.size()));
    CHECK(disk == "corrupted");
}

TEST_CASE("shared cache store: a key finds its bytes only while this instance can trust them") {
    test::ScratchDir dir("shared_store_find");
    const auto cache_path = std::filesystem::canonical(dir.path()) / "cache";
    std::optional<SharedFileCache::Key> key;
    SharedFileCache cache({cache_path, 1024});
    {
        const auto stored = cache.store(payload("found by its key"), &key);
        REQUIRE(stored.mapped());
        REQUIRE(key);
        CHECK(key->size == stored.bytes().size());
        const auto live = cache.find(*key);
        REQUIRE(live);
        CHECK(live->bytes().data() == stored.bytes().data());
    }
    // Nobody maps it now: the blob on disk serves, which this instance wrote.
    const auto hashes = cache.stats().hashes;
    {
        const auto mapped = cache.find(*key);
        REQUIRE(mapped);
        CHECK(mapped->mapped());
        CHECK(contents(*mapped) == "found by its key");
    }
    CHECK(cache.stats().hashes == hashes);
    auto shorter = *key;
    --shorter.size;
    CHECK_FALSE(cache.find(shorter));

    // Another instance has not checked that blob yet: not by its key, until it stored the same bytes itself.
    SharedFileCache other({cache_path, 1024});
    CHECK_FALSE(other.find(*key));
    CHECK(other.store(payload("found by its key")).mapped());
    CHECK(other.find(*key));

    CHECK(cache.trim(0));
    CHECK_FALSE(cache.find(*key));

    SharedFileCache disabled({cache_path / "disabled", 0});
    CHECK_FALSE(disabled.store(payload("private"), &key).mapped());
    CHECK_FALSE(key);
}

TEST_CASE("shared cache store: bytes stored once are neither made nor hashed again") {
    test::ScratchDir dir("shared_store_once");
    const auto cache_path = std::filesystem::canonical(dir.path()) / "cache";
    auto cache = std::make_shared<SharedFileCache>(SharedFileCache::Options{cache_path, 1024});
    std::atomic<int> made{0};
    const auto loader = stored_once(cache, [&made] {
        ++made;
        return payload("unpacked member");
    });
    CHECK(contents(loader()) == "unpacked member");
    CHECK(made == 1);
    CHECK(cache->stats().hashes == 1);
    const auto copy = loader; // shares the key
    for (int i = 0; i < 3; ++i) {
        const auto again = copy();
        CHECK(again.mapped());
        CHECK(contents(again) == "unpacked member");
    }
    CHECK(made == 1);
    CHECK(cache->stats().hashes == 1);

    // A trim between two calls takes the blob: it is made again, once.
    CHECK(cache->trim(0));
    CHECK(only_blob(cache_path).empty());
    CHECK(contents(loader()) == "unpacked member");
    CHECK(contents(loader()) == "unpacked member");
    CHECK(made == 2);
    CHECK(cache->stats().hashes == 2);
    CHECK_FALSE(only_blob(cache_path).empty());

    // Removed from outside, as another client's trim does.
    CHECK(std::filesystem::remove(only_blob(cache_path)));
    CHECK(contents(loader()) == "unpacked member");
    CHECK(made == 3);
}

TEST_CASE("shared cache store: without a usable cache the bytes are made at each call") {
    test::ScratchDir dir("shared_store_once_private");
    int made = 0;
    const auto make = [&made] {
        ++made;
        return payload("private member");
    };
    const auto off = stored_once(nullptr, make);
    for (int i = 0; i < 2; ++i) {
        const auto bytes = off();
        CHECK_FALSE(bytes.mapped());
        CHECK(contents(bytes) == "private member");
    }
    CHECK(made == 2);
    const auto small = stored_once(std::make_shared<SharedFileCache>(SharedFileCache::Options{
        std::filesystem::canonical(dir.path()) / "cache", 4}), make);
    for (int i = 0; i < 2; ++i) CHECK(contents(small()) == "private member");
    CHECK(made == 4);
}

TEST_CASE("shared cache store: several threads load bytes stored once while trims take them away") {
    test::ScratchDir dir("shared_store_once_threads");
    const auto cache_path = std::filesystem::canonical(dir.path()) / "cache";
    auto cache = std::make_shared<SharedFileCache>(SharedFileCache::Options{cache_path, 1024});
    const auto loader = stored_once(cache, [] { return payload("read by many threads"); });
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 50; ++i) {
                if (t == 0 && i % 10 == 9) (void)cache->trim(0);
                if (contents(loader()) != "read by many threads") ++wrong;
            }
        });
    for (auto& thread : threads) thread.join();
    CHECK(wrong == 0);
}

TEST_CASE("shared cache store: item_locks serialize concurrent writers and recover on lock release") {
    test::ScratchDir dir("shared_store_item_locks");
    const auto cache_path = std::filesystem::canonical(dir.path()) / "cache";
    const auto data = payload("shared box collision bytes");

    std::atomic<int> mapped_count{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            SharedFileCache::Options opts;
            opts.directory = cache_path;
            opts.budget_bytes = 4096;
            opts.wait_timeout = std::chrono::seconds(5);
            opts.item_locks = true;
            SharedFileCache cache(opts);
            auto stored = cache.store(data);
            if (stored.mapped() && contents(stored) == "shared box collision bytes") ++mapped_count;
        });
    }
    for (auto& th : threads) th.join();
    CHECK(mapped_count == 4);
    CHECK(std::filesystem::is_regular_file(only_blob(cache_path)));
}

TEST_CASE("shared cache store: item_locks wait for a held item lock and fall back on timeout") {
    test::ScratchDir dir("shared_store_item_lock_wait");
    const auto cache_path = std::filesystem::canonical(dir.path()) / "cache";
    REQUIRE(platform::prepare_private_cache_directory(cache_path));
    const auto data = payload("locked collision payload");
    const std::string key = to_hex(sha256(data));
    const auto lock_path = cache_path / (key + ".lock");

    // Hold the item lock briefly on this thread while a cache instance waits with a short timeout.
    auto held = platform::ScopedFileLock::try_acquire(lock_path, platform::FileLockMode::Exclusive);
    REQUIRE(held.has_value());
    {
        SharedFileCache::Options opts;
        opts.directory = cache_path;
        opts.budget_bytes = 4096;
        opts.wait_timeout = std::chrono::milliseconds(50);
        opts.item_locks = true;
        SharedFileCache cache(opts);
        auto fallback = cache.store(data);
        CHECK_FALSE(fallback.mapped());
        CHECK(contents(fallback) == "locked collision payload");
    }
    // Releasing the OS lock (as when a crashed holder exits) lets the next store publish and map.
    held.reset();
    {
        SharedFileCache::Options opts;
        opts.directory = cache_path;
        opts.budget_bytes = 4096;
        opts.wait_timeout = std::chrono::seconds(2);
        opts.item_locks = true;
        SharedFileCache cache(opts);
        auto stored = cache.store(data);
        CHECK(stored.mapped());
        CHECK(contents(stored) == "locked collision payload");
    }
}
