#include "app/shared_memory_options.h"

#include <algorithm>

#include "core/config.h"
#include "core/shared_file_cache.h"

namespace hailstone::app {
namespace {

constexpr std::string_view kModeKey = "assets.shared_memory";
constexpr std::string_view kBudgetKey = "assets.shared_memory_cache_mb";
constexpr std::string_view kClearKey = "assets.shared_memory_clear";

int stored_budget(const Config& config) { return config.get_int(kBudgetKey, kSharedCacheDefaultMib); }

} // namespace

std::optional<int> shared_memory_option(const Config& config, std::string_view name) {
    const int budget = stored_budget(config);
    // As SharedFileCache::configured reads them at start.
    if (name == "shared_memory") return config.get_string(kModeKey, "off") == "auto" && budget > 0 ? 1 : 0;
    if (name == "shared_memory_cache_mb")
        return budget > 0 ? std::min(budget, kSharedCacheMaxMib) : kSharedCacheDefaultMib;
    if (name == "shared_memory_clear") return config.get_bool(kClearKey, false) ? 1 : 0;
    return std::nullopt;
}

bool set_shared_memory_option(Config& config, std::string_view name, int value) {
    if (name == "shared_memory") {
        config.set(kModeKey, value != 0 ? "auto" : "off");
        if (value != 0 && stored_budget(config) <= 0) config.set_int(kBudgetKey, kSharedCacheDefaultMib);
    } else if (name == "shared_memory_cache_mb") {
        config.set_int(kBudgetKey, std::clamp(value, kSharedCacheMinMib, kSharedCacheMaxMib));
    } else if (name == "shared_memory_clear") {
        if (value != 0) config.set_bool(kClearKey, true);
        else config.erase(kClearKey);
    } else {
        return false;
    }
    return true;
}

SharedCacheClear clear_shared_cache_if_asked(Config& config, const std::filesystem::path& directory) {
    if (!config.get_bool(kClearKey, false)) return SharedCacheClear::NotAsked;
    config.erase(kClearKey);
    return SharedFileCache::clear(directory) ? SharedCacheClear::Cleared : SharedCacheClear::NotAll;
}

} // namespace hailstone::app
