#include "net/chat_log.h"

#include <system_error>
#include <utility>

#include "platform/process.h"

namespace hailstone::net {

namespace {
constexpr std::size_t kFileBuffer = 64 * 1024;
}

void ChatLogWriter::CloseFile::operator()(std::FILE* f) const noexcept {
    if (f) std::fclose(f);
}

ChatLogWriter::ChatLogWriter(std::chrono::milliseconds interval) : interval_(interval) {
    thread_ = std::thread([this] { run(); });
}

ChatLogWriter::~ChatLogWriter() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void ChatLogWriter::write(const std::filesystem::path& path, std::string line) {
    {
        std::lock_guard lock(mutex_);
        if (!pending_.empty() && pending_.back().path == path) {
            pending_.back().text += line;
        } else {
            pending_.push_back({path, std::move(line)});
            ++queued_;
        }
    }
    wake_.notify_all();
}

void ChatLogWriter::close() {
    {
        std::lock_guard lock(mutex_);
        pending_.push_back({});
        ++queued_;
    }
    wake_.notify_all();
}

void ChatLogWriter::flush() {
    std::unique_lock lock(mutex_);
    const std::uint64_t target = queued_;
    if (target > flush_to_) flush_to_ = target;
    wake_.notify_all();
    done_.wait(lock, [&] { return written_ >= target; });
}

void ChatLogWriter::run() {
    std::unique_lock lock(mutex_);
    for (;;) {
        // A line after a quiet spell goes out at once; the lines after it wait out the interval and go together.
        wake_.wait(lock, [&] { return stop_ || !pending_.empty(); });
        std::vector<Chunk> chunks;
        chunks.swap(pending_);
        const std::uint64_t taken = queued_;
        lock.unlock();
        put(chunks);
        lock.lock();
        written_ = taken;
        done_.notify_all();
        if (stop_ && pending_.empty()) break;
        wake_.wait_for(lock, interval_, [&] { return stop_ || flush_to_ > written_; });
    }
    lock.unlock();
    std::lock_guard file_lock(file_mutex_);
    file_.reset();
}

void ChatLogWriter::put(const std::vector<Chunk>& chunks) {
    std::lock_guard file_lock(file_mutex_);
    for (const Chunk& c : chunks) {
        if (c.path.empty()) {
            file_.reset();
            open_path_.clear();
            continue;
        }
        if (!file_ || std::ferror(file_.get()) || open_path_ != c.path) {
            // (A file that failed is opened again: the folder may have gone, or the disk filled.)
            file_.reset();
            std::error_code ec;
            std::filesystem::create_directories(c.path.parent_path(), ec);
            // A C file (platform::open_c_file): not passed on to the browser helper, which would hold it open.
            file_.reset(platform::open_c_file(c.path, "ab"));
            open_path_ = c.path;
            if (file_) std::setvbuf(file_.get(), nullptr, _IOFBF, kFileBuffer);
        }
        if (file_) std::fwrite(c.text.data(), 1, c.text.size(), file_.get());
    }
    if (file_) std::fflush(file_.get());
}

std::FILE* ChatLogWriter::stream_for_test() {
    std::lock_guard file_lock(file_mutex_);
    return file_.get();
}

void ChatLogWriter::fail_for_test() {
    std::lock_guard file_lock(file_mutex_);
    file_.reset(platform::open_c_file(open_path_, "rb"));
    if (file_) std::fputc('x', file_.get());
}

} // namespace hailstone::net
