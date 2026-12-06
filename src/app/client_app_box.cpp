// ClientApp: the box sets (core/box_sets.h). Playing one from the login screen, its launch's queue and panel
// (app/box_launcher.h), a box window's own status file and commands (core/box_status.h), and the box set screen's
// settings copy and passwords.

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

#include "app/client_app_internal.h"
#include "app/updater.h"
#include "core/ascii_case.h"
#include "core/character_copy.h"
#include "core/path_utf8.h"
#include "core/ui_revision.h"
#include "core/wipe.h"
#include "platform/local_time.h"

namespace hailstone::app::client_internal {

namespace {

constexpr auto kBoxPoll = std::chrono::milliseconds(500);  // the launch reads its windows' status files so often
constexpr auto kBoxOnline = std::chrono::seconds(3);       // the login screen looks for running windows so often
constexpr auto kBoxCommandPoll = std::chrono::milliseconds(500); // a box window looks for a command so often
constexpr int kBoxMaxRetries = 8; // a box window's login tried again at most so many times when no server answers

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

// What the parts of a copy are, in words, for its status.
std::string copy_parts_text(unsigned parts) {
    std::vector<std::string> names;
    if (parts & static_cast<unsigned>(CopyPart::Layout)) names.push_back("window layout");
    if (parts & static_cast<unsigned>(CopyPart::HotButtons)) names.push_back("hot buttons and socials");
    if (parts & static_cast<unsigned>(CopyPart::Chat)) names.push_back("chat");
    if (parts & static_cast<unsigned>(CopyPart::Options)) names.push_back("game options");
    if (parts & static_cast<unsigned>(CopyPart::Settings)) names.push_back("client settings and keys");
    if (parts & static_cast<unsigned>(CopyPart::Scripts)) names.push_back("scripts");
    if (parts & static_cast<unsigned>(CopyPart::Window)) names.push_back("window and frame rate");
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i)
        out += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
    return out;
}

std::string join(const std::vector<std::string>& list) {
    std::string out;
    for (const auto& s : list) out += (out.empty() ? "" : ", ") + s;
    return out;
}

} // namespace

void ClientApp::start_box_set() {
    ui::BoxSetsView& b = login_view_.box;
    const BoxSet* chosen = ui::selected_box_set(login_view_);
    if (!chosen || login_view_.box_launching || login_view_.busy) return;
    if (addons_) addons_->wait_moves(); // an add-on install under way finishes before anything of it may load
    if (const auto missing = ui::box_missing_passwords(login_view_); !missing.empty()) {
        b.status = {"No saved password for " + join(missing) + ": save them first (Passwords).", true};
        return;
    }
    const BoxSet set = *chosen; // (storing the settings reads the profiles again)
    auto saved = ui::store_login_settings(login_view_, config_);
    if (!saved) return; // the status says why
    config_.save(config_path_);
    box_server_id_ = saved->id;
    box_dir_ = box_status_dir(saved->id);
    std::size_t count = 0;
    for (const auto& e : set.entries) count += e.on ? 1 : 0;
    const bool self = !set.launcher;
    box_launcher_.start(set, self, Clock::now());
    // an earlier run's status files and commands are not this launch's
    for (const auto& w : box_launcher_.windows()) {
        remove_box_status(box_dir_, w.entry.username);
        (void)take_box_command(box_dir_, w.entry.username);
    }
    login_view_.box_launching = true;
    b.status = {};
    log::info("box: playing the set {} ({} windows{})", set.name, count, self ? ", this window plays the first" : "");
    if (self && !box_launcher_.empty()) {
        const auto& first = box_launcher_.windows().front();
        ui::pick_account(login_view_, first.entry.username);
        if (login_view_.password.empty()) {
            b.status = {"No saved password for " + first.entry.username + ".", true};
            return;
        }
        box_play_ = true;
        box_character_ = first.entry.character;
        box_world_ = first.entry.world;
        start_login();
    }
}

void ClientApp::start_box_window(std::size_t i, Clock::time_point now) {
    const auto& w = box_launcher_.windows()[i];
    const BoxEntry& e = w.entry;
#if defined(_WIN32)
    const std::filesystem::path exe = platform::install_dir() / "hailstone.exe";
#else
    const std::filesystem::path exe = platform::install_dir() / "hailstone";
#endif
    // --box-child: only the first window updates the folder and its add-ons (app/updater.h kBoxChildArg)
    std::vector<std::string> args{path_utf8(exe), "--server", box_server_id_, "--account", e.username,
                                  std::string(kBoxChildArg)};
    if (!e.character.empty()) args.insert(args.end(), {"--character", e.character});
    else args.push_back("--no-enter");
    if (!e.world.empty()) args.insert(args.end(), {"--world", e.world});
    if (e.minimized) args.push_back("--minimized");
    if (box_launcher_.set().background_fps != 0)
        args.insert(args.end(), {"--background-fps", std::to_string(box_launcher_.set().background_fps)});
    if (!opts_.game_dir.empty()) args.insert(args.end(), {"--game-dir", opts_.game_dir});
    if (!opts_.classic_dir.empty()) args.insert(args.end(), {"--classic-dir", opts_.classic_dir});
    remove_box_status(box_dir_, e.username); // (a launch, not a frame's routine: done here and now)
    (void)take_box_command(box_dir_, e.username);
    box_launch_watch_.clear();
    std::string error;
    int process = -1;
    if (box_clients_.start(args, error, &process)) {
        log::info("box: started a window for {}", e.username);
        box_launcher_.started(i, process, now);
    } else {
        log::warn("box: could not start a window for {}: {}", e.username, error);
        box_launcher_.start_failed(i, "Could not start: " + error, now);
    }
}

void ClientApp::update_box_launch() {
    const auto now = Clock::now();
    ui::BoxLaunchView* const launch = box_launcher_.empty() ? nullptr : &box_launch_view_;
    // hs.BoxLaunch is kept by a cached HUD while its view stands still (lua_ui.cpp hs_read_classes).
    if (launch != ui_host_.box_launch) core::ui_revision::bump(core::ui_revision::Source::Game);
    ui_host_.box_launch = launch;
    if (auto act = std::exchange(ui_host_.box_launch_action, std::nullopt))
        box_launch_action(static_cast<ui::BoxLaunchAction>(act->first), act->second);
    for (const auto& [process, code] : box_clients_.poll()) {
        const auto i = box_launcher_.find_process(process);
        if (box_launcher_.exited(process, code))
            log::warn("box: the window for {} closed with error {}: starting it again",
                      box_launcher_.windows()[*i].entry.username, code);
        else if (i)
            log::info("box: the window for {} closed ({})", box_launcher_.windows()[*i].entry.username, code);
    }
    if (screen_ == Screen::Loading || screen_ == Screen::InGame) box_entering_ = false;
    update_box_pick(now);
    update_box_self_status(now);

    // on the login screen: which of the picked set's accounts have a window running (the copy leaves them alone),
    // read on the reader thread (core/file_writer.h) every few seconds
    if (screen_ == Screen::Login) {
        const BoxSet* set = ui::selected_box_set(login_view_);
        const std::string id = ui::selected_profile_id(login_view_);
        if (!set || id.empty()) {
            login_view_.box.online.clear();
        } else {
            const auto dir = box_status_dir(id);
            std::vector<std::string> users;
            for (const auto& e : set->entries) users.push_back(e.username);
            if (box_online_watch_.update(dir, std::move(users), now, kBoxOnline)) {
                std::vector<std::string> online;
                for (const auto& e : set->entries)
                    if (box_online_watch_.live(dir, e.username)) online.push_back(lower(e.username));
                login_view_.box.online = std::move(online);
            }
        }
    }

    if (box_launcher_.empty()) {
        login_view_.box_launching = false;
        return;
    }
    if (now >= box_poll_at_) {
        box_poll_at_ = now + kBoxPoll;
        // (the windows' status files read on the reader thread: what the last read found)
        std::vector<std::string> users;
        for (const auto& w : box_launcher_.windows())
            if (!w.self && w.process >= 0) users.push_back(w.entry.username);
        box_launch_watch_.update(box_dir_, std::move(users), now, {});
        for (std::size_t i = 0; i < box_launcher_.windows().size(); ++i) {
            const auto& w = box_launcher_.windows()[i];
            if (w.self) {
                box_launcher_.report(i, own_box_status());
            } else if (w.process >= 0) {
                if (auto st = box_launch_watch_.live(box_dir_, w.entry.username)) box_launcher_.report(i, *st);
            }
        }
        // the panel's view
        ui::BoxLaunchView v;
        v.set = box_launcher_.set().name;
        v.queued = box_launcher_.queued();
        for (const auto& w : box_launcher_.windows()) {
            ui::BoxLaunchRow r;
            r.username = w.entry.username;
            r.character = !w.character.empty() ? w.character : w.entry.character;
            r.world = w.entry.world;
            r.tag = w.entry.tag;
            r.state = box_state_name(w.state);
            r.note = w.note;
            if (w.skipped && w.state == BoxWindowState::Waiting) r.note = "Left out";
            r.self = w.self;
            r.running = w.self || w.process >= 0;
            r.launches = w.launches;
            if (w.state == BoxWindowState::Waiting && !w.skipped) ++v.waiting;
            else if (box_state_loading(w.state)) ++v.loading;
            else if (w.state == BoxWindowState::InWorld) ++v.in_world;
            else if (w.state == BoxWindowState::Crashed || w.state == BoxWindowState::AtLogin) ++v.failed;
            v.rows.push_back(std::move(r));
        }
        if (!(v == box_launch_view_)) core::ui_revision::bump(core::ui_revision::Source::Game);
        box_launch_view_ = std::move(v);
    }
    if (auto i = box_launcher_.due(now)) start_box_window(*i, now);
    // another set can play once this one has nothing queued and none of its windows runs (this one aside)
    login_view_.box_launching = box_launcher_.queued() || box_clients_.running() > 0;
}

std::string ClientApp::box_self_account() const {
    if (opts_.box_child) return opts_.account;
    return login_view_.username;
}

namespace {

std::string pick_key(std::string_view set, std::string_view account) {
    return lower(set) + "\n" + lower(account);
}

} // namespace

void ClientApp::update_box_pick(Clock::time_point now) {
    const bool in_game = screen_ == Screen::InGame;
    ui_host_.box_pick = in_game ? &box_pick_view_ : nullptr;
    if (!in_game) {
        ui_host_.box_pick_action.reset();
        ui_host_.box_pick_asked = false;
        return;
    }
    if (auto act = std::exchange(ui_host_.box_pick_action, std::nullopt))
        box_pick_action(static_cast<ui::BoxPickAction>(act->first), act->second);
    // the status files are read only while the window reads the view (shown), and every few seconds at most
    if (!std::exchange(ui_host_.box_pick_asked, false) || now < box_pick_at_) return;
    box_pick_at_ = now + kBoxOnline;
    refresh_box_pick();
}

void ClientApp::refresh_box_pick() {
    ui::BoxPickView& v = box_pick_view_;
    const BoxSets& all = login_view_.box.sets;
    const std::string id = ui::selected_profile_id(login_view_);
    const std::string self = box_self_account();
    v.sets.clear();
    for (const auto& set : all.sets) v.sets.push_back(set.name);
    // the set shown: the one picked here before, else the first holding this window's account, else the login
    // screen's
    const BoxSet* set = box_pick_set_.empty() ? nullptr : find_box_set(all, box_pick_set_);
    if (!set && !self.empty())
        for (const auto& s : all.sets)
            if (std::any_of(s.entries.begin(), s.entries.end(),
                            [&](const BoxEntry& e) { return iequals(e.username, self); })) {
                set = &s;
                break;
            }
    if (!set) set = ui::selected_box_set(login_view_);
    if (!set && !all.sets.empty()) set = &all.sets.front();
    box_pick_set_ = set ? set->name : std::string();
    v.selected = set ? static_cast<int>(set - all.sets.data()) : -1;
    v.rows.clear();
    v.ticked = 0;
    v.missing.clear();
    v.blocked.clear();
    if (id.empty()) {
        v.blocked = "Box sets belong to a saved server, and this login has none.";
        return;
    }
    if (!set) {
        v.blocked = "This server has no box sets: make one on the login screen's Box set.";
        return;
    }
    const auto dir = box_status_dir(id);
    {
        // (read on the reader thread: the rows show what the last read found; refresh_box_pick runs every few seconds)
        std::vector<std::string> users;
        for (const auto& e : set->entries) users.push_back(e.username);
        box_pick_watch_.update(dir, std::move(users), Clock::now(), {});
    }
    std::vector<std::size_t> ticked;
    for (std::size_t k = 0; k < set->entries.size(); ++k) {
        const BoxEntry& e = set->entries[k];
        ui::BoxPickRow r;
        r.username = e.username;
        r.character = e.character;
        r.world = e.world;
        r.tag = e.tag;
        r.self = !self.empty() && iequals(e.username, self);
        if (!r.self)
            if (auto st = box_pick_watch_.live(dir, e.username)) {
                r.online = true;
                if (!st->character.empty()) r.character = st->character;
            }
        const auto pick = box_picks_.find(pick_key(set->name, e.username));
        r.on = !r.self && !r.online && (pick != box_picks_.end() ? pick->second : e.on);
        if (r.on) {
            ++v.ticked;
            ticked.push_back(k);
        }
        v.rows.push_back(std::move(r));
    }
    v.missing = ui::box_missing_passwords(login_view_, *set, ticked);
}

void ClientApp::box_pick_action(ui::BoxPickAction action, int index) {
    using A = ui::BoxPickAction;
    ui::BoxPickView& v = box_pick_view_;
    const BoxSet* set = find_box_set(login_view_.box.sets, box_pick_set_);
    const bool row = set && index >= 0 && index < static_cast<int>(v.rows.size()) &&
                     v.rows.size() == set->entries.size();
    switch (action) {
    case A::PickSet:
        if (index >= 0 && index < static_cast<int>(login_view_.box.sets.sets.size())) {
            box_pick_set_ = login_view_.box.sets.sets[static_cast<std::size_t>(index)].name;
            v.status = {};
        }
        break;
    case A::Toggle:
        if (row) {
            const ui::BoxPickRow& r = v.rows[static_cast<std::size_t>(index)];
            if (!r.self && !r.online) box_picks_[pick_key(set->name, r.username)] = !r.on;
        }
        break;
    case A::All:
        if (set)
            for (const auto& r : v.rows)
                if (!r.self && !r.online) box_picks_[pick_key(set->name, r.username)] = index != 0;
        break;
    case A::Start:
        start_box_entries();
        break;
    case A::None:
        break;
    }
    box_pick_at_ = {};
    ui_host_.box_pick_asked = true; // (the window shows it at once)
}

void ClientApp::start_box_entries() {
    ui::BoxPickView& v = box_pick_view_;
    refresh_box_pick(); // who is online now, just before starting
    const BoxSet* found = find_box_set(login_view_.box.sets, box_pick_set_);
    const std::string id = ui::selected_profile_id(login_view_);
    if (!found || id.empty() || !v.blocked.empty() || v.rows.size() != found->entries.size()) return;
    std::vector<std::size_t> entries;
    for (std::size_t k = 0; k < v.rows.size(); ++k)
        if (v.rows[k].on) entries.push_back(k);
    if (entries.empty()) {
        v.status = {"Nothing ticked to start.", true};
        return;
    }
    if (!v.missing.empty()) {
        v.status = {"No saved password for " + join(v.missing) + ": save them on the login screen's Box set (Passwords).",
                    true};
        return;
    }
    if (!box_launcher_.empty() && !iequals(box_launcher_.set().name, found->name)) {
        if (box_launcher_.queued() || box_clients_.running() > 0) {
            v.status = {"The set " + box_launcher_.set().name +
                            " still runs from this window: close its windows or let it finish first.",
                        true};
            return;
        }
        box_launcher_.clear();
        box_launch_view_ = {};
    }
    const BoxSet set = *found;
    if (addons_) addons_->wait_moves(); // an add-on install under way finishes before anything of it may load
    box_server_id_ = id;
    box_dir_ = box_status_dir(id);
    const std::size_t n = box_launcher_.add(set, entries, box_self_account());
    v.status = n == 0 ? ui::StatusLine{"Nothing to start: those windows run or wait already.", false}
                      : ui::StatusLine{std::format("Starting {} window{} of {}.", n, n == 1 ? "" : "s", set.name),
                                       false};
    log::info("box: in the world, starting {} of the set {}", n, set.name);
    box_poll_at_ = {};
}

void ClientApp::update_box_self_status(Clock::time_point now) {
    // a box window writes its own (update_box_child)
    std::string account;
    if (!opts_.box_child)
        for (const auto& w : box_launcher_.windows())
            if (w.self) account = w.entry.username;
    // (back at the login screen and logged in to another account, this window no longer plays it)
    if (!account.empty() && !iequals(account, box_self_account())) account.clear();
    (void)now;
    if (account.empty() || box_dir_.empty()) {
        if (!box_self_written_.empty()) remove_box_status_later(box_self_dir_, box_self_written_);
        box_self_written_.clear();
        box_self_lock_.release();
        return;
    }
    const bool moved = box_self_written_ != account || box_self_dir_ != box_dir_;
    if (moved) {
        if (!box_self_written_.empty()) remove_box_status_later(box_self_dir_, box_self_written_);
        // The account's lock says the window runs, for as long as it does (core/box_status.h): no heartbeat.
        box_self_lock_.release();
        take_box_lock(box_self_lock_, box_dir_, account);
    }
    // Written when it changes, and only then (on the file thread).
    const BoxStatus s = own_box_status();
    if (moved || s.state != box_self_last_.state || s.character != box_self_last_.character ||
        s.note != box_self_last_.note) {
        save_box_status_later(box_dir_, account, s);
        box_self_written_ = account;
        box_self_dir_ = box_dir_;
        box_self_last_ = s;
    }
}

void ClientApp::take_box_lock(platform::HeldLock& lock, const std::filesystem::path& dir, std::string_view account) {
    // (once per account a window plays: a file opened on the frame, then held)
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::string error;
    if (!lock.take(box_lock_file(dir, account), error))
        log::warn("box: cannot hold the lock for {}: {} (its window will not count as running)", account, error);
}

void ClientApp::box_launch_action(ui::BoxLaunchAction action, int index) {
    using A = ui::BoxLaunchAction;
    const auto& ws = box_launcher_.windows();
    const bool row = index >= 0 && index < static_cast<int>(ws.size());
    const auto i = static_cast<std::size_t>(std::max(0, index));
    switch (action) {
    case A::Focus:
        if (!row) break;
        if (ws[i].self) window_.raise_focused();
        else if (ws[i].process >= 0) send_box_command_later(box_dir_, ws[i].entry.username, "focus");
        break;
    case A::Relaunch:
        if (row) box_launcher_.relaunch(i);
        break;
    case A::Skip:
        if (row) box_launcher_.skip(i);
        break;
    case A::Close:
        if (row && !ws[i].self && ws[i].process >= 0) {
            send_box_command_later(box_dir_, ws[i].entry.username, "quit");
            box_launcher_.note_quit(i);
        }
        break;
    case A::Stop:
        box_launcher_.stop();
        break;
    case A::CloseAll:
        box_launcher_.stop();
        for (std::size_t k = 0; k < ws.size(); ++k)
            if (!ws[k].self && ws[k].process >= 0) {
                send_box_command_later(box_dir_, ws[k].entry.username, "quit");
                box_launcher_.note_quit(k);
            }
        break;
    case A::Clear:
        if (!box_launcher_.queued() && box_clients_.running() == 0) {
            box_launcher_.clear();
            box_launch_view_ = {};
        }
        break;
    case A::None:
        break;
    }
    box_poll_at_ = {}; // (the panel shows it at once)
}

BoxStatus ClientApp::own_box_status() const {
    BoxStatus s;
    s.beat = box_now_seconds();
    s.character = conn_ ? conn_->character_name() : box_character_;
    if (box_retry_at_) {
        s.state = BoxWindowState::Retrying;
        s.note = login_view_.status.text;
        return s;
    }
    if (login_) {
        switch (login_->state()) {
        case net::LoginState::ServerList:
        case net::LoginState::KickOffered:
        case net::LoginState::Kicking:
        case net::LoginState::PlayAccepted:
            s.state = BoxWindowState::ServerSelect;
            break;
        default:
            s.state = BoxWindowState::LoggingIn;
            break;
        }
        return s;
    }
    switch (screen_) {
    case Screen::Login:
        s.state = BoxWindowState::AtLogin;
        if (login_view_.status.is_error) s.note = login_view_.status.text;
        break;
    case Screen::Servers:
        s.state = BoxWindowState::ServerSelect;
        break;
    case Screen::Characters:
    case Screen::Create:
        // its character still to be entered: loading as far as the queue is concerned
        s.state = (box_entering_ || !box_character_.empty()) ? BoxWindowState::Entering
                                                              : BoxWindowState::CharacterSelect;
        // (its character not on the account, a name typed in on the box set screen: the launch shows why it stopped)
        if (char_view_.status.is_error) s.note = char_view_.status.text;
        break;
    case Screen::Loading:
        s.state = BoxWindowState::Entering;
        break;
    case Screen::InGame:
        s.state = BoxWindowState::InWorld;
        break;
    }
    return s;
}

void ClientApp::update_box_child() {
    if (!opts_.box_child || opts_.account.empty()) return;
    const auto now = Clock::now();
    if (screen_ == Screen::Loading || screen_ == Screen::InGame) box_entering_ = false;
    if (box_retry_at_ && now >= *box_retry_at_) {
        box_retry_at_.reset();
        log::info("box: trying the login again ({})", box_retries_);
        start_account_login();
    }
    if (box_child_dir_.empty()) {
        const std::string id = ui::selected_profile_id(login_view_);
        if (id.empty()) return;
        box_child_dir_ = box_status_dir(id);
    }
    // The account's lock says the window runs, for as long as it does (core/box_status.h): no heartbeat.
    if (!box_child_lock_.held() && !box_child_lock_tried_) {
        box_child_lock_tried_ = true;
        take_box_lock(box_child_lock_, box_child_dir_, opts_.account);
    }
    // The status is written when it changes, and only then, on the file thread; the command is looked for every
    // half second, on its reader thread (core/file_writer.h).
    const BoxStatus s = own_box_status();
    if (s.state != box_child_written_.state || s.character != box_child_written_.character ||
        s.note != box_child_written_.note) {
        save_box_status_later(box_child_dir_, opts_.account, s);
        box_child_written_ = s;
    }
    if (box_child_cmd_.valid() && box_child_cmd_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        if (auto cmd = box_child_cmd_.get()) {
            log::info("box: the launcher asks: {}", *cmd);
            if (*cmd == "focus") window_.raise_focused();
            else if (*cmd == "quit") window_.push_close_request(); // (in the world: camps to the desktop)
        }
    }
    if (!box_child_cmd_.valid() && now >= box_child_cmd_at_) {
        box_child_cmd_at_ = now + kBoxCommandPoll;
        box_child_cmd_ = core::file_writer().read(
            [dir = box_child_dir_, account = opts_.account] { return take_box_command(dir, account); });
    }
}

void ClientApp::end_box_child() {
    // Left behind, the status would say "in the world" until it went stale (kBoxStatusStale), and a Copy settings or
    // the online list in that time would count the character as playing. A crash still leaves it to go stale.
    if (opts_.box_child && !opts_.account.empty() && !box_child_dir_.empty())
        remove_box_status_later(box_child_dir_, opts_.account);
    // the same for a window that played in a launch it started (update_box_self_status)
    if (!box_self_written_.empty()) remove_box_status_later(box_self_dir_, box_self_written_);
    box_self_written_.clear();
    // (and the locks go: the windows are not running any more; a crash lets them go too)
    box_child_lock_.release();
    box_self_lock_.release();
}

bool ClientApp::box_login_retry(std::string_view kind) {
    if (!opts_.box_child || opts_.account.empty() || kind != "connect" || box_retries_ >= kBoxMaxRetries)
        return false;
    const int wait = std::min(60, 5 << box_retries_);
    ++box_retries_;
    box_retry_at_ = Clock::now() + std::chrono::seconds(wait);
    login_view_.status = {std::format("No answer from the login server: trying again in {} s (try {} of {}).", wait,
                                      box_retries_ + 1, kBoxMaxRetries + 1),
                          false};
    return true;
}

void ClientApp::box_sets_changed() {
    ui::BoxSetsView& b = login_view_.box;
    const std::string id = ui::selected_profile_id(login_view_);
    if (id.empty()) return;
    if (const BoxSet* set = ui::selected_box_set(login_view_)) b.sets.last = set->name;
    if (!save_box_sets(id, b.sets, login_view_.servers_dir))
        b.status = {"The box sets could not be saved (servers/" + id + "/boxsets.ini).", true};
}

void ClientApp::box_copy_settings() {
    ui::BoxSetsView& b = login_view_.box;
    const BoxSet* set = ui::selected_box_set(login_view_);
    const std::string id = ui::selected_profile_id(login_view_);
    if (!set || id.empty() || b.copy_from < 0 || b.copy_from >= static_cast<int>(set->entries.size())) return;
    const BoxEntry& from = set->entries[static_cast<std::size_t>(b.copy_from)];
    if (from.character.empty() || from.world.empty()) {
        b.status = {"Pick the character " + from.username + " plays first: its settings are copied.", true};
        return;
    }
    std::vector<CopyTarget> to;
    std::vector<std::string> playing, unset;
    for (const int k : b.copy_to) {
        if (k < 0 || k >= static_cast<int>(set->entries.size()) || k == b.copy_from) continue;
        const BoxEntry& e = set->entries[static_cast<std::size_t>(k)];
        if (e.character.empty() || e.world.empty()) unset.push_back(e.username);
        else if (ui::box_online(login_view_, e.username)) playing.push_back(e.character);
        else to.push_back({e.world, e.character});
    }
    if (to.empty() || b.copy_parts == 0) {
        b.status = {playing.empty() ? "Nothing to copy to." : "Nothing copied: " + join(playing) + (playing.size() == 1 ? " is" : " are") + " playing now.",
                    true};
        return;
    }
    std::string stamp = "copy";
    if (auto tm = platform::local_time(std::time(nullptr)))
        stamp = std::format("{:04}{:02}{:02}-{:02}{:02}{:02}", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                            tm->tm_hour, tm->tm_min, tm->tm_sec);
    const auto root = copy_backups_dir(id, login_view_.servers_dir);
    const CopyReport r = copy_character_settings(id, {from.world, from.character}, to, b.copy_parts, root, stamp,
                                                 login_view_.servers_dir, config_path_);
    std::string text = std::format("Copied {}'s {} to {} character{} ({} file{}).", from.character,
                                   copy_parts_text(b.copy_parts), r.characters, r.characters == 1 ? "" : "s", r.files,
                                   r.files == 1 ? "" : "s");
    if (!playing.empty()) text += " Left out, playing now: " + join(playing) + ".";
    if (!unset.empty()) text += " Left out, no character picked: " + join(unset) + ".";
    if (!r.failed.empty()) text += " Not copied: " + join(r.failed) + ".";
    b.status = {text, !r.failed.empty()};
    log::info("box: {}", text);
    b.copy_backup = describe_copy_backup(last_copy_backup(root));
    b.copy_to.clear();
}

void ClientApp::box_copy_undo() {
    ui::BoxSetsView& b = login_view_.box;
    const std::string id = ui::selected_profile_id(login_view_);
    if (id.empty()) return;
    const auto backup = last_copy_backup(copy_backups_dir(id, login_view_.servers_dir));
    if (backup.empty()) return;
    const int n = undo_character_copy(id, backup, login_view_.servers_dir);
    b.status = n < 0 ? ui::StatusLine{"The last copy could not be undone (its backup is kept).", true}
                     : ui::StatusLine{std::format("The last copy is undone ({} file{}).", n, n == 1 ? "" : "s"), false};
    b.copy_backup = describe_copy_backup(last_copy_backup(copy_backups_dir(id, login_view_.servers_dir)));
}

void ClientApp::box_save_passwords() {
    ui::BoxSetsView& b = login_view_.box;
    std::vector<std::string> failed;
    int saved = 0;
    if (!ui::can_save_passwords(login_view_) || b.password.empty()) {
        core::wipe(b.password);
        b.password_for.clear();
        return;
    }
    const std::string server = ui::credential_server(login_view_);
    for (const auto& name : b.password_for) {
        auto a = std::find_if(login_view_.accounts.begin(), login_view_.accounts.end(),
                              [&](const SavedAccount& s) { return iequals(s.username, name); });
        if (a == login_view_.accounts.end()) continue;
        if (login_view_.credentials->save(server, a->username, b.password)) {
            a->save_password = true;
            ++saved;
        } else {
            failed.push_back(a->username);
        }
    }
    core::wipe(b.password);
    b.password_for.clear();
    if (ui::store_login_settings(login_view_, config_)) config_.save(config_path_);
    b.status = failed.empty()
                   ? ui::StatusLine{std::format("The password is saved for {} account{}.", saved, saved == 1 ? "" : "s"),
                                    false}
                   : ui::StatusLine{"The keyring refused the password for " + join(failed) + ": " +
                                        login_view_.credentials->error(),
                                    true};
}

void ClientApp::box_add_account() {
    ui::BoxSetsView& b = login_view_.box;
    std::string username = b.new_username;
    while (!username.empty() && std::isspace(static_cast<unsigned char>(username.front()))) username.erase(0, 1);
    while (!username.empty() && std::isspace(static_cast<unsigned char>(username.back()))) username.pop_back();
    const int copy_from = std::exchange(b.new_copy_from, -1);
    const unsigned copy_parts = std::exchange(b.new_copy_parts, 0u);
    if (const std::string why = ui::box_add_account(login_view_); !why.empty()) {
        b.status = {why, true};
        return;
    }
    const ui::StatusLine added = b.status; // (saving the server reads its profiles again)
    if (ui::store_login_settings(login_view_, config_)) config_.save(config_path_);
    else b.status = {"The account could not be saved: " + login_view_.status.text, true};
    box_sets_changed();
    if (b.status.is_error) return;
    b.status = added;
    // Another character's settings for the new one, so its first login starts with them (its folder is made now).
    const BoxSet* set = ui::selected_box_set(login_view_);
    if (!set || copy_from < 0 || copy_parts == 0 || copy_from >= static_cast<int>(set->entries.size())) return;
    const auto to = std::find_if(set->entries.begin(), set->entries.end(),
                                 [&](const BoxEntry& e) { return iequals(e.username, username); });
    if (to == set->entries.end() || to->character.empty()) {
        b.status = {added.text + " Nothing copied: it plays no character yet.", true};
        return;
    }
    const int k = static_cast<int>(to - set->entries.begin());
    if (k == copy_from) return;
    b.copy_from = copy_from;
    b.copy_to = {k};
    b.copy_parts = copy_parts;
    b.status = {};
    box_copy_settings();
    b.status = b.status.text.empty() ? added : ui::StatusLine{added.text + " " + b.status.text, b.status.is_error};
}

} // namespace hailstone::app::client_internal
