#include "core/atomic_file.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <sstream>
#include <system_error>
#include <thread>

#include "core/file_writer.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/profile.h"
#include "platform/durable_file.h"

namespace hailstone {
namespace {

AtomicCreate save_file_atomic(const std::filesystem::path& path, std::string_view text, bool replace) {
    const core::profile::Zone timed("synced write");
    namespace fs = std::filesystem;
    core::note_file_write(path); // (the guard: a save still made on the frame's thread)
    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    // A name no other writer (another thread, a second client) picks at the same time.
    static std::atomic<unsigned> serial{0};
    auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path tmp = path;
    tmp += ".tmp-" + std::to_string(stamp) + "-" + std::to_string(serial++);
    // On the disk before the rename (platform/durable_file.h): a power cut must leave the old file or the new one,
    // never an empty one the rename reached the disk before.
    if (!platform::write_file_synced(tmp, text)) {
        fs::remove(tmp, ec);
        log::warn("could not save {}: the write failed (disk full, or the folder is not writable)", path_utf8(path));
        return AtomicCreate::Failed;
    }
    if (!replace) {
        platform::create_file_synced(tmp, path, ec);
        std::error_code rm_ec;
        fs::remove(tmp, rm_ec);
        if (!ec) return AtomicCreate::Created;
        if (ec == std::errc::file_exists) return AtomicCreate::Exists;
        log::warn("could not save {}: {}", path_utf8(path), ec.message());
        return AtomicCreate::Failed;
    }
    platform::replace_file_synced(tmp, path, ec);
#ifdef _WIN32
    // Windows refuses the replace while another program has the file open without delete sharing (a second client
    // reading it, an editor, a virus scanner), which is usually over in a moment: a few more tries.
    for (int attempt = 0; ec && attempt < 5; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20 << attempt));
        platform::replace_file_synced(tmp, path, ec);
    }
#endif
    if (ec) {
        log::warn("could not save {}: {}", path_utf8(path), ec.message());
        std::error_code rm_ec;
        fs::remove(tmp, rm_ec);
        return AtomicCreate::Failed;
    }
    return AtomicCreate::Created;
}

} // namespace

bool write_file_atomic(const std::filesystem::path& path, std::string_view text) {
    return save_file_atomic(path, text, true) == AtomicCreate::Created;
}

AtomicCreate create_file_atomic(const std::filesystem::path& path, std::string_view text) {
    return save_file_atomic(path, text, false);
}

std::optional<std::string> read_text_file(const std::filesystem::path& path) {
    // Not the text from before a save still on its way (core/file_writer.h): the queued text itself when it is
    // known, else after waiting for the save.
    if (auto queued = core::file_writer().queued_text(path)) return queued;
    core::file_writer().settle(path);
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream s;
    s << in.rdbuf();
    return std::move(s).str();
}

std::optional<std::string> read_file_head(const std::filesystem::path& path, std::size_t size) {
    if (auto queued = core::file_writer().queued_text(path)) return queued->substr(0, size);
    core::file_writer().settle(path);
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string head(size, '\0');
    in.read(head.data(), static_cast<std::streamsize>(size));
    head.resize(static_cast<std::size_t>(in.gcount()));
    return head;
}

} // namespace hailstone
