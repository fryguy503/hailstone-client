// ClientApp: bug reports (app/bug_report.h). The bug report window's screenshot and saved report, and the report
// made at the start from the last run's crash.

#include "app/client_app_internal.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>

#include "core/atomic_file.h"
#include "core/build_info.h"
#include "core/file_time.h"
#include "game/coords.h"
#include "game/eq_names.h"
#include "platform/process.h"

namespace hailstone::app::client_internal {

namespace {
namespace fs = std::filesystem;

// The logs the crashed run wrote, from the crash report's "log:" line: that file and the others of its run (its
// start-up file, other characters'; core/log.h files_of_run). A log named another way (an earlier version's
// hailstone.log) is that file alone.
std::vector<fs::path> crashed_run_logs(const fs::path& crash) {
    auto text = read_text_file(crash);
    if (!text) return {};
    const std::size_t at = text->find("\nlog: ");
    if (at == std::string::npos) return {};
    const fs::path log = text->substr(at + 6, text->find('\n', at + 6) - at - 6);
    std::vector<fs::path> files = log::files_of_run(log);
    std::error_code ec;
    if (files.empty() && fs::exists(log, ec)) files.push_back(log);
    return files;
}

std::string first_line_after(const std::string& text, std::string_view key) {
    const std::size_t at = text.find(key);
    if (at == std::string::npos) return {};
    const std::size_t from = at + key.size();
    return text.substr(from, text.find('\n', from) - from);
}
} // namespace

void ClientApp::wire_bug_reports(UiHost& h) {
    if (!h.save_bug_report) {
        h.bug_report_capture = [this] {
            // The frame the window hides for; a smaller copy, so the report keeps room for more.
            bug_capture_ = platform::cache_dir() / "bug-report-capture.png";
            std::error_code ec;
            fs::remove(bug_capture_, ec); // never last report's picture
            display_.request_screenshot(bug_capture_, 1920, render::VkContext::ScreenshotMode::Capture);
        };
        h.bug_report_now = [this](BugReport& r) { fill_bug_report(r); };
        h.save_bug_report = [this](BugReport r) { return save_bug_report(std::move(r)); };
        h.crash_report_note = [this](const std::string& note) {
            if (!crash_report_ || !crash_saved_) return;
            // Its logs are read, cleaned and packed again: on a thread of its own (poll_crash_note), not the frame's.
            // A note saved while one is being written goes in once that is done.
            crash_note_pending_ = note;
            poll_crash_note();
        };
        h.crash_report_close = [this] {
            // A note being saved finishes on its own (poll_crash_note drops its result); one waiting is not saved.
            crash_note_pending_.reset();
            crash_saved_.reset();
            ui_host_.crash_report = nullptr; // not left pointing at the freed report until the next frame
        };
    }
    poll_crash_note();
    h.crash_report = crash_saved_ ? &*crash_saved_ : nullptr;
}

void ClientApp::add_private_names(BugReport& r) const {
    // Every saved server's accounts: a log can name one played earlier, or a box window's.
    std::vector<std::string>& names = r.accounts;
    for (const ServerProfile& p : list_profiles()) {
        names.push_back(p.username);
        for (const SavedAccount& a : p.accounts) names.push_back(a.username);
    }
    names.push_back(login_view_.username);
    for (const SavedAccount& a : login_view_.accounts) names.push_back(a.username);
    names.push_back(opts_.account);
    names.push_back(opts_.auto_user);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    r.home = platform::home_dir();
    // Every saved server's address and this login's: a private server's is the player's own (written <server>).
    std::vector<std::string>& hosts = r.hosts;
    for (const ServerProfile& p : list_profiles()) hosts.push_back(p.host);
    for (const ServerProfile& p : login_view_.profiles) hosts.push_back(p.host);
    hosts.push_back(server_profile_.host);
    hosts.push_back(opts_.auto_host);
    std::sort(hosts.begin(), hosts.end());
    hosts.erase(std::unique(hosts.begin(), hosts.end()), hosts.end());
}

void ClientApp::poll_crash_note() {
    using namespace std::chrono_literals;
    if (crash_note_saving_.valid()) {
        if (crash_note_saving_.wait_for(0s) != std::future_status::ready) return;
        // (closed meanwhile: crash_saved_ is gone and stays so)
        if (auto saved = crash_note_saving_.get(); saved && crash_saved_) crash_saved_ = std::move(saved);
    }
    if (!crash_note_pending_ || !crash_report_ || !crash_saved_) return;
    crash_report_->text = std::move(*crash_note_pending_);
    crash_note_pending_.reset();
    crash_report_->file = crash_saved_->zip;
    crash_note_saving_ = app::save_bug_report_async(*crash_report_, platform::bug_reports_dir());
}

std::future<std::optional<SavedBugReport>> ClientApp::save_bug_report(BugReport r) {
    if (r.time == 0) fill_bug_report(r); // not filled at its Send (bug_report_now)
    // The files are copied, cleaned and packed on a thread of their own.
    return save_bug_report_async(std::move(r), platform::bug_reports_dir());
}

void ClientApp::fill_bug_report(BugReport& r) {
    r.time = std::time(nullptr);
    std::vector<std::pair<std::string, std::string>> facts = {
        {"Build", std::string("Hailstone ") + build_version()},
        {"System", platform::system_description()},
        {"GPU", display_.gpu_description()},
        {"Display", std::format("{}x{}, {:.0f} fps", display_.swapchain_extent().width, display_.swapchain_extent().height, fps_)},
        {"UI", ui_name_},
        // Its name, not its address: the report is posted in public. One with no name of its own shows its host,
        // which the redaction (BugReport::hosts) writes <server>.
        {"Server", server_profile_.name.empty() ? server_profile_.host : server_profile_.name},
        {"World", char_view_.server_name},
    };
    if (conn_) {
        const auto& w = conn_->world();
        if (const game::Spawn* me = w.player()) {
            facts.emplace_back("Character", std::format("{}, level {} {} {}", conn_->character_name(), me->level,
                                                         game::race_name(me->race), game::stock_class_name(me->class_id)));
            facts.emplace_back("Zone", std::format("{} ({}, id {}, instance {})", w.zone_long_name, w.zone_short_name,
                                                   conn_->zone_id(), conn_->zone_instance()));
            const glm::vec3 at = game::world_to_server(me->position);
            facts.emplace_back("Location", std::format("{:.1f}, {:.1f}, {:.1f}, heading {:.0f}", at.x, at.y, at.z, me->heading));
        }
        if (auto it = w.spawns.find(w.target_id); it != w.spawns.end()) {
            const game::Spawn& t = it->second;
            facts.emplace_back("Target", std::format("{} (id {}, level {} {} {})", t.name, t.id, t.level,
                                                     game::race_name(t.race), game::stock_class_name(t.class_id)));
        }
    }
    // The window's own (the place it took) after the client's.
    facts.insert(facts.end(), r.facts.begin(), r.facts.end());
    r.facts = std::move(facts);
    // This run's logs (the character's file, with the start copied in, then the start-up file and any other
    // character's this run played), then the character's last run's.
    const std::vector<fs::path> run_logs = log::run_files();
    if (!run_logs.empty()) {
        r.logs.insert(r.logs.end(), run_logs.begin(), run_logs.end());
        if (fs::path last = log::previous_run_file(run_logs.front()); !last.empty()) r.logs.push_back(last);
    }
    r.settings = {config_path_, platform::ui_settings_file(ui_name_)};
    if (!ui_character_dir_.empty()) r.settings.push_back(CharacterFiles{ui_character_dir_}.ui_settings(ui_name_));
    r.capture = bug_capture_;
    // Its bytes now: the window opened again deletes and writes that file while this report may still be saved.
    if (!bug_capture_.empty()) r.capture_png = read_text_file(bug_capture_).value_or(std::string());
    r.screenshots = platform::screenshots_dir();
    add_private_names(r);
}

void ClientApp::report_last_crash() {
    const std::vector<fs::path> crashes = unreported_crashes(platform::logs_dir());
    if (crashes.empty()) return;
    // The newest crash is reported with its run's log; older ones left behind are only marked.
    const fs::path crash = crashes.back();
    BugReport r;
    r.crash = true;
    r.category = "Crash";
    std::error_code ec;
    r.time = file_time_to_time_t(fs::last_write_time(crash, ec));
    if (ec) r.time = std::time(nullptr);
    const std::string text = read_text_file(crash).value_or("");
    r.facts = {
        {"What", first_line_after(text, "\nwhat: ")},
        {"Build", first_line_after(text, "\nbuild: ")},
        {"Now running", std::string("Hailstone ") + build_version()},
        {"System", platform::system_description()},
        {"GPU", display_.gpu_description()},
        {"UI", ui_name_},
    };
    for (fs::path& log : crashed_run_logs(crash)) r.logs.push_back(std::move(log));
    r.settings = {config_path_};
    fs::path stem = crash;
    stem.replace_extension();
    r.crash_files.push_back(crash);
    if (fs::path dump = fs::path(stem.string() + ".dmp"); fs::exists(dump, ec)) r.crash_files.push_back(dump);
    add_private_names(r);
    crash_saved_ = app::save_bug_report(r, platform::bug_reports_dir());
    // Marked only once the report is on disk: a failed save offers the crash again next start.
    if (!crash_saved_) return;
    log::info("the last run crashed: report saved to {}", crash_saved_->zip.string());
    for (const fs::path& c : crashes) mark_crash_reported(c);
    // Its files under their new names, for a note added later.
    r.crash_files.clear();
    r.crash_files.push_back(fs::path(stem.string() + ".reported.txt"));
    if (fs::path dump = fs::path(stem.string() + ".reported.dmp"); fs::exists(dump, ec)) r.crash_files.push_back(dump);
    crash_report_ = std::move(r);
}

} // namespace hailstone::app::client_internal
