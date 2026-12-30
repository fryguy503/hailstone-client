#pragma once

// Putting a plugin's approved copy into the plugin cache (cache/plugins/), which every running Hailstone shares.

#include <chrono>
#include <filesystem>
#include <functional>
#include <string_view>

#include "core/sha256.h"

namespace hailstone::plugin {

struct PluginCopyOptions {
    // How long to wait for another client that is writing a copy. After it the copy is written without the lock.
    std::chrono::milliseconds lock_wait{3000};
    // Writes the copy; empty: write_file_atomic. The tests put another client's work in here.
    std::function<bool(const std::filesystem::path&, std::string_view)> write;
};

// Makes sure `copy` holds `bytes`, whose SHA-256 is `hash`; its folder must exist. A copy that is right already is
// left alone, without a lock. Else one client at a time writes, under publish.lock in the same folder, and looks again
// once it has the lock: when a box set starts together, the first client writes the copy and the others use it.
// Windows cannot replace a DLL another client has loaded, so a write that fails is no failure when the right copy is
// there by then. False only when `copy` does not hold the bytes.
bool ensure_plugin_copy(const std::filesystem::path& copy, std::string_view bytes, const Sha256Digest& hash,
                        const PluginCopyOptions& options = {});

} // namespace hailstone::plugin
