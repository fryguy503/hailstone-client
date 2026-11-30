#pragma once

// The Options window's Advanced tab: the shared asset cache's settings (docs/layout.md "Shared archive memory"). They
// are hailstone.ini's, every character's (Config::is_shared_key keeps the assets. keys there), and read at start:
//   shared_memory           0 off, 1 on (assets.shared_memory=auto)
//   shared_memory_cache_mb  the cache's disk budget, kSharedCacheMinMib to kSharedCacheMaxMib MiB
//   shared_memory_clear     1: the cache's files are deleted at the next start, before it is used
// Hailstone's own; RoF2 has nothing like it.

#include <filesystem>
#include <optional>
#include <string_view>

namespace hailstone {
class Config;
}

namespace hailstone::app {

inline constexpr int kSharedCacheMinMib = 1;
inline constexpr int kSharedCacheMaxMib = 16384;
inline constexpr int kSharedCacheDefaultMib = 1024;

// One of the options above; nullopt for another name. A budget of 0 or below in hailstone.ini (the cache off) shows as
// off, with the default size.
std::optional<int> shared_memory_option(const Config& config, std::string_view name);
// Sets one of the options above in `config` (the caller saves it); false for another name. Turning sharing on over a
// budget of 0 or below gives it the default size.
bool set_shared_memory_option(Config& config, std::string_view name, int value);

enum class SharedCacheClear {
    NotAsked, // no clear was asked for
    Cleared,  // the folder holds no cache file now (or there was none)
    NotAll,   // some files stay: another client was publishing or maps them (Windows), or the folder is not private
};
// At start, before the cache is set up: the clear shared_memory_clear asked for, in `directory`. The request is erased
// from `config` whatever the outcome (the caller saves it), so a box set's running windows cannot make every start
// clear again.
SharedCacheClear clear_shared_cache_if_asked(Config& config, const std::filesystem::path& directory);

} // namespace hailstone::app
