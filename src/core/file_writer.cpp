#include "core/file_writer.h"

#include <algorithm>
#include <exception>
#include <string_view>
#include <system_error>

#include "core/atomic_file.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/profile.h"
#include "core/program_thread.h"
#include "platform/process.h"
#include "platform/thread_name.h"

namespace hailstone::core {

namespace {
constexpr std::size_t kFileBuffer = 64 * 1024;
constexpr std::size_t kMaxOpenFiles = 8;
// A save that failed (a full disk, a file another program holds) is tried again after 2, 4, 8 and 16 s, then given
// up with a warning (Retries::Few) or tried once a minute (UntilSaved); a newer text for the path starts over.
constexpr int kQuickAttempts = 5;
constexpr std::chrono::seconds kSlowRetry{60};

std::chrono::seconds retry_wait(int attempts) {
    return attempts < kQuickAttempts ? std::chrono::seconds(1 << attempts) : kSlowRetry;
}

// nullopt: the disk does not say (no right to look, a read error).
std::optional<FileStamp> stamp_of(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::file_type type = fs::status(path, ec).type();
    if (type == fs::file_type::none || type == fs::file_type::unknown) return std::nullopt;
    FileStamp stamp;
    if (type != fs::file_type::regular) return stamp;
    stamp.exists = true;
    stamp.size = fs::file_size(path, ec);
    if (!ec) stamp.mtime = fs::last_write_time(path, ec);
    return ec ? std::nullopt : std::optional(stamp);
}

std::size_t text_hash(std::string_view text) { return std::hash<std::string_view>{}(text); }

constexpr const char* kQueueWait = "wait for the file writer's queue"; // zones (core/profile.h)
constexpr const char* kFileWait = "wait for a file being written";

std::mutex g_frame_writes_mutex;
FrameThreadWrites g_frame_writes;
std::vector<std::string> g_frame_writes_named; // the files already named in the log
constexpr std::size_t kNamedLimit = 64;
} // namespace

void note_file_write(const std::filesystem::path& path) {
    if (!on_program_thread()) return;
    const std::string name = path_utf8(path);
    bool first = false;
    {
        std::lock_guard lock(g_frame_writes_mutex);
        ++g_frame_writes.count;
        g_frame_writes.last = name;
        if (g_frame_writes_named.size() < kNamedLimit &&
            std::find(g_frame_writes_named.begin(), g_frame_writes_named.end(), name) == g_frame_writes_named.end()) {
            g_frame_writes_named.push_back(name);
            first = true;
        }
    }
    if (first) log::debug("file: {} saved on the frame's thread, not the file thread (core/file_writer.h)", name);
}

FrameThreadWrites frame_thread_writes() {
    std::lock_guard lock(g_frame_writes_mutex);
    return g_frame_writes;
}

void FileWriter::CloseFile::operator()(std::FILE* f) const noexcept {
    if (f) std::fclose(f);
}

FileWriter::FileWriter(std::chrono::milliseconds append_interval) : append_interval_(append_interval) {
    thread_ = std::thread([this] { run_thread(); });
    {
        const profile::LockGuard lock(mutex_, kQueueWait);
        thread_id_ = thread_.get_id();
    }
    reader_ = std::thread([this] { run_reader(); });
    std::lock_guard lock(read_mutex_);
    reader_id_ = reader_.get_id();
}

FileWriter::~FileWriter() { stop(); }

void FileWriter::stop() {
    // The reader first: a read may wait for a save (settle), never a save for a read.
    stop_reader();
    {
        const profile::LockGuard lock(mutex_, kQueueWait);
        if (!thread_.joinable()) return;
        stop_ = true;
    }
    const profile::Zone timed("wait for the file writer");
    wake_.notify_all();
    thread_.join();
}

bool FileWriter::stopped() const {
    const profile::LockGuard lock(mutex_, kQueueWait);
    return stopped_;
}

bool FileWriter::on_file_thread() const {
    const profile::LockGuard lock(mutex_, kQueueWait);
    return std::this_thread::get_id() == thread_id_;
}

bool FileWriter::on_reader_thread() const {
    std::lock_guard lock(read_mutex_);
    return std::this_thread::get_id() == reader_id_;
}

FileWriter::Stats FileWriter::stats() const {
    const profile::LockGuard lock(mutex_, kQueueWait);
    return stats_;
}

// ---------------------------------------------------------------- handing over

void FileWriter::push_locked(Job job) {
    job.id = ++queued_;
    queue_.push_back(std::move(job));
}

void FileWriter::promote_staged_locked() {
    for (Staged& s : staged_) push_locked({Kind::Append, std::move(s.path), std::move(s.text), {}, 0});
    if (!staged_.empty()) last_append_ = Clock::now();
    staged_.clear();
}

void FileWriter::promote_staged_locked(const std::filesystem::path& path) {
    auto it = std::find_if(staged_.begin(), staged_.end(), [&](const Staged& s) { return s.path == path; });
    if (it == staged_.end()) return;
    push_locked({Kind::Append, std::move(it->path), std::move(it->text), {}, 0});
    staged_.erase(it);
    last_append_ = Clock::now();
}

std::uint64_t FileWriter::last_job_locked(const std::filesystem::path& path) const {
    std::uint64_t last = 0;
    for (const Busy& b : busy_)
        if (b.path == path) last = std::max(last, b.id);
    for (const Job& j : queue_)
        if (j.path == path) last = std::max(last, j.id);
    return last;
}

bool FileWriter::queued_replace_locked(const std::filesystem::path& path) const {
    return std::any_of(queue_.begin(), queue_.end(),
                       [&](const Job& j) { return j.kind == Kind::Replace && j.path == path; });
}

void FileWriter::set_read_only_folder(const std::filesystem::path& folder) {
    const profile::LockGuard lock(mutex_, kQueueWait);
    read_only_folder_ = folder.empty() ? std::filesystem::path() : folder.lexically_normal();
    refused_logged_.clear();
    if (!folder.empty()) log::info("file: {} is read only here (another process writes it)", path_utf8(folder));
}

bool FileWriter::refused_locked(const std::filesystem::path& path) {
    if (read_only_folder_.empty()) return false;
    const std::filesystem::path file = path.lexically_normal();
    // Under the folder: every part of the folder's path is the file's first parts.
    auto f = file.begin();
    for (auto r = read_only_folder_.begin(); r != read_only_folder_.end(); ++r, ++f) {
        if (r->empty()) continue; // (a trailing separator's empty part)
        if (f == file.end() || *f != *r) return false;
    }
    if (std::find(refused_logged_.begin(), refused_logged_.end(), file) == refused_logged_.end()) {
        refused_logged_.push_back(file);
        log::info("file: {} not written: its folder is another process's (set_read_only_folder)", path_utf8(file));
    }
    return true;
}

void FileWriter::append(const std::filesystem::path& path, std::string text) {
    if (text.empty()) return;
    {
        auto lock = profile::unique_lock(mutex_, kQueueWait);
        if (refused_locked(path)) return;
        if (stopped_) {
            stats_.appended += text.size();
            lock.unlock();
            const profile::LockGuard file_lock(file_mutex_, kFileWait);
            do_append(path, text);
            flush_open_files();
            return;
        }
        const bool first = staged_.empty();
        auto it = std::find_if(staged_.begin(), staged_.end(), [&](const Staged& s) { return s.path == path; });
        if (it != staged_.end()) it->text += text;
        else staged_.push_back({path, std::move(text)});
        if (!first) return; // the thread already waits for the batch's time
        // A line after a quiet spell goes out at once; the lines after it wait out the interval and go together.
        append_due_ = last_append_ ? std::max(Clock::now(), *last_append_ + append_interval_) : Clock::now();
        // (the thread may be asleep with no deadline: it wakes to take this one's)
        rearm_ = true;
    }
    wake_.notify_all();
}

void FileWriter::close(const std::filesystem::path& path) {
    {
        auto lock = profile::unique_lock(mutex_, kQueueWait);
        if (stopped_) {
            lock.unlock();
            const profile::LockGuard file_lock(file_mutex_, kFileWait);
            do_close(path);
            return;
        }
        promote_staged_locked();
        push_locked({Kind::Close, path, {}, {}, 0});
    }
    wake_.notify_all();
}

bool FileWriter::replace(const std::filesystem::path& path, std::string text, Retries retries) {
    {
        auto lock = profile::unique_lock(mutex_, kQueueWait);
        if (refused_locked(path)) return false;
        // A newer text supersedes one waiting for a retry.
        std::erase_if(failed_, [&](const Failed& f) { return f.path == path; });
        if (stopped_) {
            lock.unlock();
            Job job{Kind::Replace, path, std::move(text), {}, 0};
            SaveState result;
            {
                const profile::LockGuard file_lock(file_mutex_, kFileWait);
                result = try_replace(job);
            }
            finish_replace(job, result);
            return result == SaveState::Done;
        }
        // Lines appended to the file before go in first (the new text replaces them with the file).
        if (std::any_of(staged_.begin(), staged_.end(), [&](const Staged& s) { return s.path == path; }))
            promote_staged_locked();
        // A posted job may read the preceding save. An append must stay between the two snapshots.
        auto it = std::find_if(queue_.rbegin(), queue_.rend(),
                               [&](const Job& j) { return j.kind == Kind::Run || j.path == path; });
        if (it != queue_.rend() && it->kind == Kind::Replace) {
            it->text = std::move(text);
            it->attempt = 0;
            it->before.reset(); // (it may have been a retry: this is a first try)
            it->retries = retries;
            ++stats_.coalesced;
            return true;
        }
        Job job{Kind::Replace, path, std::move(text), {}, 0};
        job.retries = retries;
        push_locked(std::move(job));
    }
    wake_.notify_all();
    return true;
}

bool FileWriter::replace_now(const std::filesystem::path& path, std::string text) {
    {
        auto lock = profile::unique_lock(mutex_, kQueueWait);
        if (refused_locked(path)) return false;
        if (!stopped_ && std::this_thread::get_id() != thread_id_) {
            lock.unlock();
            return replace(path, std::move(text)) && flush(path);
        }
        std::erase_if(failed_, [&](const Failed& f) { return f.path == path; });
    }
    bool ok;
    {
        const profile::LockGuard file_lock(file_mutex_, kFileWait);
        ok = do_replace(path, text);
    }
    if (!ok) {
        const profile::LockGuard lock(mutex_, kQueueWait);
        ++stats_.failed;
    }
    return ok;
}

void FileWriter::post(const std::filesystem::path& path, std::function<void()> job) {
    {
        auto lock = profile::unique_lock(mutex_, kQueueWait);
        if (!path.empty() && refused_locked(path)) return;
        ++stats_.jobs;
        if (stopped_) {
            lock.unlock();
            do_run(job);
            return;
        }
        push_locked({Kind::Run, path, {}, std::move(job), 0});
    }
    wake_.notify_all();
}

void FileWriter::post_read(std::function<void()> job) {
    {
        const profile::LockGuard lock(mutex_, kQueueWait);
        ++stats_.reads;
    }
    {
        std::unique_lock lock(read_mutex_);
        if (!read_stopped_) {
            reads_.push_back(std::move(job));
            lock.unlock();
            read_wake_.notify_all();
            return;
        }
    }
    do_run(job);
}

void FileWriter::flush() {
    auto lock = profile::unique_lock(mutex_, kQueueWait);
    if (stopped_ || std::this_thread::get_id() == thread_id_) return;
    promote_staged_locked();
    const std::uint64_t target = queued_;
    if (done_ < target) ++stats_.waits;
    flush_now_ = true;
    wake_.notify_all();
    const profile::Zone timed("wait for the file writer");
    done_cv_.wait(lock, [&] { return done_ >= target || stopped_; });
}

bool FileWriter::flush(const std::filesystem::path& path) {
    auto lock = profile::unique_lock(mutex_, kQueueWait);
    if (!stopped_ && std::this_thread::get_id() != thread_id_) {
        promote_staged_locked(path); // (its lines only: the other files' wait out their interval)
        if (const std::uint64_t target = last_job_locked(path)) {
            if (done_ < target) ++stats_.waits;
            const profile::Zone timed("wait for the file writer");
            wake_.notify_all();
            done_cv_.wait(lock, [&] { return done_ >= target || stopped_; });
        }
    }
    return std::none_of(failed_.begin(), failed_.end(), [&](const Failed& f) { return f.path == path; });
}

FileWriter::SaveState FileWriter::save_state(const std::filesystem::path& path) const {
    const profile::LockGuard lock(mutex_, kQueueWait);
    if (last_job_locked(path) > done_) return SaveState::Waiting;
    const auto it = std::find_if(failed_.begin(), failed_.end(), [&](const Failed& f) { return f.path == path; });
    return it == failed_.end() ? SaveState::Done : it->state;
}

void FileWriter::settle(const std::filesystem::path& path) { (void)flush(path); }

std::optional<std::string> FileWriter::queued_text(const std::filesystem::path& path) const {
    const profile::LockGuard lock(mutex_, kQueueWait);
    if (stopped_ || std::this_thread::get_id() == thread_id_) return std::nullopt;
    // (busy_ stays until the thread's whole batch is done: a save in it that has just failed is known already)
    if (std::any_of(busy_.begin(), busy_.end(), [&](const Busy& b) { return b.path == path && b.id > done_; }) ||
        std::any_of(staged_.begin(), staged_.end(), [&](const Staged& s) { return s.path == path; }))
        return std::nullopt;
    const Job* last = nullptr;
    for (const Job& j : queue_)
        if (j.kind != Kind::Close && j.path == path) last = &j;
    if (last) return last->kind == Kind::Replace ? std::optional(last->text) : std::nullopt;
    const auto failed = std::find_if(failed_.begin(), failed_.end(), [&](const Failed& f) { return f.path == path; });
    if (failed == failed_.end() || failed->state != SaveState::Retrying) return std::nullopt;
    return failed->text;
}

// ---------------------------------------------------------------- the thread

void FileWriter::requeue_failed_locked(bool all) {
    const auto now = Clock::now();
    for (auto it = failed_.begin(); it != failed_.end();) {
        const bool due = it->state == SaveState::Retrying && (all || now >= it->retry_at);
        if (!due || queued_replace_locked(it->path)) {
            ++it;
            continue;
        }
        Job job{Kind::Replace, std::move(it->path), std::move(it->text), {}, it->attempt};
        job.retries = it->retries;
        job.before = it->before;
        push_locked(std::move(job));
        it = failed_.erase(it);
    }
}

void FileWriter::run_thread() {
    platform::name_thread("file writer");
    auto lock = profile::unique_lock(mutex_, kQueueWait);
    for (;;) {
        if (!staged_.empty() && (stop_ || flush_now_ || Clock::now() >= append_due_)) promote_staged_locked();
        requeue_failed_locked(stop_);
        flush_now_ = false;
        rearm_ = false;
        if (!queue_.empty()) {
            std::vector<Job> jobs;
            jobs.swap(queue_);
            busy_.clear();
            for (const Job& j : jobs)
                if (!j.path.empty()) busy_.push_back({j.path, j.id});
            lock.unlock();
            process(jobs); // (done_ advances job by job)
            lock.lock();
            busy_.clear();
            continue;
        }
        if (stop_) {
            stopped_ = true; // under the lock: a call from here on writes on its own thread, none is lost
            break;
        }
        auto deadline = Clock::time_point::max();
        if (!staged_.empty()) deadline = std::min(deadline, append_due_);
        for (const Failed& f : failed_)
            if (f.state == SaveState::Retrying) deadline = std::min(deadline, f.retry_at);
        auto ready = [&] { return stop_ || flush_now_ || rearm_ || !queue_.empty(); };
        if (deadline == Clock::time_point::max()) wake_.wait(lock, ready);
        else wake_.wait_until(lock, deadline, ready);
    }
    done_cv_.notify_all();
    lock.unlock();
    const profile::LockGuard file_lock(file_mutex_, kFileWait);
    close_all_files();
}

// The reader: read jobs in the order handed over, apart from the writes. Drained at stop, so no future the frame
// polls is left without its result.
void FileWriter::run_reader() {
    platform::name_thread("file reader");
    std::vector<std::function<void()>> batch;
    std::unique_lock lock(read_mutex_);
    for (;;) {
        read_wake_.wait(lock, [&] { return read_stop_ || !reads_.empty(); });
        if (reads_.empty()) {
            read_stopped_ = true; // under the lock: a read handed over from here on runs on its caller's thread
            break;
        }
        batch.swap(reads_);
        lock.unlock();
        for (const auto& job : batch) do_run(job);
        batch.clear();
        lock.lock();
    }
}

void FileWriter::stop_reader() {
    {
        std::lock_guard lock(read_mutex_);
        if (!reader_.joinable()) return;
        read_stop_ = true;
    }
    read_wake_.notify_all();
    reader_.join();
}

// Each job is done (done_, which flush(path) waits on) once it is on the disk: at once, or for the jobs from the first
// append on, once the batch's appended lines are flushed at its end.
void FileWriter::process(std::vector<Job>& jobs) {
    bool appended = false;
    auto mark_done = [this](std::uint64_t id) {
        {
            const profile::LockGuard lock(mutex_, kQueueWait);
            done_ = id;
        }
        done_cv_.notify_all();
    };
    for (Job& job : jobs) {
        switch (job.kind) {
        case Kind::Run:
            do_run(job.fn);
            break;
        case Kind::Replace: {
            SaveState result;
            {
                const profile::LockGuard file_lock(file_mutex_, kFileWait);
                result = try_replace(job);
            }
            finish_replace(job, result);
            break;
        }
        case Kind::Append: {
            const profile::LockGuard file_lock(file_mutex_, kFileWait);
            do_append(job.path, job.text);
            appended = true;
            {
                const profile::LockGuard lock(mutex_, kQueueWait);
                stats_.appended += job.text.size();
            }
            break;
        }
        case Kind::Close: {
            const profile::LockGuard file_lock(file_mutex_, kFileWait);
            do_close(job.path);
            break;
        }
        }
        if (!appended) mark_done(job.id);
    }
    if (appended) {
        {
            const profile::LockGuard file_lock(file_mutex_, kFileWait);
            flush_open_files();
        }
        mark_done(jobs.back().id);
    }
}

void FileWriter::do_run(const std::function<void()>& fn) {
    const profile::Zone timed("file job");
    try {
        if (fn) fn();
    } catch (const std::exception& e) {
        log::warn("file job failed: {}", e.what());
    } catch (...) {
        log::warn("file job failed");
    }
}

// A retry brings a text from before. When the file has changed since the first try (another client, another program,
// lines appended here), what it holds is newer and stays. A file that is gone is no newer text: it is saved again.
// Where the first try could not look at the file, the first look after it counts.
FileWriter::SaveState FileWriter::try_replace(Job& job) {
    do_close(job.path); // (lines appended and not flushed yet count)
    const auto now = stamp_of(job.path);
    if (!now && job.attempt > 0) return SaveState::Retrying; // (it may be newer: not written blindly)
    if (!job.before) {
        job.before = now;
    } else if (now && now->exists && *now != *job.before) {
        const auto held = read_text_file(job.path);
        return held && *held == job.text ? SaveState::Done : SaveState::Overtaken;
    }
    return do_replace(job.path, job.text) ? SaveState::Done : SaveState::Retrying;
}

// The file already holding `text` is not written again: by what this writer last saved there (when its size and time
// are still the same), else by reading it, which costs far less than a synced save.
bool FileWriter::do_replace(const std::filesystem::path& path, const std::string& text) {
    const profile::Zone timed("save file");
    namespace fs = std::filesystem;
    // An append file open on the path would go on writing to the replaced file (POSIX) or block the rename
    // (Windows): closed first; the next append opens the new one.
    do_close(path);
    const std::size_t hash = text_hash(text);
    auto it = std::find_if(written_.begin(), written_.end(), [&](const Written& w) { return w.path == path; });
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (!ec && size == text.size()) {
        const auto mtime = fs::last_write_time(path, ec);
        const bool ours = !ec && it != written_.end() && it->size == size && it->mtime == mtime;
        bool same = false;
        if (ours) {
            same = it->hash == hash;
        } else if (auto held = read_text_file(path)) {
            same = *held == text;
        }
        if (same) {
            if (it == written_.end()) it = written_.insert(written_.end(), Written{path, 0, 0, {}});
            it->hash = hash;
            it->size = size;
            it->mtime = ec ? fs::file_time_type{} : mtime;
            const profile::LockGuard lock(mutex_, kQueueWait);
            ++stats_.unchanged;
            return true;
        }
    }
    if (!write_file_atomic(path, text)) return false;
    if (it == written_.end()) it = written_.insert(written_.end(), Written{path, 0, 0, {}});
    it->hash = hash;
    it->size = text.size();
    it->mtime = fs::last_write_time(path, ec);
    if (ec) it->mtime = {};
    const profile::LockGuard lock(mutex_, kQueueWait);
    ++stats_.replaced;
    return true;
}

void FileWriter::finish_replace(Job& job, SaveState result) {
    const profile::LockGuard lock(mutex_, kQueueWait);
    // Two snapshots can now share a batch. Never retry the earlier one over the later one.
    std::erase_if(failed_, [&](const Failed& f) { return f.path == job.path; });
    if (result == SaveState::Done) return;
    if (result == SaveState::Retrying) ++stats_.failed;
    if (queued_replace_locked(job.path)) return; // a newer text is on its way
    Failed f{std::move(job.path), std::move(job.text), job.attempt + 1, job.retries, job.before, result, {}};
    if (result == SaveState::Overtaken) {
        log::warn("did not save {}: it has changed since the save that failed, and stays as it is", path_utf8(f.path));
    } else if (stop_ || stopped_ || (f.retries == Retries::Few && f.attempt >= kQuickAttempts)) {
        f.state = SaveState::Lost;
        log::warn("gave up saving {}", path_utf8(f.path));
    } else {
        f.retry_at = Clock::now() + retry_wait(f.attempt);
    }
    if (f.state != SaveState::Retrying) f.text = {};
    failed_.push_back(std::move(f));
}

void FileWriter::do_append(const std::filesystem::path& path, const std::string& text) {
    const profile::Zone timed("append to file");
    auto it = std::find_if(open_.begin(), open_.end(), [&](const OpenFile& o) { return o.path == path; });
    if (it == open_.end() || !it->file || std::ferror(it->file.get())) {
        // (A file that failed is opened again: the folder may have gone, or the disk filled.)
        if (it != open_.end()) open_.erase(it);
        if (open_.size() >= kMaxOpenFiles) open_.erase(open_.begin());
        std::error_code ec;
        if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
        // A C file (platform::open_c_file): not passed on to the browser helper, which would hold it open.
        OpenFile o{path, std::unique_ptr<std::FILE, CloseFile>(platform::open_c_file(path, "ab"))};
        if (o.file) std::setvbuf(o.file.get(), nullptr, _IOFBF, kFileBuffer);
        else log::warn("cannot open {} to append to it", path_utf8(path));
        open_.push_back(std::move(o));
        it = std::prev(open_.end());
    }
    if (it->file) std::fwrite(text.data(), 1, text.size(), it->file.get());
}

void FileWriter::do_close(const std::filesystem::path& path) {
    std::erase_if(open_, [&](const OpenFile& o) { return o.path == path; });
}

void FileWriter::flush_open_files() {
    const profile::Zone timed("flush files");
    for (OpenFile& o : open_)
        if (o.file) std::fflush(o.file.get());
}

void FileWriter::close_all_files() { open_.clear(); }

// ---------------------------------------------------------------- tests

std::FILE* FileWriter::stream_for_test(const std::filesystem::path& path) {
    const profile::LockGuard file_lock(file_mutex_, kFileWait);
    auto it = std::find_if(open_.begin(), open_.end(), [&](const OpenFile& o) { return o.path == path; });
    return it == open_.end() ? nullptr : it->file.get();
}

void FileWriter::fail_for_test(const std::filesystem::path& path) {
    const profile::LockGuard file_lock(file_mutex_, kFileWait);
    auto it = std::find_if(open_.begin(), open_.end(), [&](const OpenFile& o) { return o.path == path; });
    if (it == open_.end()) return;
    it->file.reset(platform::open_c_file(path, "rb"));
    if (it->file) std::fputc('x', it->file.get());
}

void FileWriter::retry_for_test() {
    {
        const profile::LockGuard lock(mutex_, kQueueWait);
        requeue_failed_locked(true);
    }
    flush();
}

FileWriter& file_writer() {
    static FileWriter writer;
    return writer;
}

} // namespace hailstone::core
