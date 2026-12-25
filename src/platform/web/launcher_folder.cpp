#include "platform/web/launcher_folder.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/wasmfs.h>
#include <fcntl.h>
#include <sys/stat.h>

// Emscripten's own headers for a file system of one's own (system/lib/wasmfs).
#include "backend.h"
#include "wasmfs.h"

// One request, waited for on the calling thread: a worker's XMLHttpRequest may do that, and the program runs on workers
// alone. The answer goes to `to` (at most `room` bytes) and the error's name to `error` (16 bytes). Returns the answer's
// size, or -1 when the launcher did not answer.
EM_JS(int, hailstone_ask_launcher, (const char* query, const std::uint8_t* body, int size, std::uint8_t* to, int room, char* error), {
    try {
        const request = new XMLHttpRequest();
        request.open('POST', self.location.origin + '/data?' + UTF8ToString(query), false);
        request.responseType = 'arraybuffer';
        request.setRequestHeader('X-Hailstone-Fetch', '1');
        request.send(size ? HEAPU8.slice(body >>> 0, (body >>> 0) + size) : null); // send() refuses shared memory
        const name = request.getResponseHeader('X-Hailstone-Error');
        if (request.status !== 200 || name === null) return -1;
        stringToUTF8(name, error, 16);
        const answer = new Uint8Array(request.response);
        HEAPU8.set(answer.subarray(0, room), to >>> 0);
        return answer.length;
    } catch (failure) {
        return -1;
    }
});
EM_JS_DEPS(hailstone_launcher, "$UTF8ToString,$stringToUTF8");

namespace hailstone::platform {
namespace {

constexpr std::size_t kPiece = 8 * 1024 * 1024; // of one read or write

int error_number(std::string_view name) {
    static constexpr std::pair<std::string_view, int> kNumbers[] = {
        {"ENOENT", ENOENT},   {"EEXIST", EEXIST}, {"EACCES", EACCES}, {"EPERM", EPERM},   {"ENOTEMPTY", ENOTEMPTY},
        {"ENOTDIR", ENOTDIR}, {"EISDIR", EISDIR}, {"ENOSPC", ENOSPC}, {"EINVAL", EINVAL},
    };
    for (const auto& [known, number] : kNumbers)
        if (name == known) return number;
    return EIO;
}

std::string escaped(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '.' || c == '-' || c == '_')
            out += c;
        else
            out += std::format("%{:02X}", static_cast<unsigned>(static_cast<unsigned char>(c)));
    }
    return out;
}

// The size of the answer, of which `to` has as much as it holds, or a negative error number.
ssize_t ask(std::string_view op, const std::string& path, const std::string& more = {}, std::span<const std::uint8_t> body = {},
            std::span<std::uint8_t> to = {}) {
    const std::string query = std::format("op={}&path={}{}", op, escaped(path), more);
    char error[16] = "";
    const int size = hailstone_ask_launcher(query.c_str(), body.data(), static_cast<int>(body.size()), to.data(),
                                            static_cast<int>(to.size()), error);
    if (size < 0) return -EIO;
    if (error[0]) return -error_number(error);
    return size;
}

// Where a file is now. A folder that is renamed takes the files the program knows in it along.
class Place {
public:
    Place(std::shared_ptr<Place> folder, std::string name) : folder_(std::move(folder)), name_(std::move(name)) {}

    std::string path() const {
        std::lock_guard lock(mutex());
        std::string out = name_;
        for (const Place* at = folder_.get(); at && at->folder_; at = at->folder_.get()) out = at->name_ + "/" + out;
        return out;
    }
    std::string child(const std::string& name) const {
        const std::string here = path();
        return here == "." ? name : here + "/" + name;
    }
    void move(std::shared_ptr<Place> folder, std::string name) {
        std::lock_guard lock(mutex());
        folder_ = std::move(folder);
        name_ = std::move(name);
    }

private:
    static std::mutex& mutex() {
        static auto* one = new std::mutex; // used by threads that outlive main
        return *one;
    }
    std::shared_ptr<Place> folder_; // none: the Hailstone folder itself, named "."
    std::string name_;
};

struct Facts {
    bool folder = false;
    off_t size = 0;
    double changed = 0; // ms since 1970
};

// "d|f <tab> size <tab> time", and what follows it in a listing's line.
std::optional<Facts> read_facts(std::string_view line, std::string_view* name = nullptr) {
    Facts facts;
    long long size = 0, changed = 0;
    if (line.size() < 2 || line[1] != '\t') return std::nullopt;
    facts.folder = line[0] == 'd';
    const char* const end = line.data() + line.size();
    const auto first = std::from_chars(line.data() + 2, end, size);
    if (first.ec != std::errc{} || first.ptr == end || *first.ptr != '\t') return std::nullopt;
    const auto second = std::from_chars(first.ptr + 1, end, changed);
    if (second.ec != std::errc{}) return std::nullopt;
    facts.size = static_cast<off_t>(size);
    facts.changed = static_cast<double>(changed);
    if (name) {
        if (second.ptr == end || *second.ptr != '\t') return std::nullopt;
        *name = {second.ptr + 1, end};
    }
    return facts;
}

std::optional<Facts> stat_of(const std::string& path, int& error) {
    std::uint8_t line[64];
    const ssize_t size = ask("stat", path, {}, {}, line);
    if (size < 0 || size > static_cast<ssize_t>(sizeof line)) {
        error = size < 0 ? static_cast<int>(size) : -EIO;
        return std::nullopt;
    }
    auto facts = read_facts({reinterpret_cast<const char*>(line), static_cast<std::size_t>(size)});
    if (!facts) error = -EIO;
    return facts;
}

// Each call names the file anew, so the launcher keeps nothing open: Windows would not replace an open file.
//
// A request takes about half a millisecond, and every window of the interface loads the shared scripts for itself: over
// a thousand times each at a start. So what is known of a file is good for kKnownFor, and a small file's bytes stay until
// it has changed. A file changed by another program shows that much later.
class LauncherFile : public wasmfs::DataFile {
public:
    LauncherFile(mode_t mode, wasmfs::backend_t backend, std::shared_ptr<Place> where, double changed)
        : DataFile(mode, backend), place(std::move(where)) {
        mtime = changed;
    }
    const std::shared_ptr<Place> place;

private:
    // Streams and the zip reader take a few KB at a time.
    static constexpr std::size_t kBlock = 256 * 1024;
    static constexpr off_t kSmall = 128 * 1024; // kept while closed
    static constexpr double kKnownFor = 1000;   // ms

    // What is on the disk. While the client has the file open for writing it is the only writer.
    int look() {
        const double now = emscripten_get_now();
        if (written_ || (known_at_ != 0 && now - known_at_ < kKnownFor)) return 0;
        int error = 0;
        const auto facts = stat_of(place->path(), error); // gone, for one removed outside
        if (!facts) {
            known_at_ = 0;
            return error;
        }
        if (facts->size != size_ || facts->changed != disk_time_) block_.clear();
        size_ = facts->size;
        mtime = disk_time_ = facts->changed;
        known_at_ = now;
        return 0;
    }
    void changed() {
        block_.clear();
        known_at_ = 0;
        mtime = emscripten_date_now();
    }

    int open(wasmfs::oflags_t flags) override {
        int error = look();
        // Another program removed it, and wasmfs still knows it: a writer (a log's next line) makes it again.
        if (error == -ENOENT && (flags & O_ACCMODE) != O_RDONLY) {
            size_ = 0;
            error = static_cast<int>(ask("create", place->path(), "&mode=644"));
        }
        if (error) return error;
        if ((flags & O_ACCMODE) != O_RDONLY) written_ = true; // until all have closed it: wasmfs does not say who does
        ++open_;
        return 0;
    }
    int close() override {
        if (--open_ == 0) {
            if (written_) known_at_ = 0; // its time on the disk is the disk's own
            written_ = false;
            if (size_ > kSmall) block_ = {};
        }
        return 0;
    }
    // The file's lock is held by the caller.
    ssize_t read(std::uint8_t* to, std::size_t length, off_t offset) override {
        if (offset < 0) return -EINVAL;
        length = std::min(length, kPiece);
        if (written_ || length >= kBlock) return fetch({to, length}, offset);
        const auto end = block_at_ + static_cast<off_t>(block_.size());
        if (block_.empty() || offset < block_at_ || offset + static_cast<off_t>(length) > end) {
            if (offset >= size_) return 0;
            if (offset < block_at_ || offset >= end || end < size_) {
                block_at_ = size_ <= kSmall ? 0 : offset;
                block_.resize(static_cast<std::size_t>(std::min<off_t>(kBlock, size_ - block_at_)));
                const ssize_t got = fetch(block_, block_at_);
                block_.resize(static_cast<std::size_t>(std::max<ssize_t>(got, 0)));
                if (got < 0) return got;
            }
        }
        const auto at = static_cast<std::size_t>(offset - block_at_);
        if (at >= block_.size()) return 0; // shorter now than it was
        length = std::min(length, block_.size() - at);
        std::copy_n(block_.data() + at, length, to);
        return static_cast<ssize_t>(length);
    }
    ssize_t fetch(std::span<std::uint8_t> to, off_t offset) {
        return ask("read", place->path(), std::format("&at={}&size={}", static_cast<long long>(offset), to.size()), {}, to);
    }
    ssize_t write(const std::uint8_t* from, std::size_t length, off_t offset) override {
        if (offset < 0) return -EINVAL;
        length = std::min(length, kPiece);
        const ssize_t error = ask("write", place->path(), std::format("&at={}", static_cast<long long>(offset)), {from, length});
        if (error < 0) return error;
        changed();
        size_ = std::max(size_, offset + static_cast<off_t>(length));
        return static_cast<ssize_t>(length);
    }
    int flush() override { return static_cast<int>(ask("sync", place->path())); }
    off_t getSize() override {
        const int error = look(); // it brings mtime up to date too, for the stat() this answers
        return error && !open_ ? error : size_;
    }
    int setSize(off_t size) override {
        const auto error = static_cast<int>(ask("resize", place->path(), std::format("&size={}", static_cast<long long>(size))));
        if (error < 0) return error;
        changed();
        size_ = size;
        return 0;
    }

    int open_ = 0;
    bool written_ = false; // open for writing, perhaps among other uses
    double known_at_ = 0; // when size_ was last asked for; 0: not known
    double disk_time_ = 0;
    off_t size_ = 0;
    off_t block_at_ = 0;
    std::vector<std::uint8_t> block_;
};

class LauncherDirectory : public wasmfs::Directory {
public:
    LauncherDirectory(mode_t mode, wasmfs::backend_t backend, std::shared_ptr<Place> where, double changed)
        : Directory(mode, backend), place(std::move(where)) {
        mtime = changed;
    }
    const std::shared_ptr<Place> place;

private:
    std::shared_ptr<Place> at(const std::string& name) { return std::make_shared<Place>(place, name); }

    std::shared_ptr<wasmfs::File> getChild(const std::string& name) override {
        int error = 0;
        const auto facts = stat_of(place->child(name), error);
        if (!facts) return nullptr;
        if (facts->folder) return std::make_shared<LauncherDirectory>(0777, getBackend(), at(name), facts->changed);
        return std::make_shared<LauncherFile>(0666, getBackend(), at(name), facts->changed);
    }
    std::shared_ptr<wasmfs::DataFile> insertDataFile(const std::string& name, mode_t mode) override {
        if (ask("create", place->child(name), std::format("&mode={:o}", mode & 0777)) < 0) return nullptr;
        return std::make_shared<LauncherFile>(0666, getBackend(), at(name), emscripten_date_now());
    }
    std::shared_ptr<wasmfs::Directory> insertDirectory(const std::string& name, mode_t mode) override {
        if (ask("mkdir", place->child(name), std::format("&mode={:o}", mode & 0777)) < 0) return nullptr;
        return std::make_shared<LauncherDirectory>(0777, getBackend(), at(name), emscripten_date_now());
    }
    std::shared_ptr<wasmfs::Symlink> insertSymlink(const std::string&, const std::string&) override { return nullptr; }

    int insertMove(const std::string& name, std::shared_ptr<wasmfs::File> file) override {
        const auto& moved = file->is<wasmfs::DataFile>() ? std::static_pointer_cast<LauncherFile>(file)->place
                                                 : std::static_pointer_cast<LauncherDirectory>(file)->place;
        if (const auto error = ask("rename", moved->path(), "&to=" + escaped(place->child(name))); error < 0)
            return static_cast<int>(error);
        moved->move(place, name);
        return 0;
    }
    int removeChild(const std::string& name) override {
        const auto error = static_cast<int>(ask("remove", place->child(name)));
        return error == -ENOENT ? 0 : error;
    }
    ssize_t getNumEntries() override {
        auto entries = getEntries();
        if (const int error = entries.getError()) return error;
        return static_cast<ssize_t>(entries->size());
    }
    MaybeEntries getEntries() override {
        std::vector<std::uint8_t> text(16 * 1024);
        ssize_t size = 0;
        while ((size = ask("list", place->path(), {}, {}, text)) > static_cast<ssize_t>(text.size()))
            text.resize(static_cast<std::size_t>(size) + 1024);
        if (size < 0) return {static_cast<int>(size)};
        std::vector<Entry> entries;
        std::string_view rest{reinterpret_cast<const char*>(text.data()), static_cast<std::size_t>(size)};
        while (!rest.empty()) {
            const auto line = rest.substr(0, rest.find('\n'));
            rest.remove_prefix(std::min(rest.size(), line.size() + 1));
            std::string_view name;
            if (const auto facts = read_facts(line, &name))
                entries.push_back({std::string(name), facts->folder ? DirectoryKind : DataFileKind, 0});
        }
        return {std::move(entries)};
    }
};

// Asked only for the mounted folder itself; what is in it, its directories make.
class LauncherBackend : public wasmfs::Backend {
public:
    std::shared_ptr<wasmfs::DataFile> createFile(mode_t) override { return nullptr; }
    std::shared_ptr<wasmfs::Directory> createDirectory(mode_t) override {
        return std::make_shared<LauncherDirectory>(0777, this, std::make_shared<Place>(nullptr, "."), emscripten_date_now());
    }
    std::shared_ptr<wasmfs::Symlink> createSymlink(std::string) override { return nullptr; }
};

} // namespace

bool mount_launcher_folder(const char* mount) {
    if (!MAIN_THREAD_EM_ASM_INT({ return Module['launcher'] ? 1 : 0; })) return false; // the page's own Module has it
    // The public header names the same class outside its namespace.
    const auto backend = reinterpret_cast<::backend_t>(wasmfs::wasmFS.addBackend(std::make_unique<LauncherBackend>()));
    return wasmfs_create_directory(mount, 0777, backend) == 0;
}

} // namespace hailstone::platform
