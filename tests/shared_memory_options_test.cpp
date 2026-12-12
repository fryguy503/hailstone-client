// The Options window's Advanced tab: the shared asset cache's settings and its clear at the next start
// (app/shared_memory_options.h, SharedFileCache::clear and disk_bytes).

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "app/shared_memory_options.h"
#include "core/config.h"
#include "core/shared_file_cache.h"
#include "scratch_dir.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {
void write_file(const fs::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(static_cast<bool>(out));
}

std::size_t blob_count(const fs::path& directory) {
    std::size_t n = 0;
    for (const auto& entry : fs::directory_iterator(directory))
        if (entry.path().extension() == ".blob") ++n;
    return n;
}
} // namespace

TEST_CASE("shared memory options: read as the cache reads them at start, written to the assets keys") {
    Config c;
    CHECK(app::shared_memory_option(c, "shared_memory") == 0);
    CHECK(app::shared_memory_option(c, "shared_memory_cache_mb") == 1024);
    CHECK(app::shared_memory_option(c, "shared_memory_clear") == 0);
    CHECK_FALSE(app::shared_memory_option(c, "shadows"));
    CHECK_FALSE(app::set_shared_memory_option(c, "shadows", 1));

    REQUIRE(app::set_shared_memory_option(c, "shared_memory", 1));
    CHECK(c.get_string("assets.shared_memory") == "auto");
    CHECK(app::shared_memory_option(c, "shared_memory") == 1);
    REQUIRE(app::set_shared_memory_option(c, "shared_memory", 0));
    CHECK(c.get_string("assets.shared_memory") == "off");

    // The budget is held to the cache's range.
    app::set_shared_memory_option(c, "shared_memory_cache_mb", 4096);
    CHECK(c.get_int("assets.shared_memory_cache_mb", 0) == 4096);
    app::set_shared_memory_option(c, "shared_memory_cache_mb", 99999);
    CHECK(app::shared_memory_option(c, "shared_memory_cache_mb") == 16384);
    app::set_shared_memory_option(c, "shared_memory_cache_mb", 0);
    CHECK(c.get_int("assets.shared_memory_cache_mb", 0) == 1);

    // A hand-written budget of 0 turns the cache off (SharedFileCache::configured); sharing turned on again gets the
    // default size, and a budget above the range shows as the largest.
    c.set("assets.shared_memory", "auto");
    c.set_int("assets.shared_memory_cache_mb", 0);
    CHECK(app::shared_memory_option(c, "shared_memory") == 0);
    CHECK(app::shared_memory_option(c, "shared_memory_cache_mb") == 1024);
    app::set_shared_memory_option(c, "shared_memory", 1);
    CHECK(c.get_int("assets.shared_memory_cache_mb", 0) == 1024);
    c.set_int("assets.shared_memory_cache_mb", 50000);
    CHECK(app::shared_memory_option(c, "shared_memory_cache_mb") == 16384);

    app::set_shared_memory_option(c, "shared_memory_clear", 1);
    CHECK(app::shared_memory_option(c, "shared_memory_clear") == 1);
    app::set_shared_memory_option(c, "shared_memory_clear", 0);
    CHECK_FALSE(c.get("assets.shared_memory_clear"));

    // Every character's: hailstone.ini keeps them while a character's settings are attached.
    for (const char* key : {"assets.shared_memory", "assets.shared_memory_cache_mb", "assets.shared_memory_clear"}) {
        CAPTURE(key);
        CHECK(Config::is_shared_key(key));
    }
}

TEST_CASE("shared memory options: the clear at the next start empties the cache once, and only when asked") {
    test::ScratchDir dir("shared_memory_clear");
    const auto cache = fs::canonical(dir.path()) / "cache";
    const auto source = dir.path() / "asset.eqg";
    write_file(source, "shared asset payload");
    {
        SharedFileCache shared({cache, 1024});
        REQUIRE(shared.load(source));
    }
    write_file(cache / ".tmp-abandoned", "half written");
    REQUIRE(blob_count(cache) == 1);
    const auto before = SharedFileCache::disk_bytes(cache);
    REQUIRE(before);
    CHECK(*before == std::string_view("shared asset payload").size() + std::string_view("half written").size());

    Config c;
    CHECK(app::clear_shared_cache_if_asked(c, cache) == app::SharedCacheClear::NotAsked);
    CHECK(blob_count(cache) == 1);

    app::set_shared_memory_option(c, "shared_memory_clear", 1);
    CHECK(app::clear_shared_cache_if_asked(c, cache) == app::SharedCacheClear::Cleared);
    CHECK(blob_count(cache) == 0);
    CHECK_FALSE(fs::exists(cache / ".tmp-abandoned"));
    CHECK(SharedFileCache::disk_bytes(cache) == 0u);
    CHECK_FALSE(c.get("assets.shared_memory_clear")); // asked once
    CHECK(app::clear_shared_cache_if_asked(c, cache) == app::SharedCacheClear::NotAsked);

    // The cache builds again after a clear.
    SharedFileCache again({cache, 1024});
    auto bytes = again.load(source);
    REQUIRE(bytes);
    CHECK(bytes->mapped());
}

TEST_CASE("shared memory options: a clear with no cache folder succeeds and does not make one") {
    test::ScratchDir dir("shared_memory_clear_none");
    const auto cache = fs::canonical(dir.path()) / "cache";
    Config c;
    app::set_shared_memory_option(c, "shared_memory_clear", 1);
    CHECK(app::clear_shared_cache_if_asked(c, cache) == app::SharedCacheClear::Cleared);
    CHECK_FALSE(fs::exists(cache));
    CHECK(SharedFileCache::disk_bytes(cache) == 0u);
    CHECK_FALSE(c.get("assets.shared_memory_clear"));
}

TEST_CASE("shared memory options: both UI packs' Options windows have the shared cache rows") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find(std::string_view(pack) == "modern" ? "\"Files & Cache\"" : "\"Advanced\"") != std::string::npos);
        for (const char* name : {"\"shared_memory\"", "\"shared_memory_cache_mb\"", "\"shared_memory_clear\"",
                                 "\"shared_memory_disk_mb\""}) {
            CAPTURE(name);
            CHECK(text.find(name) != std::string::npos);
        }
    }
}
