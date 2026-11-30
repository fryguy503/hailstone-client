#pragma once

// The chat log's writer (/log, GameConnection::write_chat_log): the frame hands it lines, a thread of its own writes
// them to the file.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hailstone::net {

class ChatLogWriter {
public:
    // `interval`: the least time between two writes to the file.
    explicit ChatLogWriter(std::chrono::milliseconds interval = std::chrono::milliseconds(1000));
    ~ChatLogWriter(); // writes out what is left, closes the file
    ChatLogWriter(const ChatLogWriter&) = delete;
    ChatLogWriter& operator=(const ChatLogWriter&) = delete;

    // Adds a line (with its newline) for `path`'s file. Only copies it into the buffer: the frame never waits for
    // the disk.
    void write(const std::filesystem::path& path, std::string line);
    // The file is closed once what was written before is out (it may then be moved or deleted).
    void close();
    // Waits until everything written so far is in the file, without waiting for the interval (tests; shutdown).
    void flush();

    // Tests: the open file (null when none), and putting it in error the same way on every C runtime (a write to a
    // stream opened for reading only fails and sets the error).
    std::FILE* stream_for_test();
    void fail_for_test();

private:
    struct Chunk {
        std::filesystem::path path; // empty: close the file
        std::string text;
    };
    struct CloseFile {
        void operator()(std::FILE* f) const noexcept;
    };
    void run();
    void put(const std::vector<Chunk>& chunks);

    const std::chrono::milliseconds interval_;
    // The buffer the frame and the writer share.
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    std::vector<Chunk> pending_;
    std::uint64_t queued_ = 0, written_ = 0; // chunks handed over and chunks put in the file
    std::uint64_t flush_to_ = 0;              // flush(): written_ to reach without waiting out the interval
    bool stop_ = false;
    // The writer's own: the open file and the path it was opened for (file_mutex_ only for the test hooks).
    std::mutex file_mutex_;
    std::unique_ptr<std::FILE, CloseFile> file_;
    std::filesystem::path open_path_;
    std::thread thread_;
};

} // namespace hailstone::net
