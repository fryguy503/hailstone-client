// ClientApp: the box sets (core/box_sets.h). Playing one from the login screen, its launch's queue and panel
// (app/box_launcher.h), a box window's own status file and commands (core/box_status.h), and the box set screen's
// settings copy and passwords.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "app/box_view_input.h"
#include "app/box_windows.h"
#include "app/hsbox_command.h"
#include "app/client_app_internal.h"
#include "app/updater.h"
#include "app/world_click.h"
#include "core/ascii_case.h"
#include "core/build_info.h"
#include "core/character_copy.h"
#include "core/frame_sections.h"
#include "core/path_utf8.h"
#include "core/ui_revision.h"
#include "core/wipe.h"
#include "game/clicks.h"
#include "platform/paths.h"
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
    drop_login_scene(); // only now: a press that starts nothing leaves the scene up
    config_.save(config_path_);
    box_server_id_ = saved->id;
    box_dir_ = box_status_dir(saved->id);
    std::size_t count = 0;
    for (const auto& e : set.entries) count += e.on ? 1 : 0;
    // This window plays the first entry that is not a box, unless the set keeps it the launcher; a set of boxes alone
    // leaves it the launcher too (it shows them).
    const bool self = box_launcher_.start(set, !set.launcher, Clock::now());
    // an earlier run's status files and commands are not this launch's
    for (const auto& w : box_launcher_.windows()) {
        remove_box_status(box_dir_, w.entry.username);
        clear_box_commands(box_dir_, w.entry.username);
    }
    login_view_.box_launching = true;
    b.status = {};
    // A launcher window may show the set's headless boxes (step 3d): the server's assets are over the asset folder, as
    // a login would put them, before the boxes' copies read the game files.
    if (!self) apply_server_profile(*saved);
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
    BoxStartArgs sa;
    sa.install_dir = platform::install_dir();
#if defined(_WIN32)
    sa.exe_suffix = ".exe";
#endif
    sa.server_id = box_server_id_;
    sa.game_dir = opts_.game_dir;
    sa.classic_dir = opts_.classic_dir;
    const std::vector<std::string> args = box_start_args(e, box_launcher_.set_of(i), sa);
    remove_box_status(box_dir_, e.username); // (a launch, not a frame's routine: done here and now)
    clear_box_commands(box_dir_, e.username);
    box_launch_watch_.clear();
    std::string error;
    int process = -1;
    if (box_clients_.start(args, error, &process)) {
        log::info("box: started {} for {}", e.headless ? "a box" : "a window", e.username);
        box_launcher_.started(i, process, now);
    } else {
        log::warn("box: could not start {} for {}: {}", e.headless ? "a box" : "a window", e.username, error);
        box_launcher_.start_failed(i, "Could not start: " + error, now);
    }
}

void ClientApp::update_box_launch() {
    const auto now = Clock::now();
    if (auto act = std::exchange(ui_host_.box_launch_action, std::nullopt))
        box_launch_action(static_cast<ui::BoxLaunchAction>(act->first), act->second);
    for (const auto& [action, index] : std::exchange(hsbox_actions_, {})) box_launch_action(action, index);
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

    if (now >= box_poll_at_) {
        box_poll_at_ = now + kBoxPoll;
        // The set's windows (app/box_view.h): this window's launch's, then the set's others that run, whichever
        // window started them, by their status files (read on the reader thread: what the last read found).
        std::string server_id;
        const std::optional<BoxSet> set = box_view_set(server_id);
        if (box_launcher_.empty() && set) {
            box_server_id_ = server_id;
            box_dir_ = box_status_dir(server_id);
        }
        // (the account this window plays and writes the status of: a box window's own, or its launch's first)
        const std::string own = opts_.box_child ? opts_.account : box_self_written_;
        const BoxSet* const view_set = set ? &*set : nullptr;
        box_launch_watch_.update(box_dir_, box_view_accounts(box_launcher_, view_set, own), now, {});
        for (std::size_t i = 0; i < box_launcher_.windows().size(); ++i) {
            const auto& w = box_launcher_.windows()[i];
            if (w.self) box_launcher_.report(i, own_box_status());
            else if (w.running())
                if (auto st = box_launch_watch_.live(box_dir_, w.entry.username)) box_launcher_.report(i, *st);
        }
        box_view_ = box_view_rows(box_launcher_, view_set, own, [&](std::string_view account) {
            return box_launch_watch_.live(box_dir_, account);
        });
        update_box_display();
        // the panel's view
        ui::BoxLaunchView v;
        v.set = set ? set->name : std::string(); // (a launch of several sets: all their names)
        v.queued = box_launcher_.queued();
        v.can_show = !plays_own_character();
        bool shown_left_world = false;
        for (const BoxViewRow& w : box_view_) {
            ui::BoxLaunchRow r;
            r.username = w.entry.username;
            r.character = w.character;
            r.world = w.entry.world;
            r.tag = w.entry.tag;
            r.state = box_state_name(w.state);
            r.note = w.note;
            if (w.skipped && w.state == BoxWindowState::Waiting) r.note = "Left out";
            if (const auto refusal = box_display_refusals_.find(w.entry.username); refusal != box_display_refusals_.end())
                r.note = refusal->second;
            r.self = w.self;
            r.running = w.running;
            r.launches = w.launches;
            r.headless = w.entry.headless;
            r.set_character = w.entry.character;
            r.linked = w.box && box_copies_ &&
                       std::ranges::find(box_display_boxes_, w.entry.username, &BoxCopies::Box::account) !=
                           box_display_boxes_.end();
            if (box_shown_)
                for (const auto& b : box_display_boxes_)
                    r.shown |= b.epoch == *box_shown_ && b.account == w.entry.username;
            // A shown box that camped to character select, or is entering another character (step 4b), has no world
            // of this copy's to show: this window lets it go. (Entering alone is also a zone change: kept.)
            if (r.shown && ((w.state != BoxWindowState::InWorld && w.state != BoxWindowState::Camping &&
                             w.state != BoxWindowState::Entering) ||
                            (!w.character.empty() && !iequals(w.character, box_shown_character_))))
                shown_left_world = true;
            if (w.state == BoxWindowState::Waiting && !w.skipped) ++v.waiting;
            else if (box_state_loading(w.state)) ++v.loading;
            else if (w.state == BoxWindowState::InWorld || w.state == BoxWindowState::Camping) ++v.in_world;
            else if (w.state == BoxWindowState::Crashed || w.state == BoxWindowState::AtLogin) ++v.failed;
            v.rows.push_back(std::move(r));
        }
        if (!(v == box_launch_view_)) core::ui_revision::bump(core::ui_revision::Source::Game);
        box_launch_view_ = std::move(v);
        if (shown_left_world) {
            log::info("box: {} left the world: no longer shown", box_shown_character_);
            hide_box();
        }
    }
    if (auto i = box_launcher_.due(now)) start_box_window(*i, now);
    // another set can play once this one has nothing queued and none of its windows runs (this one aside)
    login_view_.box_launching = box_launcher_.queued() || box_clients_.running() > 0;
    // hs.BoxLaunch: while the set has windows to list (this window's launch, or others running). A cached HUD keeps
    // it while its view stands still (lua_ui.cpp hs_read_classes).
    ui::BoxLaunchView* const launch = box_view_.empty() ? nullptr : &box_launch_view_;
    if (launch != ui_host_.box_launch) core::ui_revision::bump(core::ui_revision::Source::Game);
    ui_host_.box_launch = launch;
}

std::optional<BoxSet> ClientApp::box_view_set(std::string& server_id) const {
    if (!box_launcher_.empty()) {
        server_id = box_server_id_;
        return box_launcher_.all_sets();
    }
    server_id = ui::selected_profile_id(login_view_);
    if (server_id.empty()) return std::nullopt;
    const BoxSets& all = login_view_.box.sets;
    const BoxSet* set = nullptr;
    if (screen_ == Screen::InGame) {
        // the Box Set window's (refresh_box_pick's choice): picked there, else the one holding this window's account
        if (!box_pick_set_.empty()) set = find_box_set(all, box_pick_set_);
        const std::string self = box_self_account();
        if (!set && !self.empty())
            for (const auto& s : all.sets)
                if (std::ranges::any_of(s.entries, [&](const BoxEntry& e) { return iequals(e.username, self); })) {
                    set = &s;
                    break;
                }
    }
    if (!set) set = ui::selected_box_set(login_view_);
    if (!set) return std::nullopt;
    return *set;
}

void ClientApp::update_box_display() {
    // A window that plays its own character does not hold the display: another window, a display login, can then
    // take it and show the boxes.
    if (plays_own_character()) {
        close_box_display();
        box_display_refusals_.clear();
        return;
    }
    // The set's headless boxes that run, and those of them whose status says where their stream link is.
    bool any = false;
    std::vector<BoxCopies::Box> boxes;
    std::map<std::string, std::string> refusals;
    for (const BoxViewRow& w : box_view_) {
        if (w.self || !w.box) continue;
        any = true;
        const auto st = box_launch_watch_.live(box_dir_, w.entry.username);
        if (!st) continue;
        std::string refused;
        if (auto box = BoxCopies::box_from_status(*st, build_version(), &refused)) {
            box->account = w.entry.username;
            boxes.push_back(std::move(*box));
        } else if (!refused.empty()) {
            // On its row in the launch panel (found live: a box left over from an older build was refused, and only
            // the log said so), and in the log once per box run.
            refusals[w.entry.username] = "Not shown: " + refused + ". Build both from the same source.";
            if (box_display_refused_.insert(st->epoch).second)
                log::warn("box: {}'s box is not shown: {}", w.entry.username, refused);
        }
    }
    box_display_refusals_ = std::move(refusals);
    if (!any || (box_copies_ && box_display_dir_ != box_dir_)) close_box_display();
    if (!any || box_display_failed_) return;
    if (!box_copies_) {
        // One display per server's box folder: the boxes read its port only while it holds the lock.
        std::string error;
        if (!box_display_lock_.take(display_lock_file(box_dir_), error)) {
            log::warn("box: the boxes' copies stay off: another window keeps them ({})", error);
            box_display_failed_ = true;
            return;
        }
        // The copies read the window's own connection's game files rather than load their own (GameFiles, net/game_connection.h).
        net::ConnectionOptions copy_options;
        if (conn_) copy_options.files = conn_->game_files();
        box_copies_ = BoxCopies::open(game_, std::move(copy_options), error);
        if (!box_copies_) {
            log::warn("box: the boxes' copies stay off: {}", error);
            box_display_lock_.release();
            box_display_failed_ = true;
            return;
        }
        box_display_dir_ = box_dir_;
        box_display_boxes_.clear();
        save_display_stream_later(box_display_dir_, box_copies_->port());
        log::info("box: the display's stream link is on port {}", box_copies_->port());
    }
    if (boxes != box_display_boxes_) {
        box_display_boxes_ = boxes;
        box_copies_->set_boxes(std::move(boxes));
    }
    // A box's /foreground (step 3a): shown, when this window can show one (as the window's /foreground raises it).
    if (const auto asked = box_copies_->take_attach_request()) {
        for (const auto& b : box_display_boxes_) {
            if (b.epoch != *asked) continue;
            if (const auto why = cannot_show_box()) log::info("box: {} asks to be shown, but {}", b.character, *why);
            else show_box(b.epoch);
        }
    }
}

bool ClientApp::plays_own_character() const {
    // A window that plays a character of its own would hold two games at once (docs/research/headless-boxes.md,
    // "Which window is the display"): only a display login (a window that plays none) shows a box, until step 7.
    if (conn_ && !showing_box()) return true;
    // (logging in as its set's character, before its connection: already its own)
    for (const auto& w : box_launcher_.windows())
        if (w.self && w.state != BoxWindowState::AtLogin && w.state != BoxWindowState::Exited &&
            w.state != BoxWindowState::Crashed)
            return true;
    return false;
}

std::optional<std::string> ClientApp::cannot_show_box() const {
    if (plays_own_character()) return "this window plays a character of its own (a display login shows boxes)";
    if (!box_copies_) return "no headless box of this window's set runs";
    return std::nullopt;
}

void ClientApp::show_box(const net::box::Epoch& epoch) {
    if (const auto why = cannot_show_box()) {
        log::info("box: not shown: {}", *why);
        return;
    }
    const auto it = std::ranges::find(box_display_boxes_, epoch, &BoxCopies::Box::epoch);
    if (it == box_display_boxes_.end()) return;
    window_.raise_focused(); // (as /foreground: the box asked to be in front)
    if (box_shown_ == epoch) return;
    speech_output_.stop();
    chat_speech_.clear();
    const BoxCopies::Box box = *it; // (hide_box may read the list)
    if (showing_box()) hide_box(); // the last one's connection let go of before the copy goes back
    log::info("box: showing {} (view only)", box.character);
    box_shown_ = epoch;
    box_poll_at_ = {}; // (the launch's rows say Hide at once: update_box_launch)
    core::ui_revision::bump(core::ui_revision::Source::Game);
    box_shown_character_ = box.character;
    box_shown_world_ = box.world;
    box_shown_taken_ = false;
    box_look_yaw_ = 0.0f;
    box_show_at_ = Clock::now();
    box_handed_ms_ = -1;
    box_zone_kept_ = false;
    box_frame_cost_ = {};
    // The chat settings are the box's: a chat tab's menu opens there, a chat link that asks the server goes through it.
    box_chat_layouts_ = 0;
    ui_host_.box_chat_menu = [this](int tab, bool modern, float x, float y) {
        if (!box_copies_ || !box_windows_hidden_in_) return false; // (until the box's windows come: the display's)
        if (!send_box_key({net::box::CommandKind::ChatMenu, modern ? "modern" : "",
                           {tab, static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)}}))
            refuse_box_input();
        return true;
    };
    ui_host_.box_chat_link = [this](int kind, const std::string& data) {
        if (!box_copies_) return false;
        if (!send_box_key({net::box::CommandKind::ChatLink, data, {kind, 0, 0}})) refuse_box_input();
        return true;
    };
    // The display's own windows acting on the character (a frame's click, a buff's, a gem's, their menus): run in the
    // box (app/box_ui_call.h), once its windows come. A target the map or find window picked: the box's.
    ui_host_.box_call = [this](const UiCall& call) { return send_box_call(call); };
    // The box's windows drawn here: their C++ fallbacks are not (a screen the box draws counts as presented; the
    // display's own screens are still asked of its pack).
    ui_host_.box_presents = [this](std::string_view screen) {
        return box_windows_hidden_in_ && box_windows_hidden_in_ == lua_ui_.get() && !display_screen(screen);
    };
    ui_host_.box_target = [this](std::uint32_t spawn) {
        if (!box_copies_) return false;
        if (!send_box_key({net::box::CommandKind::Target, {}, {static_cast<std::int32_t>(spawn), 0, 0}}))
            refuse_box_input();
        return true;
    };
    box_copies_->attach(epoch);
    // The loading screen until the copy comes (update_box_shown), then the zone's load as after a login.
    loading_since_ = Clock::now();
    zone_loaded_ms_ = zone_in_ms_ = -1;
    loading_view_ = {"Attaching", "Showing " + box.character, 0.05f};
    screen_ = Screen::Loading;
}

void ClientApp::hide_box() {
    if (!showing_box()) return;
    end_box_drive(false); // (the detach gives the box its body back)
    log::info("box: no longer showing {}", box_shown_character_);
    log_box_frame_cost();
    if (box_shown_taken_) {
        // As back_to_login lets go of a connection, but nothing of the box's character is written: its files are the
        // box's (the chat history; the hot buttons are read only while a box is shown). The zone stays loaded: the
        // next box shown is most likely in it (reuse_zone_for_box).
        if (ui_api_) ui_api_->save_layout(); // (nothing of the box's: its character's UI.ini is read only here)
        game_view_.chat.lines.clear();
        box_local_chat_.clear();
        ++game_view_.chat.revision;
        core::ui_revision::bump(core::ui_revision::Source::Chat);
        let_go_of_box_connection(); // (before the copy goes back to the worker: BoxCopies::attach)
        leave_character();
        if (actions_ui_) actions_ui_->set_read_only(false);
        core::file_writer().set_read_only_folder({}); // (its character's folder: what it wrote is in the box's files)
        player_ready_ = false;
        window_.set_mouse_captured(false);
        files_profile_.clear();
        char_view_.server_name.clear();
    }
    box_shown_.reset();
    box_shown_taken_ = false;
    if (box_copies_) (void)box_copies_->send_ui_input(box_input_.release()); // (before the detach below)
    else (void)box_input_.release();
    ui_.set_box_input(false, false);
    ui_host_.box_chat_menu = nullptr;
    ui_host_.box_chat_link = nullptr;
    ui_host_.box_call = nullptr;
    ui_host_.box_cursor.reset();
    ui_host_.box_target = nullptr;
    ui_host_.box_presents = nullptr;
    box_options_feed_.reset(); // (the next box shown asks for its own)
    box_remote_draw_.clear();
    show_own_box_windows();
    box_ui_key_.reset();
    box_poll_at_ = {}; // (the launch's rows say Show at once)
    core::ui_revision::bump(core::ui_revision::Source::Game);
    if (box_copies_) box_copies_->attach(std::nullopt);
    screen_ = Screen::Login;
}

void ClientApp::update_box_shown() {
    box_remote_draw_.reap(); // (every frame: a hidden box's textures go once the renderer has destroyed them)
    if (!box_copies_) return;
    const auto t0 = Clock::now();
    const auto u = box_copies_->update(t0);
    if (!showing_box()) return;
    update_box_windows(t0);
    // Step 3e: the stream applied on the frame (or an idle frame's lock and check).
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    box_frame_cost_.add(ms, u.messages);
    core::frame_sections::add("box stream applied", static_cast<float>(ms));
    if (u.box_gone) {
        log::info("box: {}'s box is gone", box_shown_character_);
        hide_box();
        return;
    }
    if (!u.handed_over && !u.rebuilt) return;
    auto shown = box_copies_->shown();
    if (!shown) return;
    if (box_shown_taken_) {
        // A resync built the copy again: another connection, entered again (its zone kept, when it is the same).
        let_go_of_box_connection();
        player_ready_ = false;
    }
    conn_ = std::move(shown);
    ui_host_.conn = conn_.get();
    if (!box_shown_taken_ && box_handed_ms_ < 0)
        box_handed_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - box_show_at_).count();
    box_shown_taken_ = true;
    if (actions_ui_) actions_ui_->set_read_only(true); // (the character's hot buttons are its box's to write)
    // Every file of the character's is the box's (its hailstone.ini, UI.ini, hot buttons, chat.ini, its UI pack's and
    // ImGui's settings ...): this window reads them and writes none, whatever writes, while it shows the box. Its
    // copies wrote over the box's saves (a window closed in the box was open again at its next login).
    if (!box_server_id_.empty() && !box_shown_world_.empty() && !box_shown_character_.empty())
        core::file_writer().set_read_only_folder(
            character_files(box_server_id_, box_shown_world_, box_shown_character_).dir);
    // The character's folder is found as for a login: the set's server's profile, the box's world.
    files_profile_ = box_server_id_;
    char_view_.server_name = box_shown_world_;
    asset_rules_serial_ = 0;
    pre_game_failed_ = false;
    apply_connection_settings();
    // The display's own commands typed while the box is shown (submit_box_line) reach the window as at a login.
    conn_->set_client_commands([this](std::string_view h, const std::string& args) { return client_command(h, args); });
    // From here the usual path: update_connection sees the zone to load (BoxCopy::set_drawn armed it), loads it on the
    // loading screen and enters it.
}

net::box::UiSetup ClientApp::box_ui_setup() const {
    net::box::UiSetup u;
    u.pack_id = ui_name_;
    if (const ui::UiPack* pack = ui::find_ui_pack_exact(ui_packs_, ui_name_)) {
        u.pack_dir = generic_path_utf8(pack->dir);
        for (const auto& d : pack->base_dirs) u.base_dirs.push_back(generic_path_utf8(d));
        u.base_ids = pack->base_ids;
        u.game_art = pack->game_art;
        u.trusted = ui::trusted_ui_pack(*pack);
        const auto data = ui_data_roots(pack);
        u.data_root = generic_path_utf8(data.root);
    }
    u.settings_file = generic_path_utf8(platform::ui_settings_file(ui_name_));
    const ui::UiFontSetup f = ui_.font_setup();
    u.font_size = f.font_size;
    u.scale = f.scale;
    u.font_path = generic_path_utf8(f.font_path);
    u.face = generic_path_utf8(f.face);
    u.face_bold = generic_path_utf8(f.face_bold);
    u.bundled_fonts_dir = generic_path_utf8(f.bundled_fonts_dir);
    for (const auto& c : f.chat_faces)
        u.chat_faces.push_back({c.family, generic_path_utf8(c.regular), generic_path_utf8(c.bold)});
    u.plate_face = generic_path_utf8(f.plate_face);
    u.plate_face_bold = generic_path_utf8(f.plate_face_bold);
    u.plate_size = f.plate_size;
    u.plate_bold = f.plate_bold;
    u.min_text_points = f.min_text_points;
    u.text_scale = f.text_scale;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    u.width = size.x;
    u.height = size.y;
    return u;
}

void ClientApp::update_box_windows(Clock::time_point now) {
    if (!box_shown_taken_) return;
    // The display's UI, told again when the pack, the fonts or the screen changed (the box draws for it).
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    BoxUiKey ui_key{ui_name_, ui::ui_font_revision(), size.x, size.y};
    // (Only the pack whose window names app/box_windows.h lists: with another, the display's own windows stay.)
    if (box_ui_key_ != ui_key && ui_name_ == kBoxWindowsPack) {
        box_ui_key_ = std::move(ui_key);
        box_copies_->set_ui_setup(box_ui_setup());
    }
    const BoxRemoteUi* remote = box_copies_->remote_ui();
    if (remote && box_remote_draw_.sync(*remote)) core::ui_revision::request_refresh_by(now); // (a texture: repaint)
    // The box's chat layout: its tabs and routing are the display's chat windows' while it is shown (the box owns the
    // chat settings; what the display changes meanwhile is not saved, and the box's next layout replaces it).
    if (const BoxCopy* copy = box_copies_->attached(); copy && ui_api_ && copy->chat_layouts() != box_chat_layouts_) {
        box_chat_layouts_ = copy->chat_layouts();
        if (!copy->chat_layout().empty()) ui_api_->take_chat_layout(copy->chat_layout());
    }
    // The display's mouse and keys over the box's windows go to the box (app/box_remote_input.h), taken from its ImGui
    // input before the HUD decides on a repaint or the game reads them. Mouse look, a modal of the display's own or
    // the UI hidden keep them all the display's.
    const ui::RemoteFrame* frame = remote && remote->last() ? &*remote->last() : nullptr;
    // What the box's cursor holds of its own (a hot button, a book spell): drawn here, at this mouse.
    ui_host_.box_cursor = frame ? frame->cursor : std::nullopt;
    const bool display_holds = !ui_.visible() || mouse_look_.active || ImGui::GetTopMostPopupModal() != nullptr;
    const auto input = box_input_.route(frame, display_holds);
    if (!input.empty()) (void)box_copies_->send_ui_input(input);
    if (box_input_.mouse() && std::ranges::any_of(input, [](const net::box::UiInputEvent& e) {
            return e.type == net::box::UiInputType::MouseButton && e.down;
        }))
        box_click_at_ = now;
    ui_.set_box_input(box_input_.mouse(), box_input_.keyboard());
    if (box_input_.keyboard()) window_.set_text_input(true); // (SDL's characters for a box's field; off at a repaint)
    // While the box's windows come, the display's own of the same names are hidden (app/box_windows.h), and the
    // character's UI settings are the box's: taken from it, and what the display's own windows set of them (a HUD
    // window moved) sent to it, never saved here.
    if (remote && remote->last() && lua_ui_) {
        if (box_windows_hidden_in_ != lua_ui_.get()) {
            lua_ui_->set_window_filter([](std::string_view name, std::string_view tag) { return !box_window(name, tag); });
            lua_ui_->feed_character_settings([this](std::string_view key, std::string_view value) {
                (void)send_box_call({"SetSetting", {{UiCallArg::Kind::String, 0.0, std::string(key)},
                                                    {UiCallArg::Kind::String, 0.0, std::string(value)}}});
            });
            box_windows_hidden_in_ = lua_ui_.get();
        }
        if (BoxCopy* copy = box_copies_->attached()) {
            auto settings = copy->take_ui_settings();
            if (settings.whole || !settings.entries.empty())
                lua_ui_->take_character_settings(settings.entries, settings.whole);
            for (const auto& request : copy->take_display_requests()) run_display_request(request);
            // The options its windows watch, each when it changes (app/box_options.h); the choices every 2 s.
            const Clock::time_point at = Clock::now();
            const bool with_choices = at - box_option_choices_at_ >= std::chrono::seconds(2);
            if (with_choices) box_option_choices_at_ = at;
            auto changes = box_options_feed_.changes([this](std::string_view o) { return option_value(o); },
                                                     [this](std::string_view o) { return option_choices(o); },
                                                     with_choices);
            if (!changes.empty()) (void)box_copies_->send_display_options(changes);
        }
    } else {
        show_own_box_windows();
    }
}

void ClientApp::run_display_request(const net::box::DisplayRequest& request) {
    // What the box's windows asked of this display (its few windows: app/box_windows.h). Only what is the display's:
    // a key the display runs itself (never a character's, which the box runs), one of its windows shown.
    using K = net::box::DisplayRequestKind;
    switch (request.kind) {
    case K::Key:
        if (box_view_command(request.value) && !box_window_key(request.value)) {
            key_command({request.value, true});
            core::ui_revision::bump(core::ui_revision::Source::Ui);
        } else {
            log::info("box: the box asked for key {}, not the display's: dropped", request.value);
        }
        return;
    case K::SetOption:
        // One of the machine's options (the box's Options window): applied and saved here, as the window's own.
        // The character's are the box's (app/box_options.h): never set on this copy.
        if (request.text.starts_with("speech_")) return; // only the local player's UI may enable chat speech
        if (character_option(conn_.get(), request.text)) {
            log::info("box: the box asked to set {}, the character's: dropped", request.text);
            return;
        }
        set_option_value(request.text, request.value);
        core::ui_revision::bump(core::ui_revision::Source::Ui);
        return;
    case K::WatchOption: {
        // The options the box's windows read in a frame, a line each (BoxDisplayOptions::ask).
        std::string_view rest = request.text;
        std::size_t refused = 0;
        while (!rest.empty()) {
            const std::size_t end = rest.find('\n');
            const std::string_view name = rest.substr(0, end);
            if (!name.empty() && !name.starts_with("speech_") && !box_options_feed_.watch(name, request.value == 1))
                ++refused;
            if (end == std::string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
        if (refused)
            log::info("box: the box watches more than {} options: {} left out", DisplayOptionsFeed::kMaxWatched,
                      refused);
        return;
    }
    case K::SoundTest:
        (void)play_sound_test(request.text);
        return;
    case K::ChatFaces: {
        std::vector<std::string> families;
        std::string_view rest = request.text;
        while (!rest.empty()) {
            const std::size_t end = rest.find('\n');
            if (end != 0) families.emplace_back(rest.substr(0, end));
            if (end == std::string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
        if (ui_host_.chat_font_faces) ui_host_.chat_font_faces(families);
        return;
    }
    case K::RunLine:
        // A line of the display's own the box sent back (every line runs there first: submit_box_line).
        if (!conn_ || box_line_home(request.text, conn_->player_is_gm(), &conn_->strings()) != BoxLineHome::Display) {
            log::info("box: the box asked to run a line that is not the display's: dropped");
            return;
        }
        run_display_line(request.text);
        return;
    case K::ClientCommand: {
        // One of the display's client commands the box's connection met (a script's /viewport, /camera ...).
        const std::size_t cut = request.text.find('\n');
        const std::string handler = request.text.substr(0, cut);
        if (!conn_ || cut == std::string::npos || !display_client_handler(handler)) {
            log::info("box: the box asked to run a command that is not the display's: dropped");
            return;
        }
        (void)client_command(handler, request.text.substr(cut + 1));
        while (auto line = conn_->poll_chat()) box_local_chat_.push_back(std::move(*line));
        return;
    }
    case K::SetPackSetting: {
        // A box window's pack-wide setting: this display's pack file keeps it (the same pack's: app/box_windows.h).
        const std::size_t cut = request.text.find('\n');
        if (cut == std::string::npos || !lua_ui_ ||
            !lua_ui_->set_shared_setting(std::string_view(request.text).substr(0, cut),
                                         std::string_view(request.text).substr(cut + 1)))
            log::info("box: the box's pack-wide setting not kept here (a character's, or not storable)");
        return;
    }
    case K::ShowWindow: break;
    }
    if (!display_screen(request.text)) {
        log::info("box: the box asked to show {}, not one of the display's windows: dropped", request.text);
        return;
    }
    if (request.text == "BugReportWindow") {
        if (conn_) conn_->set_bug_report_open(true);
    } else if (request.text == "ObjectPreviewWnd") {
        // The box asked the server for an item's preview: the window open on the copy, cleared of the last item (its
        // request goes nowhere); the server's reply, forwarded, fills it.
        if (conn_) conn_->preview_item(nullptr);
    } else if (ui_api_) {
        ui_api_->show(request.text, true);
    }
    core::ui_revision::bump(core::ui_revision::Source::Ui);
}

bool ClientApp::send_box_call(const UiCall& call) {
    if (!box_copies_ || !box_windows_hidden_in_ || !box_forwarded_call(call.name, call.args)) return false;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const auto coordinate = [](float v) { return std::isfinite(v) ? static_cast<std::int32_t>(v) : -1; };
    if (!send_box_key({net::box::CommandKind::UiCall, encode_ui_call(call), {coordinate(mouse.x), coordinate(mouse.y), 0}}))
        refuse_box_input();
    return true;
}

void ClientApp::show_own_box_windows() {
    if (!box_windows_hidden_in_) return;
    if (lua_ui_ && lua_ui_.get() == box_windows_hidden_in_) {
        lua_ui_->set_window_filter({});
        lua_ui_->feed_character_settings(nullptr); // (the character's file read again)
    }
    box_windows_hidden_in_ = nullptr;
}

void ClientApp::draw_box_windows() {
    if (!showing_box() || !box_copies_) return;
    if (const BoxRemoteUi* remote = box_copies_->remote_ui()) {
        box_remote_draw_.draw(*ui_.world_draw_list(), *remote, ui_textures_.get());
        // (its menus, popups and tooltips over the display's own windows: a chat tab's menu over the chat window)
        box_remote_draw_.draw(*ui_.foreground_draw_list(), *remote, ui_textures_.get(), true);
    }
}

void ClientApp::let_go_of_box_connection() {
    if (stats_ui_) stats_ui_->forget();
    ui_host_.character = nullptr;
    retire_world_geometry();
    if (zone_settling()) log::info("zone-in: the loading screen's wait cancelled (the box's connection let go)");
    zone_settle_.cancel();
    if (conn_) {
        // What load_zone, enter_zone and update_player give a window's connection (a box's gets only the first two,
        // the rest cleared all the same): nothing of this window's may run on the worker's thread.
        conn_->set_door_particles(nullptr);
        conn_->set_door_riders(nullptr);
        conn_->set_mount_queries(nullptr);
        conn_->set_character_ini({}, {});
        conn_->set_line_of_sight({});
        conn_->set_shadow_step_world({});
        conn_->set_teleport_handler({});
        conn_->set_app_commands({});
        conn_->set_path_floor({});
        conn_->set_trader_stall_probe({});
        conn_->set_client_commands({});
    }
    conn_.reset();
    ui_host_.conn = nullptr;
    // What the window keeps per spawn of the connection (unload_zone's own, but the zone stays): another box's
    // spawns may take the same ids.
    vehicles_.clear();
    vehicles_spare_.clear();
    vehicle_models_.clear();
    npc_bodies_.clear();
    cancel_iso_clicks();
    missiles_.clear();
    missile_particle_cues_.clear();
    if (spell_particles_) spell_particles_->clear();
    if (spell_bolts_) spell_bolts_->clear();
    if (actor_emitters_) actor_emitters_->clear();
    if (actor_glows_) actor_glows_->clear();
    if (audio_) audio_->set_zone(""); // (its sounds stop with it, as on a zone's unload)
}

void ClientApp::reuse_zone_for_box() {
    log::info("box: zone {} kept from the last box shown, not loaded again", loaded_zone_name_);
    box_zone_kept_ = true;
    if (audio_) {
        audio_->set_zone(loaded_zone_name_);
        sound_events_->reset();
    }
    // load_zone's for a connection: its doors' particles, its spawns on this zone's floor, the world scene it answers
    // for.
    conn_->set_door_particles(&door_particles_);
    conn_->reground();
    if (loading_since_)
        zone_loaded_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - *loading_since_).count();
    if (zone_ && collision_ && loaded_zone_name_ == conn_->world().zone_short_name)
        world_scene_ = {conn_.get(), world_epoch_, conn_->zone_id(), conn_->zone_instance(), loaded_zone_name_};
}

void ClientApp::log_box_shown_time(std::int64_t total_ms) {
    // Step 3e: Show to the loading screen gone (the world drawn whole), the copy's part and the zone's.
    log::info("box: {} drawn {} ms after Show (copy handed over at {} ms, zone {} {} at {} ms, zone-in done at {} ms)",
              box_shown_character_, total_ms, box_handed_ms_, loaded_zone_name_,
              box_zone_kept_ ? "kept" : "loaded", zone_loaded_ms_, zone_in_ms_);
}

void ClientApp::log_box_frame_cost() {
    const BoxFrameCost& c = box_frame_cost_;
    if (c.frames + c.idle == 0) return;
    log::info("box: {}'s stream applied on the frame: {} messages in {} frames (and {} idle), {:.3f} ms a frame "
              "applying, {:.3f} ms at most",
              box_shown_character_, c.messages, c.frames, c.idle, c.busy_average_ms(), c.max_ms);
}

bool ClientApp::box_management(std::string_view account, net::box::Command command) {
    if (!box_copies_) return false;
    const auto b = std::ranges::find(box_display_boxes_, account, &BoxCopies::Box::account);
    if (b == box_display_boxes_.end()) return false;
    return box_copies_->send_management(b->epoch, std::move(command));
}

void ClientApp::begin_box_drive(bool by_player) {
    if (box_drive_ || !conn_ || !box_copies_) return;
    const game::Spawn* me = conn_->world().player();
    if (!me) return;
    // From the box's place and heading, at rest; the camera turns back behind the body (its look offset is the
    // body's turn now). Only the player's own take ends the box's movers: taken by default, a mover the box started
    // meanwhile (its own state not here yet) is left to take the body back.
    box_drive_ = true;
    box_drive_announce_ = by_player;
    box_motion_sent_.reset();
    box_resets_seen_ = conn_->box_body_resets();
    conn_->set_display_moves(true);
    floor_offset_ = me->heights.avatar_height;
    feet_ = me->position - glm::vec3(0.0f, 0.0f, floor_offset_);
    yaw_ = game::heading_to_yaw(me->heading);
    box_look_yaw_ = 0.0f;
    movement_.reset(feet_, yaw_);
    step_move_ = glm::vec3(0.0f);
    step_turn_ = step_pitch_ = 0.0f;
    log::info("box: this window moves {}'s body", box_shown_character_);
}

void ClientApp::end_box_drive(bool tell_box) {
    if (!box_drive_) return;
    box_drive_ = false;
    if (conn_) {
        conn_->set_display_moves(false);
        (void)conn_->take_motion_events(); // (nothing more of this window's steps goes to the box)
    }
    box_look_yaw_ = 0.0f;
    if (tell_box && box_copies_) {
        net::box::Motion m;
        m.drives = false;
        const glm::vec3 c = feet_ + glm::vec3(0.0f, 0.0f, floor_offset_);
        m.x = c.x;
        m.y = c.y;
        m.z = c.z;
        m.heading = game::yaw_to_heading(yaw_);
        m.body_resets = box_resets_seen_;
        (void)box_copies_->send_motion(m);
    }
    log::info("box: {}'s body is its box's again", box_shown_character_);
}

void ClientApp::send_box_motion(bool player_moved) {
    if (!box_drive_ || !conn_ || !box_copies_) return;
    net::box::Motion m;
    m.player_moved = player_moved || std::exchange(box_drive_announce_, false);
    const glm::vec3 c = feet_ + glm::vec3(0.0f, 0.0f, floor_offset_);
    m.x = c.x;
    m.y = c.y;
    m.z = c.z;
    m.heading = game::yaw_to_heading(yaw_);
    m.velocity_x = last_velocity_.x;
    m.velocity_y = last_velocity_.y;
    m.velocity_z = last_velocity_.z;
    m.moving = box_drive_frame_.moving;
    m.speed_run = last_speed_run_;
    m.speed_heading = box_drive_frame_.speed_heading;
    m.body_wet = player_step_.body_wet;
    m.head_wet = player_step_.head_wet;
    m.feet_wet = box_drive_frame_.feet_wet;
    m.fly_mode = box_drive_frame_.fly_mode;
    m.colliding_type = box_drive_frame_.colliding_type;
    m.standing_on = movement_.standing_on();
    m.touching_switch = movement_.touching_switch();
    m.air_supply = movement_.air_supply();
    m.body_resets = box_resets_seen_; // (the box drops a motion sent before a take-back this window has not seen)
    m.events = conn_->take_motion_events();
    // Sent when something changed (the user's rule: an unchanged place is not sent again), or to keep the hold.
    const auto now = Clock::now();
    net::box::Motion bare = m;
    bare.events.clear();
    bare.player_moved = false;
    const bool changed = !box_motion_sent_ || *box_motion_sent_ != bare || !m.events.empty() || m.player_moved;
    if (changed || now - box_motion_sent_at_ >= kBoxDriveKeepAlive) {
        if (!box_copies_->send_motion(m)) {
            end_box_drive(false); // (no box attached any more)
            return;
        }
        box_motion_sent_ = std::move(bare);
        box_motion_sent_at_ = now;
    }
    // (kept at rest too: the display moves the body until the box takes it, display_moves_body)
}

bool ClientApp::send_box_key(net::box::Command command) {
    // (false before the copy is here: the key is refused, as one not sent yet)
    return showing_box() && box_copies_ && box_copies_->send_command(std::move(command));
}

bool ClientApp::send_box_hot_button(int bar, int button) {
    // While the display draws the box's windows its hot bars are the box's: the box presses its own page's button.
    if (box_windows_hidden_in_) return send_box_key({net::box::CommandKind::HotButton, {}, {bar, -1, button}});
    // Else the display's page of that bar: the button the player sees is the one pressed (the box's pages are its own).
    // The button as this window shows it goes with the press: one made here (dragged from a gem, the Actions window,
    // the AA window) is not in the box's store yet, which keeps it before pressing (this window writes no file of the
    // box's character: set_read_only).
    const int page = actions_ui_ ? actions_ui_->hot_bar_page(bar) : -1;
    if (page < 0) return false;
    const auto spec = actions_ui_->hot_button_spec(bar, page, button);
    if (!spec) return false;
    return send_box_key({net::box::CommandKind::HotButton, *spec, {bar, page, button}});
}

void ClientApp::box_world_click() {
    // A left click in the world while a box is shown (4e): picked here, from this window's view, as update_combat_input
    // picks; the box acts on it (WorldClick: a spawn targeted or given the cursor's item, a door used, a ground object
    // picked up, the ground's drop asked first in the box's own confirmation). What the window would do with the
    // cursor's item (app/world_click.h) is decided here from the copy, and again in the box from its own. A ladder is
    // climbed here: this window moves the body (display_moves_body), as the window's click_world climbs it. Placed
    // items are not sent yet (docs/todo.md).
    box_world_right_click();
    const auto at = std::exchange(left_click_, std::nullopt);
    if (!at || !conn_ || !box_copies_) return;
    PickTarget hit = pick_at(at->x, at->y, game::kClickRequired, game::kClickSkip, "left click");
    const net::Item* held = conn_->inventory().cursor();
    const bool held_key = held && game::cursor_item_is_switch_key(held->item_type);
    // The ladder under the click (the zone's own, a scene's, a ground object's), as click_world finds it; with an
    // item on the cursor it is not climbed (a key's click is its own, another item goes to the ground).
    std::optional<game::mechanics::LadderSwitch> ladder;
    if (!held) {
        if (hit.kind == PickTarget::Kind::Ladder && hit.id < zone_ladders_.size()) ladder = zone_ladders_[hit.id].ladder;
        else if (hit.kind == PickTarget::Kind::SceneLadder && world_objects_) ladder = world_objects_->scene_ladder(hit.id);
        else if (hit.kind == PickTarget::Kind::Object && world_objects_) ladder = world_objects_->ladder(*conn_, hit.id);
    }
    if (ladder) {
        begin_box_drive(true); // (the player's own act: it ends the box's movers, as a window's click would)
        if (box_drive_) climb_ladder(*ladder);
        return;
    }
    std::array<std::int32_t, 3> values{};
    std::string text;
    if (hit.kind == PickTarget::Kind::Spawn) {
        // A mount race with a rider gives the rider (LMouseUp @0x53875b), as the window's click.
        const auto& spawns = conn_->world().spawns;
        if (auto m = spawns.find(hit.id); m != spawns.end() && game::is_mount_race(m->second.race) &&
                                          m->second.rider_id != 0 && spawns.contains(m->second.rider_id))
            hit.id = m->second.rider_id;
        values = {net::box::kWorldClickSpawn, static_cast<std::int32_t>(hit.id), 0};
    } else if (hit.kind == PickTarget::Kind::Door && (!held || held_key)) {
        values = {net::box::kWorldClickDoor, static_cast<std::int32_t>(hit.id), 1};
        text = world_click_point_text(hit.point);
    } else if (hit.kind == PickTarget::Kind::Object && !held) {
        values = {net::box::kWorldClickObject, static_cast<std::int32_t>(hit.id), 0};
    } else if (held && held_key) {
        return; // (a key or lockpick: the click is its own, never a drop)
    } else if (held && hit.kind != PickTarget::Kind::Spawn && hit.kind != PickTarget::Kind::Placed) {
        values = {net::box::kWorldClickGround, 0, 0}; // (the ground, a door, an object or a ladder: as click_world)
    } else {
        if (hit.kind == PickTarget::Kind::Placed) log::debug("box: a world click on a placed item is not sent yet");
        return;
    }
    if (!send_box_key({net::box::CommandKind::WorldClick, std::move(text), values})) refuse_box_input();
}

void ClientApp::box_world_right_click() {
    // A right click in the world while a box is shown (update_item_input's, CEverQuest::RMouseUp): the spawn picked
    // here, from this window's view; the box does the window's right click on it (a merchant, banker or trainer
    // opened, a corpse looted, a consider, Hailstone's player menu), with this window's mouse options. Not sent yet:
    // placed items and a real estate NPC's item menu (docs/todo.md), click to move's walk there first.
    if (!std::exchange(right_click_, false) || !conn_ || !box_copies_) return;
    const PickTarget picked =
        pick_at(right_down_pos_.x, right_down_pos_.y, game::kClickRequired, game::kClickSkip, "right click");
    if (picked.kind != PickTarget::Kind::Spawn) {
        if (picked.kind == PickTarget::Kind::Placed) log::debug("box: a right click on a placed item is not sent yet");
        return;
    }
    const std::int32_t options = (right_click_consider_ ? net::box::kRightClickConsiderNpc : 0) |
                                 (right_click_corpse_consider_ ? net::box::kRightClickConsiderCorpse : 0) |
                                 (player_menu_ ? net::box::kRightClickPlayerMenu : 0);
    const std::string where = std::format("{} {}", static_cast<int>(right_down_pos_.x), static_cast<int>(right_down_pos_.y));
    if (!send_box_key({net::box::CommandKind::WorldClick, where,
                       {net::box::kWorldClickSpawnRight, static_cast<std::int32_t>(picked.id), options}}))
        refuse_box_input();
}

void ClientApp::submit_box_line(const std::string& line) {
    // Every line to the box, which runs it, or asks this display to run one of its own (run_display_line).
    if (!conn_ || !box_copies_) return refuse_box_input(); // (the copy not here yet)
    if (!box_copies_->send_command({net::box::CommandKind::Line, line})) refuse_box_input();
}

void ClientApp::run_display_line(const std::string& line) {
    // The window's hooks first (its /debug_ commands, /perf, /screenshot ...), then the table's, which reach
    // client_command (set on the shown copy by update_box_shown). Run on the frame's thread, between stream
    // applications, so what the copy says now is the command's.
    std::string l = line;
    if (!automation_ || !automation_->hooks().command(l)) conn_->send_command(l);
    while (auto c = conn_->poll_chat()) box_local_chat_.push_back(std::move(*c));
}

void ClientApp::refuse_box_input() {
    const auto now = Clock::now();
    if (now - box_refused_said_ < std::chrono::seconds(1)) return;
    box_refused_said_ = now;
    game_view_.chat.add(ui::ChatChannel::System, "This character is played by its box.");
}

void ClientApp::close_box_display() {
    box_display_failed_ = false;
    if (!box_copies_) return;
    hide_box(); // (its connection let go of, before the copies go)
    if (!conn_ && zone_) unload_zone(); // (the zone kept for the next box shown: no box any more)
    drop_login_scene(); // gate gone after the outside unload
    box_copies_.reset();
    remove_display_stream_later(box_display_dir_);
    box_display_lock_.release();
    box_display_boxes_.clear();
    box_display_dir_.clear();
    box_display_refused_.clear();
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
        const auto as_box = box_pick_headless_.find(pick_key(set->name, e.username));
        r.headless = !r.self && (as_box != box_pick_headless_.end() ? as_box->second : e.headless);
        if (!r.self)
            if (auto st = box_pick_watch_.live(dir, e.username)) {
                r.online = true;
                r.headless = st->stream_port != 0; // (only a headless box writes one)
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
    case A::ToggleBox:
        if (row) {
            const ui::BoxPickRow& r = v.rows[static_cast<std::size_t>(index)];
            if (!r.self && !r.online) box_pick_headless_[pick_key(set->name, r.username)] = !r.headless;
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
    // Characters of any set join the launch. Only one server's can run from a window at a time (box_dir_, where their
    // status is); an ended launch of another set makes way.
    if (!box_launcher_.empty() && (box_server_id_ != id || !box_launcher_.has_set(found->name)) &&
        !box_launcher_.queued() && box_clients_.running() == 0) {
        box_launcher_.clear();
        box_launch_view_ = {};
    }
    if (!box_launcher_.empty() && box_server_id_ != id) {
        v.status = {"Characters on another server still run from this window: close their windows first.", true};
        return;
    }
    BoxSet set = *found;
    for (const std::size_t k : entries) set.entries[k].headless = v.rows[k].headless; // (this launch only)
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
    // `index`: a row of the view (box_view_, as box_launch_view_.rows): a window of this window's launch, or one running
    // that another window started. Starting, skipping and relaunching are the launch's; the rest reach any running one
    // by its account (the stream link's management commands, else its command file).
    const bool row = index >= 0 && index < static_cast<int>(box_view_.size());
    const BoxViewRow* const w = row ? &box_view_[static_cast<std::size_t>(index)] : nullptr;
    const auto quit = [this](const BoxViewRow& r) {
        if (!box_management(r.entry.username, {net::box::CommandKind::Quit, {}}))
            send_box_command_later(box_dir_, r.entry.username, "quit");
        if (r.launch) box_launcher_.note_quit(*r.launch);
    };
    switch (action) {
    case A::Focus:
        if (!w) break;
        if (w->entry.headless) {
            // A headless box has no window to bring to the front: this window attaches to it (step 3d), when it is in
            // the world (at character select there is nothing to show).
            const std::string& account = w->entry.username;
            const auto b = std::ranges::find(box_display_boxes_, account, &BoxCopies::Box::account);
            if (w->state != BoxWindowState::InWorld && w->state != BoxWindowState::Camping)
                log::info("box: {}'s box is not in the world: nothing to attach to", account);
            else if (const auto refusal = box_display_refusals_.find(account); refusal != box_display_refusals_.end())
                log::info("box: {}: {}", account, refusal->second);
            else if (b == box_display_boxes_.end()) log::info("box: {}'s box has no stream link yet", account);
            else if (const auto why = cannot_show_box()) log::info("box: not shown: {}", *why);
            else show_box(b->epoch);
        } else if (w->self) window_.raise_focused();
        else if (w->running) send_box_command_later(box_dir_, w->entry.username, "focus");
        break;
    case A::Hide:
        hide_box();
        break;
    case A::Relaunch:
        if (w && w->launch) box_launcher_.relaunch(*w->launch);
        break;
    case A::Skip:
        if (w && w->launch) box_launcher_.skip(*w->launch);
        break;
    case A::Close:
        if (w && !w->self && w->running) quit(*w);
        break;
    case A::Camp:
        // At once over the link when this window reaches the box, else through its command file (as Close).
        if (w && !box_management(w->entry.username, {net::box::CommandKind::Camp, {}}))
            send_box_command_later(box_dir_, w->entry.username, "camp");
        break;
    case A::Enter:
        if (w && !w->entry.character.empty() &&
            !box_management(w->entry.username, {net::box::CommandKind::EnterCharacter, w->entry.character}))
            send_box_command_later(box_dir_, w->entry.username, "enter " + w->entry.character);
        break;
    case A::Stop:
        box_launcher_.stop();
        break;
    case A::CloseAll:
        box_launcher_.stop();
        for (const BoxViewRow& r : box_view_)
            if (!r.self && r.running) quit(r);
        break;
    case A::Clear:
        // (the launch put away; the set's windows that run stay listed)
        if (!box_launcher_.queued() && box_clients_.running() == 0) box_launcher_.clear();
        break;
    case A::None:
        break;
    }
    box_poll_at_ = {}; // (the panel shows it at once)
}

void ClientApp::hsbox_command(std::string_view args) {
    // (in the chat of what this window shows: its own character, the box shown, or the log at the login screen)
    const auto say = [this](const std::string& text) {
        if (conn_) conn_->ui_message("[hsbox] " + text);
        else log::info("hsbox: {}", text);
    };
    using K = HsboxCommand::Kind;
    using A = ui::BoxLaunchAction;
    // (queued, never run here: see hsbox_actions_)
    const auto act = [this](A action, int index) { hsbox_actions_.emplace_back(action, index); };
    const HsboxCommand c = parse_hsbox(args);
    if (c.kind == K::Usage) return say(std::string(kHsboxUsage));
    if (c.kind == K::Detach) {
        if (!showing_box()) return say("Not showing a box.");
        say("Detached from " + box_shown_character_ + ": it plays on.");
        act(A::Hide, -1);
        return;
    }
    if (box_view_.empty()) return say("No box set's windows run.");
    const std::string& set_name = box_launch_view_.set;
    if (c.kind == K::CloseAll) {
        say("Closing every other window of " + set_name + ".");
        act(A::CloseAll, -1);
        return;
    }
    const auto& ws = box_view_;
    if (c.kind == K::CampAll) {
        // The set's boxes in the world (a window of the set camps there: it takes no camp from here).
        int camped = 0;
        for (std::size_t k = 0; k < ws.size(); ++k) {
            if (!ws[k].box || ws[k].state != BoxWindowState::InWorld) continue;
            act(A::Camp, static_cast<int>(k));
            ++camped;
        }
        if (camped == 0) return say("No box of " + set_name + " is in the world.");
        return say(std::format("Camping {} box{} of {} to character select.", camped, camped == 1 ? "" : "es",
                               set_name));
    }
    const auto found = find_box_window(ws, c.name);
    if (!found) return say("No " + c.name + " in the box set " + set_name + ".");
    const BoxViewRow& w = ws[*found];
    const std::string who = !w.character.empty() ? w.character : w.entry.username;
    const int index = static_cast<int>(*found);
    const bool in_world = w.state == BoxWindowState::InWorld || w.state == BoxWindowState::Camping;
    switch (c.kind) {
    case K::Attach: {
        if (!w.entry.headless) return say(who + " plays in a window of its own: /hsbox attach shows boxes.");
        if (!w.running) return say(who + "'s box is not running.");
        if (const auto why = cannot_show_box(); why && plays_own_character())
            return say("Cannot attach: " + *why + ".");
        if (!in_world) return say(who + " is not in the world: nothing to show.");
        if (const auto refusal = box_display_refusals_.find(w.entry.username); refusal != box_display_refusals_.end())
            return say(who + ": " + refusal->second);
        const auto b = std::ranges::find(box_display_boxes_, w.entry.username, &BoxCopies::Box::account);
        if (b == box_display_boxes_.end()) return say(who + "'s box has no stream link yet: try again in a moment.");
        if (box_shown_ && *box_shown_ == b->epoch) return say("Already showing " + who + ".");
        say("Attaching to " + who + ".");
        act(A::Focus, index);
        return;
    }
    case K::Camp:
        if (!w.entry.headless) return say(who + " plays in a window of its own: camp it there.");
        if (!w.running || w.state != BoxWindowState::InWorld) return say(who + " is not in the world.");
        say("Camping " + who + " to character select.");
        act(A::Camp, index);
        return;
    case K::Close:
        if (w.self) return say(who + " is this window: /exit closes it.");
        if (!w.running) return say(who + " is not running.");
        say("Closing " + who + ".");
        act(A::Close, index);
        return;
    default:
        return;
    }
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
        s.state = conn_ && conn_->state() == net::ConnectionState::Camping ? BoxWindowState::Camping
                                                                            : BoxWindowState::InWorld;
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
            else if (*cmd == "quit") launcher_quit_ = true; // handled next frame, without waiting for a click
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
            a->password_imported = false;
            // The login fields' account takes its Save password from the fields (store_login_settings below): ticked
            // too, or storing them would drop the password just saved from the keyring again.
            if (iequals(login_view_.username, a->username)) login_view_.save_password = true;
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

void ClientApp::box_mq_pick() {
    ui::BoxSetsView& b = login_view_.box;
    const std::string typed = std::exchange(b.mq_path, {});
    if (ui::selected_profile_id(login_view_).empty()) return;
    b.mq_import = std::make_shared<ui::MqImport>();
    mq_read_ = {}; // (an earlier file's answer is not wanted any more)
    if (typed.empty()) {
        static_cast<void>(mq_dialog_.take());
        mq_dialog_.open(window_, "MacroQuest login database", "db");
        return;
    }
    b.mq_import->state = ui::MqImport::State::Reading;
    mq_read_ = core::file_writer().read([path = path_from_utf8(typed)] { return read_mq_login_db(path); });
}

void ClientApp::update_mq_import() {
    using State = ui::MqImport::State;
    // Cancelled, or another server picked, while the picker or the file was still to come: the answer is dropped.
    const auto import = login_view_.box.mq_import;
    if (auto answer = mq_dialog_.take(); answer && import && import->state == State::Picking) {
        if (answer->file) {
            import->state = State::Reading;
            mq_read_ = core::file_writer().read([path = *answer->file] { return read_mq_login_db(path); });
        } else if (!answer->error.empty()) {
            import->state = State::Failed;
            import->error = "The file picker could not open (" + answer->error + "). Type the file's path instead.";
        } else {
            login_view_.box.mq_import.reset();
        }
    }
    if (!mq_read_.valid() || mq_read_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    MqLoginRead read;
    try {
        read = mq_read_.get();
    } catch (const std::exception& e) {
        read.error = std::string("login.db could not be read: ") + e.what();
    }
    if (import && import->state == State::Reading) ui::begin_mq_import(login_view_, std::move(read));
}

void ClientApp::box_mq_import() {
    ui::BoxSetsView& b = login_view_.box;
    if (!ui::apply_mq_import(login_view_)) return; // (the import's error says why)
    const ui::StatusLine done = b.status;          // (saving the server reads its profiles again)
    if (!ui::store_login_settings(login_view_, config_)) {
        b.status = {"The imported accounts could not be saved: " + login_view_.status.text, true};
        return;
    }
    config_.save(config_path_);
    box_sets_changed();
    if (b.status.text == done.text) log::info("box: imported a MacroQuest login.db");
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
