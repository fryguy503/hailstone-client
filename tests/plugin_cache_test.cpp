// plugin/plugin_cache.h: the approved copy of a plugin, written once however many clients start together.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/atomic_file.h"
#include "platform/shared_file.h"
#include "platform/shared_library.h"
#include "plugin/plugin_cache.h"
#include "scratch_dir.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

std::string contents(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

std::optional<platform::ScopedFileLock> publish_lock(const fs::path& dir) {
    return platform::ScopedFileLock::try_acquire(dir / "publish.lock", platform::FileLockMode::Exclusive,
                                                 platform::LockFolder::Ordinary);
}

} // namespace

TEST_CASE("plugin cache: clients that start together write the copy once") {
    test::ScratchDir dir("plugin_cache");
    const fs::path copy = dir.path() / "0123456789abcdef_Test.dll";
    const std::string bytes(200000, 'p');
    const auto hash = sha256(bytes);
    std::atomic<int> writes{0}, good{0};
    std::atomic<bool> go{false};
    plugin::PluginCopyOptions options;
    options.lock_wait = std::chrono::seconds(60); // a slow machine must not reach the write without the lock
    options.write = [&](const fs::path& path, std::string_view text) {
        ++writes;
        return write_file_atomic(path, text);
    };
    std::vector<std::thread> clients;
    for (int i = 0; i < 24; ++i)
        clients.emplace_back([&] {
            while (!go) std::this_thread::yield();
            if (plugin::ensure_plugin_copy(copy, bytes, hash, options)) ++good;
        });
    go = true;
    for (auto& t : clients) t.join();
    CHECK(good == 24);
    CHECK(writes == 1);
    CHECK(contents(copy) == bytes);
    // The copy and the lock, no temporary file.
    CHECK(std::distance(fs::directory_iterator(dir.path()), fs::directory_iterator()) == 2);
    CHECK(publish_lock(dir.path())); // let go of
}

TEST_CASE("plugin cache: a right copy is used as it is, a wrong one is replaced") {
    test::ScratchDir dir("plugin_cache");
    const fs::path copy = dir.path() / "0123456789abcdef_Test.dll";
    const std::string bytes = "the plugin";
    int writes = 0;
    plugin::PluginCopyOptions options;
    options.write = [&](const fs::path& path, std::string_view text) {
        ++writes;
        return write_file_atomic(path, text);
    };
    std::ofstream(copy, std::ios::binary) << "the plu";
    CHECK(plugin::ensure_plugin_copy(copy, bytes, sha256(bytes), options));
    CHECK(writes == 1);
    CHECK(contents(copy) == bytes);
    CHECK(plugin::ensure_plugin_copy(copy, bytes, sha256(bytes), options));
    CHECK(writes == 1);
}

TEST_CASE("plugin cache: a lock that is never let go of, or cannot be made, does not stop a load") {
    test::ScratchDir dir("plugin_cache");
    const fs::path copy = dir.path() / "0123456789abcdef_Test.dll";
    const std::string bytes = "the plugin";
    plugin::PluginCopyOptions options;
    options.lock_wait = std::chrono::milliseconds(30);
    std::optional<platform::ScopedFileLock> held;
    SUBCASE("held") {
        held = publish_lock(dir.path());
        REQUIRE(held);
    }
    SUBCASE("cannot be made") { fs::create_directories(dir.path() / "publish.lock"); }
    CHECK(plugin::ensure_plugin_copy(copy, bytes, sha256(bytes), options));
    CHECK(contents(copy) == bytes);
}

TEST_CASE("plugin cache: a failed write is no failure when another client loaded the right copy") {
    test::ScratchDir dir("plugin_cache");
    const fs::path built(HAILSTONE_EXAMPLE_PLUGIN);
    const fs::path copy = dir.path() / ("0123456789abcdef_" + built.filename().string());
    const std::string bytes = contents(built);
    REQUIRE_FALSE(bytes.empty());
    void* loaded = nullptr;
    bool replaced = false;
    plugin::PluginCopyOptions options;
    options.write = [&](const fs::path& path, std::string_view text) {
        // The other client gets there first and loads it. Windows then refuses to replace the file.
        if (!write_file_atomic(path, text)) return false;
        std::string error;
        loaded = platform::load_library(path, &error);
        CHECK_MESSAGE(loaded != nullptr, error);
        replaced = write_file_atomic(path, text);
        return false;
    };
    CHECK(plugin::ensure_plugin_copy(copy, bytes, sha256(bytes), options));
#if defined(_WIN32)
    CHECK_FALSE(replaced);
#else
    CHECK(replaced);
#endif
    platform::unload_library(loaded);
}

TEST_CASE("plugin cache: a write that fails with no right copy there is a failure") {
    test::ScratchDir dir("plugin_cache");
    const fs::path copy = dir.path() / "0123456789abcdef_Test.dll";
    const std::string bytes = "the plugin";
    plugin::PluginCopyOptions options;
    options.write = [](const fs::path&, std::string_view) { return false; };
    CHECK_FALSE(plugin::ensure_plugin_copy(copy, bytes, sha256(bytes), options));
    std::ofstream(copy, std::ios::binary) << "other bytes";
    CHECK_FALSE(plugin::ensure_plugin_copy(copy, bytes, sha256(bytes), options));
}
