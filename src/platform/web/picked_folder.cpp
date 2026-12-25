#include "platform/web/picked_folder.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <emscripten/wasmfs.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// Emscripten's own headers for a file system of one's own (system/lib/wasmfs).
#include "backend.h"
#include "memory_backend.h"
#include "wasmfs.h"

// "size<TAB>path" a line, malloc'd; the line's number is the file's index in Module.pickedFiles.
EM_JS(char*, hailstone_picked_list, (), {
    return stringToNewUTF8((Module['pickedFiles'] || []).map(f => f.file.size + '\t' + f.path).join('\n'));
});

// Addresses past 2 GB come in negative, hence the >>>.
EM_JS(void, hailstone_picked_read, (em_proxying_ctx* ctx, int index, std::uint8_t* to, int length, double offset, int* got), {
    Module['pickedFiles'][index].file.slice(offset, offset + length).arrayBuffer().then(bytes => {
        HEAPU8.set(new Uint8Array(bytes), to >>> 0);
        HEAP32[got >>> 2] = bytes.byteLength;
        _hailstone_picked_done(ctx);
    }, () => {
        HEAP32[got >>> 2] = -1;
        _hailstone_picked_done(ctx);
    });
});
EM_JS_DEPS(hailstone_picked, "$stringToNewUTF8");

extern "C" EMSCRIPTEN_KEEPALIVE void hailstone_picked_done(em_proxying_ctx* ctx) { emscripten_proxy_finish(ctx); }

namespace hailstone::platform {
namespace {

emscripten::ProxyingQueue& page_queue() {
    static auto* queue = new emscripten::ProxyingQueue; // used by threads that outlive main
    return *queue;
}

// The page's thread owns the File objects and only waits for events, so it does the reading.
ssize_t read_picked(int index, std::uint8_t* to, std::size_t length, off_t offset) {
    int got = -1;
    const bool ran = page_queue().proxySyncWithCtx(emscripten_main_runtime_thread_id(), [&](auto ctx) {
        hailstone_picked_read(ctx.ctx, index, to, static_cast<int>(length), static_cast<double>(offset), &got);
    });
    return ran && got >= 0 ? got : -EIO;
}

class PickedFile : public wasmfs::DataFile {
public:
    PickedFile(mode_t mode, wasmfs::backend_t backend, int index, off_t size)
        : DataFile(mode, backend), index_(index), size_(size) {}

private:
    // A stream reads a few KB at a time, and each trip to the page costs far more than the bytes.
    static constexpr std::size_t kBlock = 256 * 1024;

    int open(wasmfs::oflags_t) override { return 0; } // the file's mode refuses writers; creating it opens it for both
    int close() override {
        block_ = {};
        return 0;
    }
    // The file's lock is held by the caller.
    ssize_t read(std::uint8_t* to, std::size_t length, off_t offset) override {
        if (offset < 0 || offset >= size_) return 0;
        length = static_cast<std::size_t>(std::min<off_t>(static_cast<off_t>(length), size_ - offset));
        if (length >= kBlock) return read_picked(index_, to, length, offset);
        const auto end = block_at_ + static_cast<off_t>(block_.size());
        if (block_.empty() || offset < block_at_ || offset + static_cast<off_t>(length) > end) {
            block_.resize(static_cast<std::size_t>(std::min<off_t>(kBlock, size_ - offset)));
            block_at_ = offset;
            const auto got = read_picked(index_, block_.data(), block_.size(), offset);
            if (got != static_cast<ssize_t>(block_.size())) { // gone or changed on the disk since it was picked
                block_ = {};
                return -EIO;
            }
        }
        std::memcpy(to, block_.data() + (offset - block_at_), length);
        return static_cast<ssize_t>(length);
    }
    ssize_t write(const std::uint8_t*, std::size_t, off_t) override { return -EROFS; }
    int flush() override { return 0; }
    off_t getSize() override { return size_; }
    int setSize(off_t) override { return -EROFS; }

    int index_;
    off_t size_;
    off_t block_at_ = 0;
    std::vector<std::uint8_t> block_;
};

class PickedFolder : public wasmfs::Backend {
public:
    // The file the next createFile makes: wasmfs_create_file passes no more than a mode.
    int next_index = 0;
    off_t next_size = 0;

    std::shared_ptr<wasmfs::DataFile> createFile(mode_t mode) override {
        return std::make_shared<PickedFile>(mode, this, next_index, next_size);
    }
    std::shared_ptr<wasmfs::Directory> createDirectory(mode_t mode) override {
        return std::make_shared<wasmfs::MemoryDirectory>(mode, this);
    }
    std::shared_ptr<wasmfs::Symlink> createSymlink(std::string target) override {
        return std::make_shared<wasmfs::MemorySymlink>(target, this);
    }
};

void make_folders(const std::string& path, ::backend_t backend) {
    for (auto slash = path.find('/', 1); slash != std::string::npos; slash = path.find('/', slash + 1))
        wasmfs_create_directory(path.substr(0, slash).c_str(), 0777, backend); // refused where it exists
}

} // namespace

std::size_t mount_picked_folder(const char* mount) {
    auto owned = std::make_unique<PickedFolder>();
    auto* folder = owned.get();
    // The public header names the same class outside its namespace.
    const auto backend = reinterpret_cast<::backend_t>(wasmfs::wasmFS.addBackend(std::move(owned)));
    if (wasmfs_create_directory(mount, 0777, backend) != 0) throw std::runtime_error("cannot mount the game folder");

    char* raw = nullptr;
    page_queue().proxySync(emscripten_main_runtime_thread_id(), [&] { raw = hailstone_picked_list(); });
    const std::unique_ptr<char, decltype(&std::free)> list(raw, &std::free);
    std::string_view rest = raw ? raw : "";
    std::size_t made = 0;
    for (int index = 0; !rest.empty(); ++index) {
        const auto line = rest.substr(0, rest.find('\n'));
        rest.remove_prefix(std::min(rest.size(), line.size() + 1));
        long long size = 0;
        const auto tab = line.find('\t');
        if (tab == std::string_view::npos || std::from_chars(line.data(), line.data() + tab, size).ec != std::errc{}) continue;
        const auto path = std::string(mount) + "/" + std::string(line.substr(tab + 1));
        make_folders(path, backend);
        folder->next_index = index;
        folder->next_size = static_cast<off_t>(size);
        const int fd = wasmfs_create_file(path.c_str(), 0444, backend);
        if (fd < 0) continue;
        ::close(fd);
        ++made;
    }
    return made;
}

bool mount_browser_storage(const char* mount) {
    if (wasmfs_create_directory(mount, 0777, wasmfs_create_opfs_backend()) == 0) {
        // Asking for the storage fails only when it is used.
        const auto probe = std::string(mount) + "/.probe";
        if (const int fd = ::open(probe.c_str(), O_CREAT | O_RDWR, 0666); fd >= 0) {
            const bool wrote = ::write(fd, "x", 1) == 1;
            ::close(fd);
            ::unlink(probe.c_str());
            if (wrote) return true;
        }
        wasmfs_unmount(mount);
    }
    ::mkdir(mount, 0777);
    return false;
}

} // namespace hailstone::platform
