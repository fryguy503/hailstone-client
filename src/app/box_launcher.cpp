#include "app/box_launcher.h"

#include <algorithm>
#include <cmath>

#include "core/ascii_case.h"

namespace hailstone::app {

namespace {

// The grid of `count` cells on a w x h area whose cells are the largest 16:9 windows.
std::pair<int, int> best_grid(int count, int w, int h) {
    int best_cols = 1;
    double best = -1;
    for (int cols = 1; cols <= count; ++cols) {
        const int rows = (count + cols - 1) / cols;
        const double cw = static_cast<double>(w) / cols;
        const double ch = static_cast<double>(h) / rows;
        const double fit = std::min(cw, ch * 16.0 / 9.0); // the width of the 16:9 window a cell holds
        if (fit > best + 0.5) {
            best = fit;
            best_cols = cols;
        }
    }
    return {best_cols, (count + best_cols - 1) / best_cols};
}

} // namespace

std::vector<BoxRect> arrange_box_windows(std::size_t count, const std::vector<BoxRect>& displays) {
    std::vector<BoxRect> out;
    std::vector<BoxRect> usable;
    for (const auto& d : displays)
        if (d.w > 0 && d.h > 0) usable.push_back(d);
    if (count == 0 || usable.empty()) return out;
    // each display's share by its area, the rounding's leftovers to the largest
    double total = 0;
    for (const auto& d : usable) total += static_cast<double>(d.w) * d.h;
    std::vector<std::size_t> share(usable.size(), 0);
    std::size_t given = 0;
    for (std::size_t i = 0; i < usable.size(); ++i) {
        share[i] = static_cast<std::size_t>(std::floor(static_cast<double>(count) * usable[i].w * usable[i].h / total));
        given += share[i];
    }
    while (given < count) {
        // the display whose cells would be largest with one more
        std::size_t pick = 0;
        double best = -1;
        for (std::size_t i = 0; i < usable.size(); ++i) {
            const double per = static_cast<double>(usable[i].w) * usable[i].h / static_cast<double>(share[i] + 1);
            if (per > best) {
                best = per;
                pick = i;
            }
        }
        ++share[pick];
        ++given;
    }
    for (std::size_t i = 0; i < usable.size(); ++i) {
        if (share[i] == 0) continue;
        const BoxRect& d = usable[i];
        const auto [cols, rows] = best_grid(static_cast<int>(share[i]), d.w, d.h);
        const int cw = d.w / cols;
        const int ch = d.h / rows;
        for (std::size_t k = 0; k < share[i]; ++k) {
            const int col = static_cast<int>(k) % cols;
            const int row = static_cast<int>(k) / cols;
            out.push_back({d.x + col * cw, d.y + row * ch, cw, ch});
        }
    }
    return out;
}

void BoxLauncher::start(const BoxSet& set, bool self_plays, Clock::time_point now, std::vector<BoxRect> rects) {
    set_ = set;
    windows_.clear();
    any_started_ = false;
    for (const auto& e : set.entries) {
        if (!e.on) continue;
        Window w;
        w.entry = e;
        if (rects.size() > windows_.size()) w.rect = rects[windows_.size()];
        windows_.push_back(std::move(w));
    }
    if (self_plays && !windows_.empty()) {
        Window& w = windows_.front();
        w.self = true;
        w.state = BoxWindowState::LoggingIn;
        w.launches = 1;
        w.started = now;
        last_start_ = now;
        any_started_ = true;
    }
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
    if (any_started_ && now - last_start_ < std::chrono::seconds(set_.delay)) return std::nullopt;
    if (set_.pacing == BoxPacing::Ready && loading(now) >= std::max(1, set_.max_loading)) return std::nullopt;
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
    if (crashed && set_.relaunch && w.launches <= kMaxRelaunches) {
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
    if (!ended || w.process >= 0) return false;
    w.state = BoxWindowState::Waiting;
    w.skipped = false;
    w.note.clear();
    return true;
}

void BoxLauncher::note_quit(std::size_t i) {
    if (i < windows_.size()) windows_[i].quit_sent = true;
}

} // namespace hailstone::app
