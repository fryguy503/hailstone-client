#include "plugin/plugin_cache.h"

#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>
#include <thread>

#include "core/atomic_file.h"
#include "platform/shared_file.h"

namespace hailstone::plugin {
namespace {

namespace fs = std::filesystem;

bool holds(const fs::path& copy, const Sha256Digest& hash) {
    std::ifstream f(copy, std::ios::binary);
    if (!f) return false;
    std::ostringstream s;
    s << f.rdbuf();
    return sha256(s.view()) == hash;
}

// One lock for the whole folder, never removed (platform::ScopedFileLock): a lock file for each build would pile up.
// nullopt when another client keeps it past `wait`, or at once when the lock file cannot be made.
std::optional<platform::ScopedFileLock> wait_for_lock(const fs::path& path, std::chrono::milliseconds wait) {
    const auto deadline = std::chrono::steady_clock::now() + wait;
    for (;;) {
        if (auto lock = platform::ScopedFileLock::try_acquire(path, platform::FileLockMode::Exclusive,
                                                             platform::LockFolder::Ordinary))
            return lock;
        // try_acquire does not say why it failed. No file: it could not make one, and waiting would not help.
        std::error_code ec;
        if (!fs::exists(path, ec) || std::chrono::steady_clock::now() >= deadline) return std::nullopt;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

} // namespace

bool ensure_plugin_copy(const fs::path& copy, std::string_view bytes, const Sha256Digest& hash,
                        const PluginCopyOptions& options) {
    if (holds(copy, hash)) return true;
    // Held for the check and the write only, not while the library loads: nobody replaces a copy that is right.
    const auto lock = wait_for_lock(copy.parent_path() / "publish.lock", options.lock_wait);
    if (holds(copy, hash)) return true;
    if (options.write ? options.write(copy, bytes) : write_file_atomic(copy, bytes)) return true;
    // Another client (an older version, or one that gave up on the lock) may have put it there and loaded it. A few
    // looks: a virus scanner can hold a new file for a moment.
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (holds(copy, hash)) return true;
    }
    return false;
}

} // namespace hailstone::plugin
