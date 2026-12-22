#include "core/box_status.h"

#include <array>
#include <system_error>

#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "core/ini_file.h"
#include "core/server_profile.h"
#include "platform/paths.h"
#include "platform/process.h"

namespace hailstone {

namespace {

constexpr std::array<const char*, 12> kNames{"waiting",    "starting", "loggingIn", "retrying", "serverSelect",
                                             "characterSelect", "entering", "inWorld", "camping", "atLogin",
                                             "exited", "crashed"};

// An account's file name: the username made safe, lower case (accounts compare without case).
std::filesystem::path file_for(const std::filesystem::path& dir, std::string_view username, const char* ext) {
    std::string name = sanitize_file_name(username);
    for (char& c : name) c = ascii_lower(c);
    return dir / (name + ext);
}

std::string one_line(std::string_view s) {
    std::string out;
    for (const char c : s) out += (c == '\n' || c == '\r') ? ' ' : c;
    return out;
}

// A port's decimal digits, 1..65535; nullopt for anything else.
std::optional<std::uint16_t> port_number(std::string_view text) {
    if (text.empty() || text.size() > 5) return std::nullopt;
    std::uint32_t v = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + static_cast<std::uint32_t>(c - '0');
    }
    if (v == 0 || v > 65535) return std::nullopt;
    return static_cast<std::uint16_t>(v);
}

} // namespace

const char* box_state_name(BoxWindowState state) {
    const auto i = static_cast<std::size_t>(state);
    return i < kNames.size() ? kNames[i] : "starting";
}

std::optional<BoxWindowState> parse_box_state(std::string_view name) {
    for (std::size_t i = 0; i < kNames.size(); ++i)
        if (iequals(name, kNames[i])) return static_cast<BoxWindowState>(i);
    return std::nullopt;
}

bool box_state_loading(BoxWindowState state) {
    switch (state) {
    case BoxWindowState::Starting:
    case BoxWindowState::LoggingIn:
    case BoxWindowState::Retrying:
    case BoxWindowState::ServerSelect:
    case BoxWindowState::Entering:
        return true;
    default:
        return false;
    }
}

std::int64_t box_now_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::filesystem::path box_status_dir(std::string_view server_id, const std::filesystem::path& root) {
    return root / "box" / sanitize_file_name(server_id);
}

std::filesystem::path box_status_dir(std::string_view server_id) {
    return box_status_dir(server_id, platform::cache_dir());
}

std::string box_status_text(const BoxStatus& status) {
    IniFile ini;
    ini.set("Box", "state", box_state_name(status.state));
    ini.set("Box", "character", one_line(status.character));
    ini.set("Box", "note", one_line(status.note));
    ini.set("Box", "beat", std::to_string(status.beat));
    if (status.stream_port != 0) {
        ini.set("Box", "stream_port", std::to_string(status.stream_port));
        ini.set("Box", "epoch", one_line(status.epoch));
        ini.set("Box", "build", one_line(status.build));
        ini.set("Box", "world", one_line(status.world));
    }
    return ini.to_string();
}

std::optional<BoxStatus> parse_box_status(std::string_view text) {
    IniFile ini;
    ini.parse(text);
    const auto state = parse_box_state(ini.get_string("Box", "state"));
    if (!state) return std::nullopt;
    BoxStatus s;
    s.state = *state;
    s.character = ini.get_string("Box", "character");
    s.note = ini.get_string("Box", "note");
    const std::string beat = ini.get_string("Box", "beat", "0");
    s.beat = 0;
    for (const char c : beat) {
        if (c < '0' || c > '9' || s.beat > 1'000'000'000'000) break;
        s.beat = s.beat * 10 + (c - '0');
    }
    if (const auto port = port_number(ini.get_string("Box", "stream_port"))) {
        s.stream_port = *port;
        s.epoch = ini.get_string("Box", "epoch");
        s.build = ini.get_string("Box", "build");
        s.world = ini.get_string("Box", "world");
    }
    return s;
}

bool write_box_status(const std::filesystem::path& dir, std::string_view username, const BoxStatus& status) {
    return write_file_atomic(file_for(dir, username, ".status"), box_status_text(status));
}

std::optional<BoxStatus> read_box_status(const std::filesystem::path& dir, std::string_view username) {
    const auto text = read_text_file(file_for(dir, username, ".status"));
    if (!text) return std::nullopt;
    return parse_box_status(*text);
}

void remove_box_status(const std::filesystem::path& dir, std::string_view username) {
    std::error_code ec;
    std::filesystem::remove(file_for(dir, username, ".status"), ec);
}

std::filesystem::path box_lock_file(const std::filesystem::path& dir, std::string_view username) {
    return file_for(dir, username, ".lock");
}

bool box_window_running(const std::filesystem::path& dir, std::string_view username) {
    return platform::lock_file_held(box_lock_file(dir, username));
}

std::optional<BoxStatus> read_running_box_status(const std::filesystem::path& dir, std::string_view username) {
    if (!box_window_running(dir, username)) return std::nullopt;
    return read_box_status(dir, username);
}

std::filesystem::path display_lock_file(const std::filesystem::path& dir) { return dir / "display.lock"; }

namespace {

std::string display_stream_text(std::uint16_t port) {
    IniFile ini;
    ini.set("Display", "port", std::to_string(port));
    return ini.to_string();
}

} // namespace

bool write_display_stream(const std::filesystem::path& dir, std::uint16_t port) {
    return write_file_atomic(dir / "display.stream", display_stream_text(port));
}

void save_display_stream_later(const std::filesystem::path& dir, std::uint16_t port) {
    core::file_writer().replace(dir / "display.stream", display_stream_text(port));
}

void remove_display_stream_later(const std::filesystem::path& dir) {
    const auto file = dir / "display.stream";
    core::file_writer().post(file, [file] {
        std::error_code ec;
        std::filesystem::remove(file, ec);
    });
}

std::optional<std::uint16_t> read_display_stream(const std::filesystem::path& dir) {
    if (!platform::lock_file_held(display_lock_file(dir))) return std::nullopt;
    const auto text = read_text_file(dir / "display.stream");
    if (!text) return std::nullopt;
    IniFile ini;
    ini.parse(*text);
    return port_number(ini.get_string("Display", "port"));
}

void remove_display_stream(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::remove(dir / "display.stream", ec);
}

bool write_box_command(const std::filesystem::path& dir, std::string_view username, std::string_view command) {
    return write_file_atomic(file_for(dir, username, ".cmd"), one_line(command) + "\n");
}

void save_box_status_later(const std::filesystem::path& dir, std::string_view username, const BoxStatus& status) {
    core::file_writer().replace(file_for(dir, username, ".status"), box_status_text(status));
}

void remove_box_status_later(const std::filesystem::path& dir, std::string_view username) {
    const auto status_file = file_for(dir, username, ".status");
    core::file_writer().post(status_file, [path = status_file] {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    });
}

void send_box_command_later(const std::filesystem::path& dir, std::string_view username, std::string_view command) {
    core::file_writer().replace(file_for(dir, username, ".cmd"), one_line(command) + "\n");
}

void clear_box_commands(const std::filesystem::path& dir, std::string_view username) {
    std::error_code ec;
    std::filesystem::remove(file_for(dir, username, ".cmd.reading"), ec);
    std::filesystem::remove(file_for(dir, username, ".cmd"), ec);
}

std::optional<std::string> take_box_command(const std::filesystem::path& dir, std::string_view username) {
    const auto path = file_for(dir, username, ".cmd");
    std::error_code ec;
    // One consumer per account. Retry a failed read before claiming the next command.
    const auto claimed = file_for(dir, username, ".cmd.reading");
    if (!std::filesystem::exists(claimed, ec)) {
        if (ec || !std::filesystem::is_regular_file(path, ec)) return std::nullopt;
        std::filesystem::rename(path, claimed, ec);
        if (ec) return std::nullopt;
    }
    auto text = read_text_file(claimed);
    if (!text || text->empty() || !std::filesystem::remove(claimed, ec)) return std::nullopt;
    while (!text->empty() && (text->back() == '\n' || text->back() == '\r' || text->back() == ' ')) text->pop_back();
    return text;
}

bool BoxStatusWatch::update(const std::filesystem::path& dir, std::vector<std::string> usernames, Clock::time_point now,
                            Clock::duration interval) {
    bool came = false;
    if (reading_.valid() && reading_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        last_ = reading_.get();
        came = true;
    }
    if (!reading_.valid() && now >= next_ && !dir.empty() && !usernames.empty()) {
        next_ = now + interval;
        reading_ = core::file_writer().read([dir, usernames = std::move(usernames)] {
            std::vector<Entry> out;
            out.reserve(usernames.size());
            for (const std::string& u : usernames) out.push_back({dir, u, read_running_box_status(dir, u)});
            return out;
        });
    }
    return came;
}

std::optional<BoxStatus> BoxStatusWatch::live(const std::filesystem::path& dir, std::string_view username) const {
    for (const Entry& e : last_)
        if (e.dir == dir && iequals(e.username, username)) return e.status;
    return std::nullopt;
}

} // namespace hailstone
