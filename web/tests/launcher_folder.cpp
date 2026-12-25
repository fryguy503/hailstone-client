// The launcher's folder as the program's file system (src/platform/web/launcher_folder.cpp), in a browser:
// web/tests/launcher_folder.sh. The launcher's own tests (web/launcher) have what it refuses.
#include "platform/web/launcher_folder.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <emscripten/em_js.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
static int failed = 0;
#define CHECK(what) ((what) ? void() : (void)(++failed, std::printf("FAILED line %d: %s\n", __LINE__, #what)))

static std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "(none)";
    std::stringstream out;
    out << in.rdbuf();
    return out.str();
}
static void write(const fs::path& path, const std::string& text, std::ios::openmode how = std::ios::trunc) {
    std::ofstream(path, std::ios::binary | how) << text;
}
// Behind the client's back, as another program would.
EM_JS(void, outside, (const char* op, const char* path, const char* body), {
    const request = new XMLHttpRequest();
    request.open('POST', '/data?at=0&mode=644&op=' + UTF8ToString(op) + '&path=' + UTF8ToString(path), false);
    request.setRequestHeader('X-Hailstone-Fetch', '1');
    request.send(UTF8ToString(body));
});

int main() {
    std::error_code ec;
    CHECK(hailstone::platform::mount_launcher_folder("/data"));
    const fs::path t = "/data/t";
    CHECK(fs::create_directories(t / "a/b"));
    CHECK(!fs::create_directories(t / "a/b"));

    write(t / "a/x &+%.ini", "one");
    CHECK(read(t / "a/x &+%.ini") == "one");
    write(t / "a/x &+%.ini", "2");
    CHECK(read(t / "a/x &+%.ini") == "2");
    write(t / "a/x &+%.ini", "3", std::ios::app);
    CHECK(read(t / "a/x &+%.ini") == "23");
    CHECK(fs::file_size(t / "a/x &+%.ini") == 2);
    CHECK(read(t / "none") == "(none)");

    // A save: written beside, then moved over. The old bytes must not stay.
    write(t / "a/new", "saved");
    fs::rename(t / "a/new", t / "a/x &+%.ini");
    CHECK(read(t / "a/x &+%.ini") == "saved");
    CHECK(!fs::exists(t / "a/new"));

    // A folder that moves takes the files known in it along.
    write(t / "a/b/deep", "deep");
    fs::rename(t / "a", t / "c");
    CHECK(read(t / "c/b/deep") == "deep");
    write(t / "c/b/deep", "er", std::ios::app);
    CHECK(read(t / "c/b/deep") == "deeper");
    CHECK(!fs::exists(t / "a"));
    CHECK(fs::create_directory(t / "a")); // the name again, for another folder
    CHECK(fs::is_empty(t / "a"));

    // Large, past a block and past a piece, and read at odd places.
    std::string big(9'000'001, 0);
    for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>((i * 31) >> 7);
    write(t / "big", big);
    CHECK(read(t / "big") == big);
    const int fd = ::open((t / "big").c_str(), O_RDWR);
    char piece[1000];
    CHECK((::pread(fd, piece, sizeof piece, 262'000) == 1000 && std::string(piece, 1000) == big.substr(262'000, 1000)));
    CHECK(::pread(fd, piece, sizeof piece, 9'000'000) == 1);
    CHECK(::pread(fd, piece, sizeof piece, 9'000'001) == 0);
    CHECK(::pwrite(fd, "mark", 4, 500) == 4);
    CHECK((::pread(fd, piece, 6, 499) == 6 && std::string(piece, 6) == big.substr(499, 1) + "mark" + big.substr(504, 1)));
    CHECK((::ftruncate(fd, 100) == 0 && ::fsync(fd) == 0 && ::close(fd) == 0));
    CHECK(fs::file_size(t / "big") == 100);

    // Another program's changes show after a second.
    write(t / "edited", "mine");
    CHECK(read(t / "edited") == "mine");
    const auto before = fs::last_write_time(t / "edited");
    outside("write", "t/edited", "yours, longer");
    ::usleep(1'100'000);
    CHECK(read(t / "edited") == "yours, longer");
    CHECK(fs::last_write_time(t / "edited") > before);
    outside("create", "t/added", "");
    CHECK(fs::exists(t / "added"));
    outside("remove", "t/edited", "");
    ::usleep(1'100'000);
    CHECK(read(t / "edited") == "(none)");
    write(t / "edited", "a log's next line", std::ios::app);
    CHECK(read(t / "edited") == "a log's next line");

    // Many files, from several threads, listed.
    std::vector<std::thread> threads;
    for (int n = 0; n < 4; ++n)
        threads.emplace_back([&, n] {
            for (int i = 0; i < 100; ++i)
                write(t / "a" / ("a file with a rather long name " + std::to_string(n * 100 + i)), std::to_string(i));
        });
    for (auto& thread : threads) thread.join();
    int count = 0;
    for (const auto& entry : fs::directory_iterator(t / "a")) count += entry.is_regular_file();
    CHECK(count == 400);

    // The launcher's own.
    write("/data/program/index.html", "x", std::ios::app);
    CHECK(read("/data/program/index.html").size() > 100);
    CHECK((!fs::remove("/data/launcher.ini", ec) && ec));

    CHECK(fs::remove_all(t) > 400);
    CHECK(!fs::exists(t));
    std::printf("%s\n", failed ? "launcher folder: FAILED" : "launcher folder: ok");
}
