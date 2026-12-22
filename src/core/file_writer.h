#pragma once

// The client's file thread: the frame hands it what to write (a settings file's new text, lines for a log) or a job
// that reads or lists files, and never waits for the disk itself. One thread for all of them, since the disk takes
// one write at a time anyway, and one place to see what the client writes.
//
// - append: lines for a log (/log, the chat history). A line after a quiet spell goes out at once; the lines after
//   it wait out the interval and go together. The file stays open until close().
// - replace: a file's whole new text, saved as core/atomic_file.h saves it (a temporary file, synced, renamed over
//   the old one). The latest text for a path wins over one not yet written, and text the file already holds is not
//   written again. A save that fails is tried again a few times.
// - post / run: a job of the caller's own (a read-back merge), in order with the writes.
// - read: a job that only reads (a folder listing, a poll of another program's file), on a second thread of its own,
//   so a slow disk or network folder under a scan holds up neither the saves nor the frame's waits for them.
//
// flush() waits for what was handed over; stop() drains and ends the threads, after which every call works on the
// caller's thread (the last saves at exit).

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace hailstone::core {

class FileWriter {
public:
    using Clock = std::chrono::steady_clock;

    // `append_interval`: the least time between two writes of appended lines.
    explicit FileWriter(std::chrono::milliseconds append_interval = std::chrono::milliseconds(1000));
    ~FileWriter(); // stop()
    FileWriter(const FileWriter&) = delete;
    FileWriter& operator=(const FileWriter&) = delete;

    // Adds `text` (whole lines, with their newlines) to the end of `path`, creating it and its folder.
    void append(const std::filesystem::path& path, std::string text);
    // `path`'s file is closed once what was appended to it before is out (it may then be moved or deleted).
    void close(const std::filesystem::path& path);

    // `path` gets `text` as its whole content (see above), after the lines appended to it before. Copies only.
    void replace(const std::filesystem::path& path, std::string text);

    // replace(), waiting for the save: true once the file holds `text`. From a job on the file thread (or once
    // stopped) it saves there and then, so a job can compute a file's text and save it in one step. Not retried.
    bool replace_now(const std::filesystem::path& path, std::string text);

    // Hailstone: a folder another process owns (a window showing a headless box: its character's folder, every file
    // in it the box's to write). append, replace, replace_now and post(path) of a file under it do nothing, the first
    // of each file logged, so nothing of this process's copy goes over the owner's. Empty: none.
    void set_read_only_folder(const std::filesystem::path& folder);

    // Runs `job` on the file thread, after everything handed over before it. An exception it throws is logged.
    void post(std::function<void()> job) { post({}, std::move(job)); }
    // The same for a job that writes or removes `path`: settle(path) waits for it.
    void post(const std::filesystem::path& path, std::function<void()> job);
    // The same, with the job's result: poll it with wait_for(0s) from the frame, or get() it where waiting is fine.
    template <class F> auto run(F job) -> std::future<std::invoke_result_t<F&>> {
        using R = std::invoke_result_t<F&>;
        auto task = std::make_shared<std::packaged_task<R()>>(std::move(job));
        auto result = task->get_future();
        post([task] { (*task)(); });
        return result;
    }

    // Runs `job` on the reader thread, with its result (poll it with wait_for(0s)). Not in order with the writes, so
    // only for a job that writes nothing this writer writes: a read of a file with a save on its way still waits for
    // that save (read_text_file and IniFile::load settle first), and the writes never wait for a read.
    template <class F> auto read(F job) -> std::future<std::invoke_result_t<F&>> {
        using R = std::invoke_result_t<F&>;
        auto task = std::make_shared<std::packaged_task<R()>>(std::move(job));
        auto result = task->get_future();
        post_read([task] { (*task)(); });
        return result;
    }
    void post_read(std::function<void()> job);

    // Waits until everything handed over so far is done, appended lines included without waiting out the interval.
    // Not from a job on the file thread (it returns at once there).
    void flush();
    // Waits for `path`'s own jobs (its lines to append included), not the ones handed over after them or the other
    // files' lines still to append; at once when it has none. Then whether its last replace is on the disk (true
    // when it had none, or the text was there). The thread works in order, so the jobs handed over before `path`'s
    // still go first.
    bool flush(const std::filesystem::path& path);
    // Before reading `path`: flush(path), so a load never reads the text from before a save that is on its way.
    // Costs a lock when nothing for it is pending.
    void settle(const std::filesystem::path& path);
    // The text `path` will hold once the queue reaches it, when that is known without waiting: its last pending
    // change is a replace still in the queue (not appended lines, a job of its own, or one the thread is writing).
    // Then a read takes it instead of settle(), so a load right after a save waits for nothing.
    std::optional<std::string> queued_text(const std::filesystem::path& path) const;

    // Drains everything (failed saves tried once more), closes the files, ends the thread. Later calls write on the
    // caller's thread. Called at exit, before the folders the files are in may go away.
    void stop();
    bool stopped() const;
    // True on the file thread (a job that needs to know).
    bool on_file_thread() const;
    // True on the reader thread.
    bool on_reader_thread() const;

    struct Stats {
        std::uint64_t replaced = 0; // files saved
        std::uint64_t unchanged = 0; // replaces skipped: the file held that text
        std::uint64_t coalesced = 0; // replaces superseded by a newer text before they were written
        std::uint64_t failed = 0;    // saves that failed (each try)
        std::uint64_t appended = 0;  // bytes appended
        std::uint64_t jobs = 0;      // post / run jobs
        std::uint64_t reads = 0;     // read jobs
    };
    Stats stats() const;

    // Tests: `path`'s open append file (null when none), and putting it in error the same way on every C runtime (a
    // write to a stream opened for reading only fails and sets the error).
    std::FILE* stream_for_test(const std::filesystem::path& path);
    void fail_for_test(const std::filesystem::path& path);

private:
    enum class Kind : std::uint8_t { Append, Close, Replace, Run };
    struct Job {
        Kind kind = Kind::Run;
        std::filesystem::path path;
        std::string text;
        std::function<void()> fn;
        int attempt = 0; // Replace: tries already failed
        std::uint64_t id = 0; // in the order handed over (push_locked); a superseded text keeps its job's
    };
    struct Busy {
        std::filesystem::path path;
        std::uint64_t id = 0;
    };
    struct Staged {
        std::filesystem::path path;
        std::string text;
    };
    struct Failed {
        std::filesystem::path path;
        std::string text;
        int attempt = 0;
        Clock::time_point retry_at;
        bool given_up = false;
    };
    struct Written {
        std::filesystem::path path;
        std::size_t hash = 0, size = 0;
        std::filesystem::file_time_type mtime{};
    };
    struct CloseFile {
        void operator()(std::FILE* f) const noexcept;
    };
    struct OpenFile {
        std::filesystem::path path;
        std::unique_ptr<std::FILE, CloseFile> file;
    };

    void run_thread();
    void run_reader();
    void stop_reader();
    void push_locked(Job job);
    void promote_staged_locked();
    void promote_staged_locked(const std::filesystem::path& path);
    std::uint64_t last_job_locked(const std::filesystem::path& path) const; // 0: none to wait for
    void process(std::vector<Job>& jobs);
    bool do_replace(const std::filesystem::path& path, const std::string& text);
    void do_append(const std::filesystem::path& path, const std::string& text);
    void do_close(const std::filesystem::path& path);
    void do_run(const std::function<void()>& fn);
    void finish_replace(Job& job, bool ok);
    void flush_open_files();
    void close_all_files();
    bool queued_replace_locked(const std::filesystem::path& path) const;

    const std::chrono::milliseconds append_interval_;
    mutable std::mutex mutex_;
    // set_read_only_folder's, normalised (empty: none), and the files under it already logged; guarded by mutex_.
    std::filesystem::path read_only_folder_;
    std::vector<std::filesystem::path> refused_logged_;
    bool refused_locked(const std::filesystem::path& path); // a write of `path` refused (mutex_ held)
    std::condition_variable wake_;
    std::condition_variable done_cv_;
    std::vector<Job> queue_;
    std::vector<Busy> busy_; // the jobs with a path the thread is working through
    std::vector<Staged> staged_;
    std::vector<Failed> failed_;
    Clock::time_point append_due_{};
    // The last append's time; none yet: the first goes out at once. (Not a zero time point: steady_clock's zero is
    // the boot on Linux, so a first line was held until the interval after the boot had passed.)
    std::optional<Clock::time_point> last_append_;
    std::uint64_t queued_ = 0, done_ = 0; // the last job handed over, and the last done (ids, done in order)
    bool flush_now_ = false;
    bool rearm_ = false; // a new deadline (the first staged append) for a thread that may be waiting without one
    bool stop_ = false, stopped_ = false;
    Stats stats_;
    std::thread::id thread_id_;
    // The file thread's own (the caller's once stopped): what each path was last saved with, the open append files
    // (file_mutex_ for the test hooks and the stopped path).
    std::vector<Written> written_;
    std::mutex file_mutex_;
    std::vector<OpenFile> open_;
    std::thread thread_;
    // The reader thread's own: its queue (read_mutex_, never held with mutex_), started with the file thread.
    mutable std::mutex read_mutex_;
    std::condition_variable read_wake_;
    std::vector<std::function<void()>> reads_;
    bool read_stop_ = false, read_stopped_ = false;
    std::thread::id reader_id_;
    std::thread reader_;
};

// The client's one file thread (and its reader), started on first use. ClientApp stops it at exit.
FileWriter& file_writer();

// The guard: saves made on the program's own thread (the frame's) rather than the file thread, which
// core/atomic_file.h notes. Each file is named in the log once (debug); /debug_hudstats shows the count.
struct FrameThreadWrites {
    std::uint64_t count = 0;
    std::string last; // the last file's path (UTF-8)
};
void note_file_write(const std::filesystem::path& path);
FrameThreadWrites frame_thread_writes();

} // namespace hailstone::core
