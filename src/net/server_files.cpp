#include "net/server_files.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <system_error>

#include "core/atomic_file.h"
#include "core/binary_header.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/windows_names.h"
#include "plugin/policy.h"

namespace hailstone::net {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Programs, libraries and scripts: refused everywhere but Lua in scripts/ and this platform's libraries in plugins/
// (server_file_destination).
constexpr std::array kRefused{".exe", ".dll", ".so",  ".dylib", ".com", ".bat", ".cmd", ".ps1", ".sh", ".asi",
                              ".flt", ".lua", ".py",  ".js",    ".vbs", ".scr", ".msi", ".jar", ".app"};
constexpr std::array kLibraries{".dll", ".so", ".dylib"};
constexpr std::array kPlatforms{"windows-x64", "windows-arm64", "linux-x64",  "linux-arm64",
                                "macos-x64",   "macos-arm64",   "web-wasm32"};

#if defined(_WIN32)
#define HAILSTONE_OS "windows"
#elif defined(__APPLE__)
#define HAILSTONE_OS "macos"
#else
#define HAILSTONE_OS "linux"
#endif
#if defined(__EMSCRIPTEN__)
constexpr std::string_view kPlatform = "web-wasm32";
#elif defined(__aarch64__) || defined(_M_ARM64)
constexpr std::string_view kPlatform = HAILSTONE_OS "-arm64";
#else
constexpr std::string_view kPlatform = HAILSTONE_OS "-x64";
#endif
#undef HAILSTONE_OS

// The lower-cased name's extension when it is one of `list`'s, else "".
template <std::size_t N> std::string_view ext_in(std::string_view name, const std::array<const char*, N>& list) {
    for (std::string_view ext : list)
        if (name.size() > ext.size() && name.ends_with(ext)) return ext;
    return {};
}

// Match the numeric .so versions recognized by tools/make_addon.py. Server files
// have no bundled-library declaration, so these cannot travel as ordinary data.
bool versioned_library(std::string_view name) {
    const auto at = name.rfind(".so.");
    if (at == std::string_view::npos || at == 0) return false;
    bool digit = false;
    for (char c : name.substr(at + 4)) {
        if (c >= '0' && c <= '9') digit = true;
        else if (c == '.' && digit) digit = false;
        else return false;
    }
    return digit;
}

// The shape rules of is_safe_server_file_path, without the one on programs.
bool is_safe_path_shape(std::string_view path) {
    if (path.empty() || path.size() > kServerFilesMaxPath) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t end = path.find('/', start);
        if (end == std::string_view::npos) end = path.size();
        std::string_view part = path.substr(start, end - start);
        // Windows drops a trailing dot or space, so "evil.exe." would be written as evil.exe past the program rules;
        // device names (NUL, com1.txt) open a device. Both refused on every platform (core/windows_names.h).
        if (part.empty() || part.front() == '.' || is_windows_aliased_part(part)) return false;
        for (char c : part)
            if (static_cast<unsigned char>(c) < 0x20 || c == ':' || c == '\\' || c == '*' || c == '?' || c == '"' ||
                c == '<' || c == '>' || c == '|')
                return false;
        start = end + 1;
    }
    return true;
}

// 3: each line has the file's modification time. 2: without it. No header: from before scripts and plugins.
constexpr std::string_view kRecordHeader = "# hailstone server files 3";
constexpr std::string_view kRecordHeaderV2 = "# hailstone server files 2";
constexpr std::string_view kHashCacheHeader = "# hailstone file hashes 1";
constexpr std::string_view kLinksHeader = "# hailstone asset folder files 1";

// A file's size and modification time, to tell whether an asset folder's file is still the one hashed. The time's
// count is only compared on the machine that wrote it.
struct FileStamp {
    std::uint64_t size = 0;
    std::int64_t time = 0;
};
std::optional<FileStamp> file_stamp(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return std::nullopt;
    const auto size = fs::file_size(p, ec);
    if (ec) return std::nullopt;
    const auto time = fs::last_write_time(p, ec);
    if (ec) return std::nullopt;
    return FileStamp{size, static_cast<std::int64_t>(time.time_since_epoch().count())};
}

// A place in the profile's folder whose file may be read from the asset folder instead: one of assets/, not the
// loading screen's pictures, which are read from the profile's folder itself (ui/screen_pictures.h).
bool asset_folder_may_hold(std::string_view key) {
    return key.starts_with("assets/") && !key.starts_with("assets/loadingbackgrounds/");
}

struct LinkLine {
    std::string path;
    fs::path source;
    std::uint32_t size = 0;
    Sha256Digest sha256{};
    std::int64_t time = 0;
};

// asset_folder_files.txt: "<sha256 hex> <size> <time> <place>\t<file in the asset folder>" a line.
std::vector<LinkLine> read_links(const fs::path& file) {
    std::vector<LinkLine> out;
    std::ifstream in(file, std::ios::binary);
    std::string line;
    if (!std::getline(in, line) || !line.starts_with(kLinksHeader)) return out;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::string_view head = std::string_view(line).substr(0, tab);
        const auto a = head.find(' ');
        const auto b = a == std::string_view::npos ? a : head.find(' ', a + 1);
        const auto c = b == std::string_view::npos ? b : head.find(' ', b + 1);
        if (c == std::string_view::npos) continue;
        LinkLine l;
        auto sha = parse_sha256(head.substr(0, a));
        if (!sha) continue;
        l.sha256 = *sha;
        if (std::from_chars(head.data() + a + 1, head.data() + b, l.size).ec != std::errc{}) continue;
        if (std::from_chars(head.data() + b + 1, head.data() + c, l.time).ec != std::errc{}) continue;
        l.path = std::string(head.substr(c + 1));
        const std::string source = line.substr(tab + 1);
        l.source = fs::path(std::u8string(source.begin(), source.end()));
        if (!is_safe_path_shape(l.path) || !asset_folder_may_hold(lower(l.path)) || l.source.empty()) continue;
        out.push_back(std::move(l));
    }
    return out;
}

std::string megabytes(std::uint64_t bytes) {
    return std::format("{:.1f}", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

} // namespace

bool is_safe_server_file_path(std::string_view path) {
    if (!is_safe_path_shape(path)) return false;
    const auto name = lower(path.substr(path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1));
    return !versioned_library(name) && ext_in(name, kRefused).empty();
}

bool is_safe_file_path_shape(std::string_view path) { return is_safe_path_shape(path); }

std::string_view plugin_platform() { return kPlatform; }

std::optional<std::string> server_file_destination(std::string_view path, bool* other_platform,
                                                   std::string_view platform) {
    if (other_platform) *other_platform = false;
    if (!is_safe_path_shape(path)) return std::nullopt;
    std::string low = lower(path);
    std::string name = low.substr(low.rfind('/') == std::string::npos ? 0 : low.rfind('/') + 1);
    if (versioned_library(name)) return std::nullopt;
    std::string_view code = ext_in(name, kRefused);
    if (low == "hailstone.cfg") return std::string(path);
    if (low.starts_with("scripts/")) {
        if (!code.empty() && code != ".lua") return std::nullopt;
        return std::string(path);
    }
    if (low.starts_with("plugins/")) {
        std::string rest(path.substr(8));
        std::string folder = lower(rest.substr(0, rest.find('/')));
        if (rest.find('/') != std::string::npos &&
            std::find(kPlatforms.begin(), kPlatforms.end(), std::string_view(folder)) != kPlatforms.end()) {
            if (folder != platform) {
                if (other_platform) *other_platform = true;
                return std::nullopt;
            }
            rest.erase(0, folder.size() + 1);
        }
        // A .wasm is a library only in the browser build; elsewhere it is data, as it always was.
        const std::string_view library = plugin_extension(platform);
        if (name.size() > library.size() && !library.empty() && name.ends_with(library)) return "plugins/" + rest;
        if (std::string_view lib = ext_in(name, kLibraries); !lib.empty()) {
            if (other_platform) *other_platform = true;
            return std::nullopt;
        }
        // A plugin's Lua windows: plugins/<name>/ui/<pack>/... (plugin::UiBridge).
        if (code == ".lua" && lower(rest).find("/ui/") != std::string::npos &&
            lower(rest).find("/ui/") == rest.find('/'))
            return "plugins/" + rest;
        if (!code.empty()) return std::nullopt;
        return "plugins/" + rest;
    }
    if (!code.empty()) return std::nullopt;
    if (low.starts_with("assets/")) return "assets/" + std::string(path.substr(7));
    return "assets/" + std::string(path);
}

plugin::Rules cached_server_rules(const fs::path& profile_dir) {
    plugin::Rules rules;
    if (!profile_dir.empty()) {
        ServerFileSync record(profile_dir, {});
        std::vector<plugin::ListedFile> files;
        for (const auto& f : record.installed()) files.push_back({f.path, f.sha256});
        rules = plugin::server_rules(profile_dir, files);
    }
    rules.provisional = true;
    return rules;
}

std::optional<std::set<std::string>> server_asset_only(const fs::path& profile_dir, const plugin::Rules* ruled) {
    ServerFileSync record(profile_dir, {});
    std::vector<plugin::ListedFile> files;
    for (const auto& f : record.installed()) files.push_back({f.path, f.sha256});
    plugin::Rules read;
    if (!ruled) read = plugin::server_rules(profile_dir, files);
    const plugin::Rules& rules = ruled ? *ruled : read;
    if (!rules.configured || rules.player_assets) return std::nullopt;
    std::set<std::string> only;
    for (const auto& f : files)
        if (lower(f.path).starts_with("assets/")) only.insert(lower(f.path.substr(7)));
    for (const auto& l : asset_folder_links(profile_dir)) only.insert(lower(l.relative));
    return only;
}

std::vector<GameDir::OverlayLink> asset_folder_links(const fs::path& profile_dir) {
    std::vector<GameDir::OverlayLink> out;
    for (auto& l : read_links(profile_dir / "asset_folder_files.txt")) {
        // A file changed or gone since it was hashed is not the server's: the next sync downloads it.
        auto stamp = file_stamp(l.source);
        if (!stamp || stamp->size != l.size || stamp->time != l.time) continue;
        out.push_back({l.path.substr(7), std::move(l.source)});
    }
    return out;
}

bool asset_counts(const std::set<std::string>& only, std::string_view normalized) {
    constexpr std::array kTextures{".dds", ".bmp", ".tga", ".png", ".jpg", ".jpeg"};
    return only.contains(std::string(normalized)) || !ext_in(normalized, kTextures).empty();
}

// Hashes files on the file thread's reader (core::file_writer().read), one after another, handing each result back
// for the frame to take. A job gives the reader up after about 50 ms and queues itself again, so the client's other
// reads (folder polls) are not held up for a whole folder's hashing. Dropping the Hasher ends the work at the next
// read; the job holds its own reference to what it works on.
class ServerFileSync::Hasher {
public:
    using Result = std::pair<fs::path, std::optional<Sha256Digest>>;
    explicit Hasher(core::FileWriter& writer) { work_->writer = &writer; }
    ~Hasher() { work_->cancel = true; }

    void add(fs::path path, std::uint64_t size) {
        {
            std::lock_guard lock(work_->mutex);
            work_->queue.push_back(std::move(path));
            work_->bytes_total += size;
        }
        pump();
    }
    std::vector<Result> take() {
        std::lock_guard lock(work_->mutex);
        return std::exchange(work_->done, {});
    }
    // Something queued, being hashed, or done and not taken.
    bool busy() const {
        std::lock_guard lock(work_->mutex);
        return work_->posted || !work_->queue.empty() || !work_->done.empty();
    }
    bool wait(std::chrono::milliseconds timeout) {
        std::unique_lock lock(work_->mutex);
        return work_->cv.wait_for(lock, timeout, [&] { return !work_->done.empty() || !work_->posted; });
    }
    std::uint64_t bytes_total() const {
        std::lock_guard lock(work_->mutex);
        return work_->bytes_total;
    }
    std::uint64_t bytes_done() const { return work_->bytes_done.load(); }

private:
    struct Work {
        mutable std::mutex mutex;
        std::condition_variable cv;
        std::deque<fs::path> queue;
        std::vector<Result> done;
        bool posted = false; // a job is queued on the reader or running
        std::uint64_t bytes_total = 0;
        std::atomic<std::uint64_t> bytes_done{0};
        std::atomic<bool> cancel{false};
        core::FileWriter* writer = nullptr; // outlives the work (the client's, or a test's stopped after it)
        // The reader's alone (its jobs run one at a time): the file part hashed when a job gave the reader up.
        std::optional<fs::path> current;
        std::ifstream in;
        Sha256 hash;
        std::vector<char> buf;
    };

    void pump() {
        {
            std::lock_guard lock(work_->mutex);
            if (work_->posted || work_->queue.empty()) return;
            work_->posted = true;
        }
        post(work_);
    }
    static void post(std::shared_ptr<Work> w) {
        core::FileWriter& writer = *w->writer;
        writer.post_read([w = std::move(w)] { run(w); });
    }
    static void run(const std::shared_ptr<Work>& w) {
        const auto start = std::chrono::steady_clock::now();
        // Once the file thread has stopped (at exit) a job runs on its caller's thread: no point giving it up then.
        const bool slice = !w->writer->stopped();
        if (w->buf.empty()) w->buf.resize(std::size_t{1} << 20);
        while (!w->cancel) {
            if (!w->current) {
                std::lock_guard lock(w->mutex);
                if (w->queue.empty()) {
                    w->posted = false;
                    w->cv.notify_all();
                    return;
                }
                w->current = std::move(w->queue.front());
                w->queue.pop_front();
                w->in = std::ifstream(*w->current, std::ios::binary);
                w->hash = Sha256();
            }
            bool finished = !w->in;
            if (!finished) {
                w->in.read(w->buf.data(), static_cast<std::streamsize>(w->buf.size()));
                const auto n = static_cast<std::size_t>(w->in.gcount());
                if (n) w->hash.update(std::string_view(w->buf.data(), n));
                w->bytes_done += n;
                finished = !w->in;
            }
            if (finished) {
                std::optional<Sha256Digest> got;
                if (w->in.eof() && !w->in.bad()) got = w->hash.finish(); // unopened or a read error: none
                std::lock_guard lock(w->mutex);
                w->done.emplace_back(std::move(*w->current), got);
                w->current.reset();
                w->in = std::ifstream();
                w->cv.notify_all();
            }
            if (slice && std::chrono::steady_clock::now() - start > std::chrono::milliseconds(50)) {
                post(w);
                return;
            }
        }
        std::lock_guard lock(w->mutex);
        w->posted = false;
        w->cv.notify_all();
    }

    std::shared_ptr<Work> work_ = std::make_shared<Work>();
};

ServerFileSync::ServerFileSync(fs::path profile_dir, Send send, Limits limits, Scope scope)
    : dir_(std::move(profile_dir)), send_(std::move(send)), limits_(limits), scope_(scope) {
    if (scope_ == Scope::ConfigOnly) {
        limits_.max_file = std::min(limits_.max_file, kConfigOnlyMaxBytes);
        limits_.max_total = std::min(limits_.max_total, kConfigOnlyMaxBytes);
    }
}

ServerFileSync::~ServerFileSync() = default;

bool ServerFileSync::hashing() const { return hasher_ && hasher_->busy(); }

bool ServerFileSync::wait_for_disk(std::chrono::milliseconds timeout) {
    return !hasher_ || hasher_->wait(timeout);
}

void ServerFileSync::start(Clock::time_point now) {
    state_ = State::Listing;
    checks_.clear();
    hasher_.reset();
    hashed_.clear();
    rehash_.clear();
    list_.clear();
    list_id_ = total_ = 0;
    last_reply_ = now;
    core::file_writer().settle(record_file()); // note_late's save may still be queued
    std::error_code ec;
    list_timeout_ = fs::exists(record_file(), ec) ? Clock::duration(kKnownListTimeout) : Clock::duration(kListTimeout);
    send_(encode_server_files_list_request(0));
}

bool ServerFileSync::may_end_early() const {
    return state_ == State::Listing && list_.empty() && restarts_ == 0 && list_timeout_ == Clock::duration(kListTimeout);
}

void ServerFileSync::end_unanswered() {
    log::info("server files: no answer (a server without Hailstone's script)");
    state_ = State::NoAnswer;
}

void ServerFileSync::note_late(const ServerFilesReply& reply) {
    const auto* page = std::get_if<ServerFilesPage>(&reply);
    // The known list's timeout: there is a record already (start), or this has made one.
    const bool recorded = list_timeout_ == Clock::duration(kKnownListTimeout);
    if (state_ != State::NoAnswer || !page || page->total == 0 || recorded) return;
    log::warn("server files: the server's list came too late; the next login waits longer for it");
    list_timeout_ = kKnownListTimeout;
    record_.clear();
    core::file_writer().replace(record_file(), record_text()); // in play: the frame does not wait for the disk
}

void ServerFileSync::fail(std::string message) {
    log::warn("server files: {}", message);
    error_ = std::move(message);
    state_ = State::Failed;
    incoming_.clear(); // closes the files; what came stays in .download/ for the next try
    asks_.clear();
    hasher_.reset();
    rehash_.clear();
    save_hash_cache(); // what was hashed holds whatever became of the download
}

void ServerFileSync::handle(const ServerFilesReply& reply, Clock::time_point now) {
    if (finished() || state_ == State::Idle) return;
    last_reply_ = now;
    if (const auto* page = std::get_if<ServerFilesPage>(&reply)) {
        if (state_ != State::Listing) return;
        if (page->total == 0) {
            log::info("server files: the server has none to send");
            load_record();
            list_id_ = page->list_id;
            plan(now); // deletes what an earlier list brought
            return;
        }
        if (list_.empty()) {
            list_id_ = page->list_id;
            total_ = page->total;
            list_.reserve(total_);
        }
        if (page->list_id != list_id_ || page->total != total_ || page->first != list_.size()) {
            // The server's files changed while the list came: start again.
            if (++restarts_ > 3) return fail("the server's list of files keeps changing");
            start(now);
            return;
        }
        if (page->entries.empty() && list_.size() < total_) return fail("the server sent an empty page of its list");
        for (const auto& e : page->entries) list_.push_back(e);
        if (list_.size() < total_)
            send_(encode_server_files_list_request(static_cast<std::uint32_t>(list_.size())));
        else
            plan(now);
        return;
    }
    if (const auto* err = std::get_if<ServerFilesError>(&reply)) {
        // The server answers each request it holds for an old list with this error, up to kWindow of them: only
        // the first one for the current list lists again; the others, and any that come while listing, are left.
        if (state_ != State::Downloading || err->list_id != list_id_) return;
        if (err->code == kServerFilesStale && ++restarts_ <= 3) {
            log::info("server files: the server's files changed during the download; listing them again");
            incoming_.clear();
            asks_.clear();
            outstanding_ = 0;
            start(now);
            return;
        }
        std::string name = err->index < list_.size() ? list_[err->index].path : std::to_string(err->index);
        return fail(err->code == kServerFilesUnreadable ? "the server could not read " + name
                                                        : "the server's files keep changing");
    }
    const auto& chunk = std::get<ServerFilesChunk>(reply);
    if (state_ != State::Downloading || chunk.list_id != list_id_) return;
    auto it = incoming_.find(chunk.index);
    if (it == incoming_.end()) return;
    Incoming& in = *it->second;
    const ServerFileEntry& e = list_[chunk.index];
    std::uint32_t want = std::min<std::uint32_t>(kServerFilesChunkMax, e.size - std::min(e.size, chunk.offset));
    if (chunk.offset >= e.size || chunk.data.size() != want)
        return fail(std::format("{}: a piece at {} of {} bytes, {} expected", e.path, chunk.offset, chunk.data.size(), want));
    std::size_t piece = chunk.offset / kServerFilesChunkMax;
    if (chunk.offset % kServerFilesChunkMax != 0 || piece >= in.pending.size() || in.pending[piece] == 0) {
        // Also the first answer to a piece asked for again after all.
        log::debug("server files: {}: ignored a piece at {} that was not asked for", e.path, chunk.offset);
        return;
    }
    const std::uint64_t number = in.pending[piece];
    in.pending[piece] = 0;
    asks_.erase(number);
    --outstanding_;
    last_piece_ = now;
    in.out.seekp(chunk.offset);
    in.out.write(reinterpret_cast<const char*>(chunk.data.data()), static_cast<std::streamsize>(chunk.data.size()));
    if (!in.out) return fail("could not write " + (staging_dir() / dest_[chunk.index]).string());
    if (chunk.offset == in.next && in.in_order)
        in.hash.update(std::span<const std::byte>(chunk.data));
    else
        in.in_order = false;
    in.next = chunk.offset + want;
    in.received += want;
    bytes_done_ += want;
    rate_bytes_ += want;
    // A file that came out of order is hashed by update() alone, once a frame: the frame drains every chunk that came,
    // so a budget spent here would be spent once a chunk, not once a frame.
    if (in.received == e.size) received_file(chunk.index);
    // The server answers in the order asked: the pieces asked before this one that have not come were skipped.
    while (state_ == State::Downloading && !asks_.empty() && asks_.begin()->first < number)
        ask_again(asks_.begin()->first);
    if (state_ == State::Downloading) ask_more();
}

void ServerFileSync::ask(std::uint32_t index, std::uint32_t offset, std::uint32_t length, int tries) {
    std::uint64_t number = ++ask_number_;
    incoming_.at(index)->pending[offset / kServerFilesChunkMax] = number;
    asks_[number] = Ask{index, offset, length, tries};
    send_(encode_server_files_chunk_request(list_id_, index, offset, length));
}

void ServerFileSync::ask_again(std::uint64_t number) {
    auto it = asks_.find(number);
    if (it == asks_.end()) return;
    Ask a = it->second;
    asks_.erase(it);
    if (a.tries >= kChunkRetries)
        return fail(std::format("{}: the piece at {} did not come after {} requests", list_[a.index].path, a.offset,
                                a.tries));
    log::debug("server files: {}: asking again for the piece at {}", list_[a.index].path, a.offset);
    ask(a.index, a.offset, a.length, a.tries + 1);
}

void ServerFileSync::received_file(std::uint32_t index) {
    auto node = incoming_.extract(index);
    Incoming& in = *node.mapped();
    in.out.close();
    if (!in.in_order) {
        // A piece came again after later ones: the file is hashed from .download/ on the file thread, not here (a
        // large file would stop the frame).
        fs::path staged = staging_dir() / dest_[index];
        if (!hasher_) hasher_ = std::make_unique<Hasher>(writer_ ? *writer_ : core::file_writer());
        hasher_->add(staged, list_[index].size);
        rehash_[std::move(staged)] = index;
        return;
    }
    checked_file(index, in.hash.finish());
}

void ServerFileSync::checked_file(std::uint32_t index, const std::optional<Sha256Digest>& got) {
    const ServerFileEntry& e = list_[index];
    if (!got || *got != e.sha256) {
        std::error_code ec;
        fs::remove(staging_dir() / dest_[index], ec);
        return fail(e.path + " arrived damaged (its SHA-256 does not match the server's list)");
    }
    ready_.push_back(index);
    staged_[index] = true;
    if (ready_.size() == needed_.size()) commit();
}

void ServerFileSync::rehash() {
    if (!hasher_) return;
    for (auto& [path, got] : hasher_->take()) {
        auto it = rehash_.find(path);
        if (it == rehash_.end()) continue;
        const std::uint32_t index = it->second;
        rehash_.erase(it);
        checked_file(index, got);
        if (state_ != State::Downloading) return;
    }
}

void ServerFileSync::load_record() {
    record_.clear();
    std::ifstream in(record_file());
    std::string line;
    // A record without the header line came before scripts and plugins: its paths are in assets/. Version 2 has no
    // modification times: its files are taken as recorded once, and their times recorded then.
    int version = 1;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with(kRecordHeader)) version = 3;
        else if (line.starts_with(kRecordHeaderV2)) version = 2;
        // <sha256 hex> <size> [<time>] <path>
        auto a = line.find(' ');
        auto b = a == std::string::npos ? a : line.find(' ', a + 1);
        if (b == std::string::npos) continue;
        auto sha = parse_sha256(std::string_view(line).substr(0, a));
        if (!sha) continue;
        Recorded r;
        r.sha256 = *sha;
        if (std::from_chars(line.data() + a + 1, line.data() + b, r.size).ec != std::errc{}) continue;
        if (version == 3) {
            auto c = line.find(' ', b + 1);
            if (c == std::string::npos) continue;
            if (std::from_chars(line.data() + b + 1, line.data() + c, r.time).ec != std::errc{}) continue;
            b = c;
        }
        r.path = line.substr(b + 1);
        if (version == 1) r.path = "assets/" + r.path;
        if (is_safe_path_shape(r.path)) record_[lower(r.path)] = std::move(r);
    }
}

std::string ServerFileSync::record_text() const {
    std::string text(kRecordHeader);
    text += "\n# The files Hailstone downloaded from this server: SHA-256, size, modification time, path.\n";
    for (const auto& [key, r] : record_) text += std::format("{} {} {} {}\n", to_hex(r.sha256), r.size, r.time, r.path);
    return text;
}

void ServerFileSync::save_record() const {
    fs::path tmp = record_file();
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << record_text();
    }
    std::error_code ec;
    fs::rename(tmp, record_file(), ec);
    if (ec) log::warn("server files: could not write {}: {}", path_utf8(record_file()), ec.message());
}

void ServerFileSync::load_hash_cache() {
    hash_cache_loaded_ = true;
    if (hash_cache_file_.empty()) return;
    auto text = read_text_file(hash_cache_file_); // a save of it may be queued on the file thread
    if (!text || !text->starts_with(kHashCacheHeader)) return;
    // "<sha256 hex> <size> <time>\t<path>" a line.
    std::size_t at = 0;
    while (at < text->size() && hash_cache_.size() < kHashCacheMax) {
        std::size_t end = text->find('\n', at);
        if (end == std::string::npos) end = text->size();
        std::string_view line = std::string_view(*text).substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const auto tab = line.find('\t');
        const auto a = line.find(' ');
        const auto b = a == std::string_view::npos ? a : line.find(' ', a + 1);
        if (tab == std::string_view::npos || b == std::string_view::npos || b > tab) continue;
        Hashed h;
        auto sha = parse_sha256(line.substr(0, a));
        if (!sha) continue;
        h.sha256 = *sha;
        if (std::from_chars(line.data() + a + 1, line.data() + b, h.size).ec != std::errc{}) continue;
        if (std::from_chars(line.data() + b + 1, line.data() + tab, h.time).ec != std::errc{}) continue;
        hash_cache_[std::string(line.substr(tab + 1))] = h;
    }
}

void ServerFileSync::save_hash_cache() const {
    if (hash_cache_file_.empty() || !hash_cache_dirty_) return;
    std::string text(kHashCacheHeader);
    text += "\n";
    for (const auto& [path, h] : hash_cache_)
        text += std::format("{} {} {}\t{}\n", to_hex(h.sha256), h.size, h.time, path);
    // Several clients (a box set) may write it at once: each save is whole, and the last one stands. It is only a
    // cache, so what another client hashed in the meantime is at worst hashed again.
    core::file_writer().replace(hash_cache_file_, std::move(text));
}

void ServerFileSync::plan(Clock::time_point now) {
    if (record_.empty()) load_record();
    if (!hash_cache_loaded_) load_hash_cache();
    if (!links_loaded_) {
        links_loaded_ = true;
        links_.clear();
        for (auto& l : read_links(links_file())) {
            std::string key = lower(l.path); // (before the move: the assignment's right side goes first)
            links_[key] = Linked{std::move(l.path), std::move(l.source), l.size, l.sha256, l.time};
        }
    }
    new_links_.clear();
    needed_.clear();
    ready_.clear();
    staged_.assign(list_.size(), false);
    remove_.clear();
    bytes_total_ = bytes_done_ = 0;
    bytes_hashed_ = 0;
    std::unordered_map<std::string, fs::path> present = present_files();
    std::error_code ec;
    std::unordered_map<std::string, bool>& listed = listed_;
    listed.clear();
    std::size_t& refused = refused_;
    std::size_t& skipped = skipped_;
    refused = skipped = 0;
    checks_.clear();
    hasher_.reset();
    hashed_.clear();
    dest_.assign(list_.size(), std::string());
    for (std::uint32_t i = 0; i < list_.size(); ++i) {
        const ServerFileEntry& e = list_[i];
        if (scope_ == Scope::ConfigOnly && lower(e.path) != plugin::kServerCfgName) continue;
        bool other_platform = false;
        auto dest = server_file_destination(e.path, &other_platform);
        if (!dest) {
            if (other_platform) {
                ++skipped;
            } else {
                log::warn("server files: refused {}", e.path);
                ++refused;
            }
            continue;
        }
        if (e.size > limits_.max_file) {
            // A size in the list is the server's word alone (up to 4 GB a file, 65536 files): the bound is Hailstone's.
            log::warn("server files: refused {}: {} MB, more than the limit of {} MB a file", e.path, megabytes(e.size),
                      megabytes(limits_.max_file));
            ++refused;
            continue;
        }
        dest_[i] = *dest;
        std::string key = lower(*dest);
        if (listed.contains(key)) continue; // the same place twice (another case, or assets/x and x): the first
        listed[key] = true;
        Check c;
        c.index = i;
        c.key = key;
        if (auto p = present.find(key); p != present.end()) {
            if (auto stamp = file_stamp(p->second); stamp && stamp->size == e.size) {
                c.present = p->second;
                c.present_time = stamp->time;
                auto r = record_.find(key);
                // The record vouches for a file it has with the same hash, size and modification time (an older
                // record's, without a time, once). The access decision needs the current cfg, even if the cached file
                // was edited without changing its size.
                c.vouched = key != plugin::kServerCfgName && r != record_.end() && r->second.sha256 == e.sha256 &&
                            r->second.size == e.size && (r->second.time == stamp->time || r->second.time == 0);
                if (c.vouched) r->second.time = stamp->time;
            }
        }
        // The asset folder's file of the name, when its size matches: its hash from the cache, else hashed.
        if (asset_folder_ && asset_folder_may_hold(key)) {
            if (auto base = asset_folder_(std::string_view(*dest).substr(7))) {
                if (auto stamp = file_stamp(*base); stamp && stamp->size == e.size) {
                    c.base = *base;
                    c.base_time = stamp->time;
                    if (auto h = hash_cache_.find(path_utf8(*base));
                        h != hash_cache_.end() && h->second.size == stamp->size && h->second.time == stamp->time) {
                        c.base_hash = h->second.sha256;
                    } else if (auto l = links_.find(key); l != links_.end() && l->second.source == *base &&
                                                          l->second.size == stamp->size &&
                                                          l->second.time == stamp->time) {
                        c.base_hash = l->second.sha256; // (the cache was deleted)
                    }
                }
            }
        }
        if (c.vouched && c.base.empty()) continue; // the server's already, and nothing to free it for
        if (!c.vouched) {
            fs::path staged = staging_dir() / *dest;
            if (fs::exists(staged, ec) && fs::file_size(staged, ec) == e.size) c.staged = staged;
        }
        checks_.push_back(std::move(c));
    }
    // What decides a file is hashed on the file thread: a folder of large files nothing vouches for (copied in by
    // hand, or a first look at the asset folder) would otherwise stop the frame for as long as reading them takes.
    for (const Check& c : checks_) {
        const std::uint64_t size = list_[c.index].size;
        auto hash = [&](const fs::path& p) {
            if (p.empty() || hashed_.contains(p)) return;
            if (!hasher_) hasher_ = std::make_unique<Hasher>(writer_ ? *writer_ : core::file_writer());
            hashed_[p] = std::nullopt; // asked for
            hasher_->add(p, size);
        };
        if (!c.vouched) hash(c.present);
        if (!c.base_hash) hash(c.base);
        hash(c.staged); // (left by a broken-off download: rare, so hashed even when another may match first)
    }
    if (!verify()) {
        state_ = State::Verifying;
        return;
    }
    finish_plan(now);
}

bool ServerFileSync::verify() {
    if (hasher_) {
        for (auto& [path, got] : hasher_->take()) hashed_[path] = got;
        if (hasher_->busy()) return false;
        bytes_hashed_ += hasher_->bytes_total();
        hasher_.reset();
    }
    auto matches = [&](const fs::path& p, const Sha256Digest& want) {
        auto it = hashed_.find(p);
        return !p.empty() && it != hashed_.end() && it->second == want;
    };
    for (const Check& c : checks_) {
        const ServerFileEntry& e = list_[c.index];
        std::optional<Sha256Digest> base_hash = c.base_hash;
        if (!c.base.empty() && !base_hash) {
            if (auto it = hashed_.find(c.base); it != hashed_.end()) base_hash = it->second;
            if (base_hash) {
                hash_cache_[path_utf8(c.base)] = Hashed{e.size, c.base_time, *base_hash};
                hash_cache_dirty_ = true;
            }
        }
        const bool base_match = base_hash && *base_hash == e.sha256;
        if (c.vouched) {
            // The profile's copy is the server's: one the asset folder has too is deleted to free its space.
            if (base_match) new_links_[c.key] = Linked{dest_[c.index], c.base, e.size, e.sha256, c.base_time};
            continue;
        }
        if (matches(c.present, e.sha256)) {
            record_[c.key] = Recorded{dest_[c.index], e.size, e.sha256, c.present_time}; // the player's copy is the server's
            continue;
        }
        if (base_match) {
            new_links_[c.key] = Linked{dest_[c.index], c.base, e.size, e.sha256, c.base_time}; // not downloaded
            continue;
        }
        if (matches(c.staged, e.sha256)) {
            ready_.push_back(c.index); // came complete in an earlier download
            staged_[c.index] = true;
        }
        needed_.push_back(c.index);
    }
    return true;
}

void ServerFileSync::save_links() const {
    std::error_code ec;
    if (links_.empty()) {
        fs::remove(links_file(), ec);
        return;
    }
    fs::path tmp = links_file();
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << kLinksHeader << '\n';
        for (const auto& [key, l] : links_)
            out << to_hex(l.sha256) << ' ' << l.size << ' ' << l.time << ' ' << l.path << '\t' << path_utf8(l.source)
                << '\n';
    }
    fs::rename(tmp, links_file(), ec);
    if (ec) log::warn("server files: could not write {}: {}", path_utf8(links_file()), ec.message());
}

void ServerFileSync::finish_plan(Clock::time_point now) {
    checks_.clear();
    hashed_.clear();
    save_hash_cache(); // now, whatever becomes of the download
    const std::unordered_map<std::string, bool>& listed = listed_;
    const std::size_t refused = refused_, skipped = skipped_;
    // Checked in the list's order whether hashed at once or over several calls.
    std::sort(needed_.begin(), needed_.end());
    std::sort(ready_.begin(), ready_.end());
    for (std::uint32_t i : needed_) bytes_total_ += list_[i].size;
    for (const auto& [key, r] : record_)
        if (!listed.contains(key)) remove_.push_back(key);
    for (std::uint32_t i : ready_) bytes_done_ += list_[i].size;
    if (bytes_total_ > limits_.max_total)
        return fail(std::format("the server's files to download come to {} MB, more than the limit of {} MB",
                                megabytes(bytes_total_), megabytes(limits_.max_total)));
    log::info("server files: {} listed, {} to download ({} MB), {} already downloaded, {} in the asset folder, {} to "
              "delete, {} MB hashed{}{}",
              list_.size(), needed_.size() - ready_.size(), megabytes(bytes_total_ - bytes_done_), ready_.size(),
              new_links_.size(), remove_.size(), megabytes(bytes_hashed_),
              refused ? std::format(", {} refused", refused) : std::string(),
              skipped ? std::format(", {} for other platforms", skipped) : std::string());
    if (needed_.size() == ready_.size()) {
        commit();
        return;
    }
    state_ = State::Downloading;
    last_reply_ = now; // the chunk timeout counts from here, not from the list's last page before the hashing
    download_started_ = Clock::now();
    next_file_ = 0;
    next_offset_ = 0;
    outstanding_ = 0;
    asks_.clear();
    last_piece_ = now;
    rate_since_ = Clock::now();
    ask_more();
}

void ServerFileSync::ask_more() {
    while (outstanding_ < kWindow && next_file_ < needed_.size()) {
        std::uint32_t index = needed_[next_file_];
        const ServerFileEntry& e = list_[index];
        if (staged_[index]) {
            ++next_file_;
            next_offset_ = 0;
            continue;
        }
        if (next_offset_ == 0) {
            fs::path staged = staging_dir() / dest_[index];
            std::error_code ec;
            fs::create_directories(staged.parent_path(), ec);
            auto in = std::make_unique<Incoming>();
            in->pending.assign((std::size_t{e.size} + kServerFilesChunkMax - 1) / kServerFilesChunkMax, 0);
            in->out.open(staged, std::ios::binary | std::ios::trunc);
            if (!in->out) return fail("could not write " + staged.string());
            current_ = e.path;
            incoming_[index] = std::move(in);
            if (e.size == 0) {
                ++next_file_;
                received_file(index);
                if (state_ != State::Downloading) return;
                continue;
            }
        }
        std::uint32_t len = std::min(kServerFilesChunkMax, e.size - next_offset_);
        ask(index, next_offset_, len, 1);
        ++outstanding_;
        next_offset_ += len;
        if (next_offset_ >= e.size) {
            ++next_file_;
            next_offset_ = 0;
        }
    }
}

void ServerFileSync::commit() {
    std::error_code ec;
    std::unordered_map<std::string, fs::path> present = present_files();
    // Only the asset layer is read again (ClientApp::reload_server_files); scripts and plugins are read when run.
    auto asset = [](std::string_view key) { return key.starts_with("assets/"); };
    // Only forget a download once its file is gone. A failed sync keeps the on-disk record for retry.
    auto remove_file = [&](const fs::path& path) {
        fs::remove(path, ec);
        if (!ec) return true;
        fail("could not remove " + path_utf8(path) + ": " + ec.message());
        return false;
    };
    for (std::uint32_t i : ready_) {
        const ServerFileEntry& e = list_[i];
        std::string key = lower(dest_[i]);
        fs::path dst = dir_ / dest_[i];
        fs::create_directories(dst.parent_path(), ec);
        // The same name in another case would be a second file to GameDir's case-insensitive index.
        if (auto p = present.find(key); p != present.end() && p->second != dst && !remove_file(p->second)) return;
        ec.clear();
        fs::rename(staging_dir() / dest_[i], dst, ec);
        if (ec) return fail("could not move " + e.path + " into " + dst.string() + ": " + ec.message());
        auto stamp = file_stamp(dst);
        record_[key] = Recorded{dest_[i], e.size, e.sha256, stamp ? stamp->time : 0};
        if (asset(key)) changed_ = true;
    }
    for (const auto& key : remove_) {
        if (auto p = present.find(key); p != present.end()) {
            if (!remove_file(p->second)) return;
            if (asset(key)) changed_ = true;
        }
        record_.erase(key);
    }
    // A file read from the asset folder leaves no copy in the profile's folder (an earlier download, or one added by
    // hand), which GameDir would read instead.
    for (const auto& [key, l] : new_links_) {
        if (auto p = present.find(key); p != present.end()) {
            if (!remove_file(p->second)) return;
            changed_ = true;
        }
        record_.erase(key);
    }
    auto same = [](const auto& a, const auto& b) {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) {
                   return x.first == y.first && x.second.source == y.second.source;
               });
    };
    if (!same(links_, new_links_)) changed_ = true;
    links_ = new_links_;
    save_links();
    save_record();
    fs::remove_all(staging_dir(), ec);
    double secs = state_ == State::Downloading ? std::chrono::duration<double>(Clock::now() - download_started_).count() : 0;
    log::info("server files: {} installed, {} deleted{}", ready_.size(), remove_.size(),
              secs > 0 ? std::format(" ({} MB in {:.1f} s, {} MB/s)", megabytes(bytes_total_), secs,
                                     megabytes(static_cast<std::uint64_t>(static_cast<double>(bytes_total_) / secs)))
                       : std::string());
    state_ = State::Done;
}

std::unordered_map<std::string, fs::path> ServerFileSync::present_files() const {
    // By lower-cased place: EQ's names are case-insensitive (core/game_dir.h).
    std::unordered_map<std::string, fs::path> present;
    std::error_code ec;
    for (const char* sub : {"assets", "plugins", "scripts"})
        for (fs::recursive_directory_iterator it(dir_ / sub, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) present[lower(fs::relative(it->path(), dir_, ec).generic_string())] = it->path();
    ec.clear();
    for (const auto& e : fs::directory_iterator(dir_, ec))
        if (lower(e.path().filename().string()) == "hailstone.cfg" && e.is_regular_file(ec))
            present["hailstone.cfg"] = e.path();
    return present;
}

std::vector<ServerFileSync::Installed> ServerFileSync::installed() {
    if (record_.empty()) load_record();
    std::vector<Installed> out;
    out.reserve(record_.size());
    for (const auto& [key, r] : record_) out.push_back({r.path, r.sha256});
    return out;
}

void ServerFileSync::update(Clock::time_point now) {
    if (state_ == State::Verifying) {
        if (verify()) finish_plan(now);
        return;
    }
    if (state_ == State::Listing && now - last_reply_ > list_timeout_) {
        end_unanswered();
    }
    if (state_ == State::Downloading && !rehash_.empty()) {
        rehash();
        if (asks_.empty()) last_reply_ = now; // nothing asked for: the hashing is what is left, not a silent server
    }
    if (state_ == State::Downloading && now - last_reply_ > kChunkTimeout) {
        fail("the server stopped sending its files");
    } else if (state_ == State::Downloading && !asks_.empty() && now - last_piece_ >= kChunkRetry) {
        // Nothing for kChunkRetry: what is outstanding was lost (the last requests, with none after them to show
        // it). Asked for again in the order first asked. A piece asked kChunkRetries times is not asked again after
        // a silence, nor failed for it: a silent server is kChunkTimeout's to end, so it waits that out.
        last_piece_ = now;
        std::vector<std::uint64_t> silent;
        for (const auto& [number, a] : asks_)
            if (a.tries < kChunkRetries) silent.push_back(number);
        for (std::uint64_t number : silent) {
            ask_again(number);
            if (state_ != State::Downloading) break;
        }
    }
    if (state_ == State::Downloading && now - rate_since_ >= std::chrono::seconds(1)) {
        double secs = std::chrono::duration<double>(now - rate_since_).count();
        double r = static_cast<double>(rate_bytes_) / secs;
        rate_ = rate_ == 0 ? r : rate_ * 0.6 + r * 0.4;
        rate_bytes_ = 0;
        rate_since_ = now;
    }
}

std::string ServerFileSync::status() const {
    switch (state_) {
    case State::Listing: return "Checking the server's files";
    case State::Verifying: {
        // The files already on disk: the profile's, the asset folder's, a broken-off download's.
        const std::uint64_t total = hasher_ ? hasher_->bytes_total() : 0;
        if (total == 0) return "Checking the files on disk";
        return std::format("Checking the files on disk, {} of {} MB", megabytes(std::min(hasher_->bytes_done(), total)),
                           megabytes(total));
    }
    case State::Downloading:
        return std::format("{} of {} files, {} of {} MB{}", ready_.size(), needed_.size(), megabytes(bytes_done_),
                           megabytes(bytes_total_), rate_ > 0 ? std::format(" ({} MB/s)", megabytes(static_cast<std::uint64_t>(rate_))) : "");
    default: return {};
    }
}

float ServerFileSync::progress() const {
    if (state_ == State::Verifying && hasher_ && hasher_->bytes_total() > 0)
        return static_cast<float>(static_cast<double>(std::min(hasher_->bytes_done(), hasher_->bytes_total())) /
                                  static_cast<double>(hasher_->bytes_total()));
    if (state_ != State::Downloading || bytes_total_ == 0) return -1.0f;
    return static_cast<float>(static_cast<double>(bytes_done_) / static_cast<double>(bytes_total_));
}

} // namespace hailstone::net
