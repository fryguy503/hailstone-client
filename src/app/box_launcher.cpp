#include "app/box_launcher.h"

#include <algorithm>

#include "app/updater.h"
#include "core/ascii_case.h"
#include "core/path_utf8.h"

namespace hailstone::app {

std::vector<std::string> box_start_args(const BoxEntry& e, const BoxSet& set, const BoxStartArgs& a) {
    const std::filesystem::path exe = a.install_dir / ((e.headless ? "hailstone_box" : "hailstone") + a.exe_suffix);
    // --box-child: only the first window updates the folder and its add-ons (app/updater.h kBoxChildArg)
    std::vector<std::string> args{path_utf8(exe), "--server", a.server_id, "--account", e.username,
                                  std::string(kBoxChildArg)};
    if (!e.character.empty()) args.insert(args.end(), {"--character", e.character});
    else args.push_back("--no-enter");
    if (!e.world.empty()) args.insert(args.end(), {"--world", e.world});
    if (e.minimized) args.push_back("--minimized");
    if (e.headless && set.show_console) args.push_back("--console");
    if (set.background_fps != 0) args.insert(args.end(), {"--background-fps", std::to_string(set.background_fps)});
    if (!a.game_dir.empty()) args.insert(args.end(), {"--game-dir", a.game_dir});
    if (!a.classic_dir.empty()) args.insert(args.end(), {"--classic-dir", a.classic_dir});
    return args;
}

void BoxLauncher::clear() {
    windows_.clear();
    sets_.clear();
}

void BoxLauncher::keep_set(const BoxSet& set) {
    for (auto& s : sets_)
        if (iequals(s.name, set.name)) {
            s = set;
            return;
        }
    sets_.push_back(set);
}

const BoxSet& BoxLauncher::set_of(std::size_t i) const {
    static const BoxSet none;
    if (i < windows_.size())
        for (const auto& s : sets_)
            if (iequals(s.name, windows_[i].set)) return s;
    return none;
}

bool BoxLauncher::has_set(std::string_view name) const {
    return std::any_of(sets_.begin(), sets_.end(), [&](const BoxSet& s) { return iequals(s.name, name); });
}

BoxSet BoxLauncher::all_sets() const {
    if (sets_.empty()) return {};
    BoxSet all = sets_.front();
    for (std::size_t k = 1; k < sets_.size(); ++k) {
        all.name += ", " + sets_[k].name;
        for (const auto& e : sets_[k].entries)
            if (std::none_of(all.entries.begin(), all.entries.end(),
                             [&](const BoxEntry& x) { return iequals(x.username, e.username); }))
                all.entries.push_back(e);
    }
    return all;
}

bool BoxLauncher::start(const BoxSet& set, bool self_plays, Clock::time_point now) {
    clear();
    keep_set(set);
    any_started_ = false;
    for (const auto& e : set.entries) {
        if (!e.on) continue;
        Window w;
        w.entry = e;
        w.set = set.name;
        windows_.push_back(std::move(w));
    }
    // This window plays the first entry that is not a box (an entry ticked Box always starts as one), moved to the
    // front; none: it stays the launcher.
    const auto mine = std::find_if(windows_.begin(), windows_.end(), [](const Window& w) { return !w.entry.headless; });
    if (self_plays && mine != windows_.end()) {
        std::rotate(windows_.begin(), mine, mine + 1);
        Window& w = windows_.front();
        w.self = true;
        w.state = BoxWindowState::LoggingIn;
        w.launches = 1;
        w.started = now;
        last_start_ = now;
        any_started_ = true;
        return true;
    }
    return false;
}

std::size_t BoxLauncher::add(const BoxSet& set, const std::vector<std::size_t>& entries,
                             std::string_view self_account) {
    if (windows_.empty()) any_started_ = false; // (this window is already playing: the first start need not wait)
    keep_set(set);
    if (!self_account.empty() && !find_account(self_account)) {
        const auto e = std::find_if(set.entries.begin(), set.entries.end(),
                                    [&](const BoxEntry& x) { return iequals(x.username, self_account); });
        if (e != set.entries.end()) {
            Window w;
            w.entry = *e;
            w.set = set.name;
            w.self = true;
            w.state = BoxWindowState::InWorld; // (its own status follows, report())
            w.launches = 1;
            windows_.insert(windows_.begin(), std::move(w));
        }
    }
    std::size_t waiting = 0;
    for (const std::size_t k : entries) {
        if (k >= set.entries.size()) continue;
        const BoxEntry& e = set.entries[k];
        if (!self_account.empty() && iequals(e.username, self_account)) continue;
        if (const auto i = find_account(e.username)) {
            if (!relaunch(*i)) continue; // this window's, or running, or already waiting
            if (!iequals(windows_[*i].set, set.name)) windows_[*i].launches = 0; // (another set's crashes do not count)
            windows_[*i].entry = e;
            windows_[*i].set = set.name;
            ++waiting;
            continue;
        }
        Window w;
        w.entry = e;
        w.set = set.name;
        windows_.push_back(std::move(w));
        ++waiting;
    }
    return waiting;
}

bool BoxLauncher::queued() const {
    return std::any_of(windows_.begin(), windows_.end(),
                       [](const Window& w) { return w.state == BoxWindowState::Waiting && !w.skipped; });
}

int BoxLauncher::loading(Clock::time_point now) const {
    int n = 0;
    for (const auto& w : windows_)
        if (box_state_loading(w.state) && now - w.started < kSlow) ++n;
    return n;
}

std::optional<std::size_t> BoxLauncher::due(Clock::time_point now) const {
    std::optional<std::size_t> next;
    for (std::size_t i = 0; i < windows_.size() && !next; ++i)
        if (windows_[i].state == BoxWindowState::Waiting && !windows_[i].skipped) next = i;
    if (!next) return std::nullopt;
    const BoxSet& set = set_of(*next);
    if (any_started_ && now - last_start_ < std::chrono::seconds(set.delay)) return std::nullopt;
    if (set.pacing == BoxPacing::Ready && loading(now) >= std::max(1, set.max_loading)) return std::nullopt;
    return next;
}

void BoxLauncher::started(std::size_t i, int process, Clock::time_point now) {
    if (i >= windows_.size()) return;
    Window& w = windows_[i];
    w.state = BoxWindowState::Starting;
    w.process = process;
    w.started = now;
    w.quit_sent = false;
    w.note.clear();
    ++w.launches;
    last_start_ = now;
    any_started_ = true;
}

void BoxLauncher::start_failed(std::size_t i, std::string why, Clock::time_point now) {
    if (i >= windows_.size()) return;
    Window& w = windows_[i];
    w.state = BoxWindowState::Crashed;
    w.note = std::move(why);
    w.process = -1;
    last_start_ = now; // (the next still waits its turn: a failing start must not race through the set)
    any_started_ = true;
}

void BoxLauncher::report(std::size_t i, const BoxStatus& status) {
    if (i >= windows_.size()) return;
    Window& w = windows_[i];
    // a status left from an earlier run must not move a window that has not started yet, nor one that ended
    if (w.state == BoxWindowState::Waiting || w.state == BoxWindowState::Exited ||
        w.state == BoxWindowState::Crashed)
        return;
    w.state = status.state;
    if (!status.character.empty()) w.character = status.character;
    w.note = status.note;
}

bool BoxLauncher::exited(int process, int code) {
    const auto i = find_process(process);
    if (!i) return false;
    Window& w = windows_[*i];
    w.process = -1;
    const bool crashed = code != 0 && !w.quit_sent;
    w.state = crashed ? BoxWindowState::Crashed : BoxWindowState::Exited;
    if (crashed) w.note = "Closed with error " + std::to_string(code);
    if (crashed && set_of(*i).relaunch && w.launches <= kMaxRelaunches) {
        w.state = BoxWindowState::Waiting;
        w.note = "Starting again after a crash";
        return true;
    }
    return false;
}

std::optional<std::size_t> BoxLauncher::find_process(int process) const {
    if (process < 0) return std::nullopt;
    for (std::size_t i = 0; i < windows_.size(); ++i)
        if (windows_[i].process == process) return i;
    return std::nullopt;
}

std::optional<std::size_t> BoxLauncher::find_account(std::string_view username) const {
    for (std::size_t i = 0; i < windows_.size(); ++i)
        if (iequals(windows_[i].entry.username, username)) return i;
    return std::nullopt;
}

void BoxLauncher::skip(std::size_t i) {
    if (i < windows_.size() && windows_[i].state == BoxWindowState::Waiting) windows_[i].skipped = true;
}

void BoxLauncher::stop() {
    for (std::size_t i = 0; i < windows_.size(); ++i) skip(i);
}

bool BoxLauncher::relaunch(std::size_t i) {
    if (i >= windows_.size() || windows_[i].self) return false;
    Window& w = windows_[i];
    const bool ended = w.state == BoxWindowState::Exited || w.state == BoxWindowState::Crashed ||
                       (w.state == BoxWindowState::Waiting && w.skipped);
    if (!ended || w.running()) return false;
    w.state = BoxWindowState::Waiting;
    w.skipped = false;
    w.note.clear();
    return true;
}

void BoxLauncher::note_quit(std::size_t i) {
    if (i < windows_.size()) windows_[i].quit_sent = true;
}

} // namespace hailstone::app
