#pragma once

// A box (docs/research/headless-boxes.md): one character played without a window, GPU or anything drawn, the record
// of source for a display client that mirrors it. It logs in by a saved account, enters the world and keeps the
// account's box status and commands (core/box_status.h) as a box window does, and steps the player's body in the
// zone's collision with the window's own rules (app/player_step.h). Plugins and scripts, and the stream to the
// display, come in later steps.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <array>
#include <optional>
#include <span>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "app/actions_ui.h"
#include "app/automation.h"
#include "app/box_console.h"
#include "app/box_console_stats.h"
#include "app/box_options.h"
#include "app/box_streamer.h"
#include "net/box_catchup.h"
#include "app/lua_ui.h"
#include "app/navigator.h"
#include "app/player_step.h"
#include "app/stats_ui.h"
#include "app/world_objects.h"
#include "assets/zone.h"
#include "core/config.h"
#include "core/shared_file_cache.h"
#include "assets/regions.h"
#include "core/box_status.h"
#include "core/character_files.h"
#include "core/loop_wake.h"
#include "app/player_commands.h"
#include "core/step_clock.h"
#include "game/collision.h"
#include "core/server_profile.h"
#include "net/game_connection.h"
#include "net/login.h"
#include "ui/dev_screens.h"
#include "ui/imgui_layer.h"
#include "ui/item_windows.h"
#include "ui/texture_names.h"

namespace hailstone { class GameDir; }
namespace hailstone::ui { class UiTextures; class RemoteFrameEncoder; }
namespace hailstone::ui::lua { class LuaUi; }
struct ImDrawData;

namespace hailstone::app {

// The display's UI as a box draws its windows for it (docs/research/headless-boxes.md "Which windows are the box's"):
// the same pack, fonts and screen. Both ends are this build on one machine, so the display's paths serve as they are.
struct BoxUi {
    std::string pack_id;                           // ui::UiPack::id
    std::filesystem::path pack_dir;                // ui::UiPack::dir
    std::vector<std::filesystem::path> base_dirs;  // ui::UiPack::base_dirs
    std::vector<std::string> base_ids;             // ui::UiPack::base_ids
    bool game_art = false;                         // ui::UiPack::game_art
    bool trusted = false;                          // ui::trusted_ui_pack: UiHost::trusted_ui
    std::filesystem::path settings_file;           // the pack's settings (platform::ui_settings_file)
    std::filesystem::path data_root;               // its presentation data (LuaUi::DataRoots::root)
    ui::UiFontSetup fonts;
    float width = 1920.0f, height = 1080.0f;       // the display's screen, in ImGui's units
    bool operator==(const BoxUi&) const = default;
};

// The box's arguments: those a box window takes (main.cpp), so BoxLauncher starts either the same way.
struct BoxOptions {
    std::string game_dir;  // --game-dir, else $EQ_GAME_DIR, else hailstone.ini's assets.path
    std::string classic_dir; // --classic-dir, else hailstone.ini's assets.classic with its assets.path
    std::string server;    // --server: a saved server's id, folder or name
    std::string account;   // --account: one of its saved accounts, the password from the system keyring
    std::string character; // --character: enter this one instead of the account's last
    std::string world;     // --world: play this world (a name or login-server id) instead of the account's
    bool no_enter = false; // --no-enter: stop at character select
    bool box_child = false; // --box-child: started by a box set (no updater; the same files either way)
    bool console = false;   // --console: open a console window for log output on Windows
    bool help = false;
    std::string error; // empty: parsed
};
BoxOptions parse_box_args(std::span<const std::string_view> args);
const char* box_usage();
// How many times a second the box's loop passes when nothing wakes it: hailstone.ini's box.fps, 144 unset, held to
// 30 (OnPulse's floor) .. 1000.
int box_fps(const Config& config);

// The player's body in a box: the zone's collision and regions (nothing to draw: the rest of the zone is let go once
// they are built), and the window's per-step rules on it (app/player_step.h) at the game clock's 60 steps a second.
class BoxBody {
public:
    // `config_path`: the settings the abilities read (the key map's UseWASDDefault and the like); empty: defaults.
    BoxBody(const GameDir& game, std::filesystem::path config_path);
    ~BoxBody();
    // Once a loop pass, after the connection's update: the zone the connection asks for is loaded, the body is
    // placed at the zone-in, the character sheet and the skill timers run, and each of `steps` moves it.
    // `origin_s`: the steady clock's seconds at the steps' 0 ms (/follow's and /nav's clock).
    void update(net::GameConnection& conn, std::span<const core::StepClock::Step> steps, double origin_s);
    // The navigator (/nav, /stick, /afollow, and /follow's mesh help) the steps steer by, given each zone's
    // collision as it loads; the box's, made before it. Null: none.
    void set_navigator(Navigator* nav, std::filesystem::path navmesh_dir) {
        nav_ = nav;
        navmesh_dir_ = std::move(navmesh_dir);
    }
    // The player's line of sight to a spawn over the zone's collision (Spawn.LineOfSight); nullopt without either.
    std::optional<bool> can_see(const net::GameConnection& conn, std::uint32_t id) const;
    Config& config() { return config_; }
    PlayerStep& step_for_automation() { return step_; } // /look tilts the body
    // /face (MQ's, a script's or a plugin's): the body turns to `heading` (0..512), told to the connection at once so
    // the own state carries it. While the display moves the body the box takes it back (body_reset), so the display
    // starts again from the new heading instead of going on with its own.
    void face(net::GameConnection& conn, float heading);
    // /keypress of a movement key command (game::mechanics::is_movement_command; a script's or a plugin's): pressed
    // (`down`) or let go on the body's own controls at the next pass, as the window's update_player takes a script's
    // keys. A tap (`tap`) is let go once the body has stepped with it down. Before the body stands in a zone, nothing.
    void movement_key(int command, bool down, bool tap);
    // A movement key held on the body's controls (forward, back, a turn or strafe, autorun), or a jump in progress.
    bool keys_held() const;
    // A new connection (after a camp to character select, say): its hooks are set again at the next zone-in.
    void reset();

    bool ready() const { return ready_; }
    const std::string& zone() const { return zone_; }
    bool collision_loaded() const { return collision_.has_value(); }
    const game::CollisionMesh* collision() const { return collision_ ? &*collision_ : nullptr; }
    // The doors and ground objects (null before a zone's files load): the window's WorldObjects without a renderer.
    const WorldObjects* objects() const { return objects_.get(); }
    const assets::Zone* objects_zone() const { return objects_zone_ ? &*objects_zone_ : nullptr; }
    const PlayerStep& step() const { return step_; }
    // The body moved in its last step (its speed or SpeedRun not zero): the loop passes at each step meanwhile.
    bool moving() const {
        return ready_ && (step_.last_velocity != glm::vec3(0.0f) || step_.last_speed_run != 0.0f);
    }
    // The character as the window's stats window builds it (null before the first in-zone pass), and the
    // abilities: the window's own classes, run here with nothing drawn.
    const game::mechanics::Character* character() const { return stats_.character(); }
    ActionsUi& actions() { return *actions_; }
    // What the abilities see from where the body stands (PlayerStep::ability_view over the zone's collision).
    AbilityView ability_view(const net::GameConnection& conn) const { return step_.ability_view(conn, collision()); }

    // Who moves the body (step 4d, docs/research/headless-boxes.md "Who moves the body"). The display, while it is
    // shown and its player moves: each display step's result (Motion) is the body's, reported to the server here,
    // and the box's own steps leave it alone. The box, when its own movers run (/nav, /stick, /moveto, /follow), the
    // server places the body (a summon, a #goto, a respawn) or a /face turns it, and when the display gives the body
    // back, detaches or goes quiet for kDisplayQuiet. The player's own keys end the box's movers, as a window's keys end its own.
    void apply_motion(net::GameConnection& conn, const net::box::Motion& m, std::chrono::steady_clock::time_point now);
    bool display_drives() const { return display_drives_; }
    // The duck key (__ExecuteCmd case 12, as the window's key_command): standing crouches, crouching stands where
    // there is room, when no jump is pending.
    void duck(net::GameConnection& conn);
    // The box's own movers are on: /nav, /stick, /moveto, /follow, or a script's held movement key (keys_held).
    bool box_moves(const net::GameConnection& conn) const;
    // How many times the box took the body back or the server placed it (OwnState::body_resets).
    std::uint32_t body_resets() const { return body_resets_; }
    // The display's hold ends (a detach): the box steps the body again from where the display left it.
    void release_display() { hand_back(); }
    bool ladder_hold() const { return ladder_hold_; }
    static constexpr std::chrono::milliseconds kDisplayQuiet{250};

private:
    void hand_back();
    bool room_to_stand() const;
    void place_by_server(net::GameConnection& conn);
    // The queued /keypress presses and releases on the body's controls (movement_key), at a pass's start.
    void apply_movement_keys(net::GameConnection& conn);
    // The player's own keys on the display end a script's held movement keys, as they end the box's other movers.
    void release_movement_keys();
    // The box takes the body: from the display (revoked) or from anyone (the server placed it).
    void body_reset();
    void load(const std::string& short_name);
    void run_step(net::GameConnection& conn, const core::StepClock::Step& st, double origin_s);

    const GameDir& game_;
    Config config_;
    std::unique_ptr<ActionsUi> actions_;
    StatsUi stats_;
    PlayerStep step_;
    BodyMountAnswers mount_answers_;
    double origin_s_ = 0.0; // the steps' clock origin (update's origin_s)
    Navigator* nav_ = nullptr;
    std::filesystem::path navmesh_dir_;
    // Boxes always share flattened collision meshes through their own SharedFileCache, independent of
    // assets.shared_memory, with per-item OS locks and a longer wait timeout.
    std::shared_ptr<SharedFileCache> colmesh_cache_;
    std::optional<game::CollisionMesh> collision_;
    assets::ZoneRegions regions_;
    // What WorldObjects reads of the zone for the door models: its object meshes, their collision hulls and its
    // archives; the terrain, placements, lights and the rest are let go once the collision is built.
    std::optional<assets::Zone> objects_zone_;
    std::unique_ptr<WorldObjects> objects_;
    // The boats' models (assets::CharacterLibrary), opened when a boat first comes within reach: a box keeps no
    // character models otherwise. Each boat's hull is taken once, from its model at rest (rest_pose_hull).
    std::shared_ptr<const assets::CharacterLibrary> boat_models_;
    bool boat_models_tried_ = false;
    std::chrono::steady_clock::time_point zone_entered_{};
    std::string zone_;
    bool ready_ = false;
    const net::GameConnection* hooked_ = nullptr; // the connection given the teleport and floor hooks
    bool display_drives_ = false;
    // The display let go (quiet, or detached) of a body on a ladder (its last motion's CollidingType 6): held there,
    // as a window left alone on a ladder, until the box's movers or the server move it or the display takes it again.
    bool ladder_hold_ = false;
    std::chrono::steady_clock::time_point last_motion_{};
    std::uint32_t body_resets_ = 0;
    // /keypress's movement keys (movement_key) for the next pass, and a tap's release for once the body has stepped.
    struct KeyEvent {
        int command = 0;
        bool down = false;
        bool tap = false;
    };
    std::vector<KeyEvent> key_events_, key_releases_;
    bool stepped_since_keys_ = true;
};

// One login of one saved account, from the login server to the world, driven by update(). Every choice is the
// window's for a box login (login_launch.h: auto_play_world, box_login_character); none is asked of anyone, so a
// missing world or character stops at server or character select with the reason in status().note.
class BoxLogin {
public:
    struct Setup {
        std::string host;
        std::uint16_t port = 5997;
        std::string username;
        std::string password; // wiped once the login has it
        std::string world;          // --world, else empty
        std::string saved_world;    // the account's
        std::string last_world;     // the server's last played (hailstone.ini), used when the account has none
        std::string character;      // box_login_character's answer: empty stays at character select
        std::filesystem::path config_path; // hailstone.ini (the abilities' settings); empty: defaults (tests)
        // The plugins and scripts (app/automation.h), as the window's: the saved server's id and name, and the
        // Hailstone folders they load from. Tests point these at a scratch folder and name the scripts to start.
        bool automation = true;
        std::string profile_id, profile_name;
        std::filesystem::path data_dir, install_dir;
        // Where the saved servers' folders are (core/character_files.h: the character's hot buttons and scripts);
        // empty: platform::servers_dir(). Tests point it at a scratch folder.
        std::filesystem::path servers_dir;
        std::optional<std::string> plugin_autoload, script_autoload; // else hailstone.ini's (plugins.autoload ...)
        std::optional<bool> actors_network;                          // else hailstone.ini's actors.network
        net::ConnectionOptions options;
        // The chat lines its console shows (app/box_console.h, box.console_chat), and where each goes (the console
        // alone, log::console_line: never the log file); unset, none (tests set one).
        BoxConsoleChat console_chat;
        std::function<void(const std::string&)> console;
        // Tests: the mock world listens on a port of its own, not the ticket's 9000.
        std::function<void(net::WorldTicket&)> adjust_ticket;
    };

    BoxLogin(const GameDir& game, Setup setup);
    ~BoxLogin();
    BoxLogin(const BoxLogin&) = delete;
    BoxLogin& operator=(const BoxLogin&) = delete;

    void start();
    void update();
    // Asked to close: in the world a /camp desktop, then done once camped out; elsewhere done at once.
    void quit();
    // A command from its launcher's command file (core/box_status.h take_box_command), for a window that does not
    // reach it over the stream link: "quit", "camp" (to character select) or "enter <character>", as the display's
    // management commands. False: not one of them.
    bool launcher_command(std::string_view command);

    // The box status the launcher reads (written by the caller when it changes).
    BoxStatus status() const;
    // Nothing more to do: quit, camped out, the link lost or the login refused. exit_code(): 0 asked or camped, 3 the
    // link lost (a box set may start it again), 1 a refused login or a choice that could not be made.
    bool done() const { return done_; }
    int exit_code() const { return exit_code_; }

    net::GameConnection* connection() { return conn_.get(); }
    const net::LoginClient* login() const { return login_.get(); }
    const BoxBody& body() const { return body_; }
    Automation* automation() { return automation_.get(); }
    Navigator* navigator() { return nav_.get(); }
    // The stock windows' state (UiApi over UiHost, nothing drawn), made with the automation; null without it.
    UiApi* ui_api() { return ui_api_.get(); }
    UiHost& ui_host() { return ui_host_; }
    // The ground drop's question up (a WorldClick on the ground with an item on the cursor): its confirmation's
    // UiHost::drop_confirm.
    bool& drop_confirm() { return drop_confirm_; }
    // The names the box's UI pictures go by (ui/texture_names.h): its UiHost's textures name them, the display loads
    // them by name.
    ui::TextureNames& texture_names() { return texture_names_; }
    // The display's UI (nullopt: none): the box's Lua UI made with its pack, over the box's UiApi, its fonts built in the
    // box's ImGui context. It draws only the box's windows (app/box_windows.h), on a frame the display asks for
    // (request_ui_frame) while it is attached; between those it runs no frame. Kept across attaches and connections;
    // made again when the setup changes. Needs the automation (the UiApi); without it nothing is made.
    void set_ui(std::optional<BoxUi> ui);
    // Syncs loaded plugins' Lua UI folders (ui/<pack>) into lua_ui_ so add-on windows draw in boxes.
    void sync_plugin_windows();
    const std::optional<BoxUi>& ui() const { return ui_setup_; }
    void request_ui_frame() { ui_frame_wanted_ = true; }
    ui::lua::LuaUi* lua_ui() { return lua_ui_.get(); }
    // The box's own ImGui context (an ImGuiContext; null before the automation starts): what its windows draw in.
    void* imgui_context() const { return imgui_; }
    const std::string& imgui_ini() const { return imgui_ini_; } // its ImGui settings file ("" none yet)
    // The last UI frame's draw data (null before one), its textures named (ui/texture_names.h) or ImGui's own
    // (TextureNames::font_id); valid until the next frame. How many frames were built.
    const ImDrawData* ui_draw_data() const;
    std::uint64_t ui_frames() const { return ui_frames_; }
    // The display's UI setup message as a BoxUi (net/box_stream.h UiSetup).
    static BoxUi box_ui(const net::box::UiSetup& setup);
    BoxBody& body() { return body_; }
    // What the box's loop waits on: notified when the login, world or zone session queues a packet, or the actors'
    // mesh a message (core/loop_wake.h).
    core::LoopWake& wake() { return wake_; }
    // Where the stream to the display goes (app/box_streamer.h): one encoded message at a time; until the display
    // watches the box, its own state alone. The stream link sets it (app/box_stream_link.h, under its epoch); tests
    // set one. No epoch: a new one. Set before start().
    void set_stream_sink(std::function<void(std::vector<std::byte>)> send,
                         std::optional<net::box::Epoch> epoch = std::nullopt);
    BoxStreamer* streamer() { return streamer_.get(); }
    // The console's status line's counts (the stream link's messages both ways, the passes: app/box_console_stats.h).
    BoxConsoleStats& console_stats() { return console_stats_; }
    // A message from the display (net/box_stream.h). A Watch sets what the stream carries (BoxStreamer::set_watch);
    // one that asks for a copy where there was none, and any Resync, is answered with the catch-up at the next pass.
    // A Resync with no watch also starts the kept copy's stream. A Command (step 4a) runs while the display is
    // attached, once (by its sequence) and in the zone it was given in: a line runs as typed in a window.
    void stream_request(std::span<const std::byte> bytes);
    // The display the stream goes to has gone or another has taken its place: the watch is none (what was gathered
    // dropped) until the display says what it wants.
    void display_changed();
    // Whether a display runs (app/box_stream_link.h follows display.stream): /foreground with none says so once.
    void set_display_present(bool present) { display_present_ = present; }
    // MQ's /foreground in a box (docs/research/headless-boxes.md "Switching with /foreground"): asks the display to
    // attach to it; with none running, says so once in the log. ${EverQuest.Foreground} reads attached().
    void request_foreground();
    bool attached() const { return streamer_ && streamer_->attached(); }
    const net::box::CatchupLog& catchup_log() const { return catchup_; }
    // The own state the stream carries, from the connection and the body.
    net::box::OwnState own_state() const;
    // The possessions it carries (net::box::Possessions), from the connection's inventory and coins.
    net::box::Possessions possessions() const;

private:
    void update_login();
    void update_connection();
    void run_display_command(const net::box::Header& h, const net::box::Command& c);
    void run_management_command(const net::box::Command& c);
    // A connection on `ticket` to character select (the login's, or the last one's after a camp to it).
    void start_connection(const net::WorldTicket& ticket);
    std::uint32_t zone_generation() const { return generation_base_ + (conn_ ? conn_->xtargets().zone : 0); }
    void finish(int code, std::string note);
    void start_automation();
    void update_ui_host();
    void set_ui_host_hooks(); // (once: what the box's windows call on the client)
    void frame_ui(); // one frame of the box's UI, in its ImGui context
    // The frame just built to the display (attached): the new texture names, ImGui's textures made, changed or let
    // go, then the frame, a change from the one the display holds (ui_have_) or whole.
    void send_ui_frame();
    void forget_display_ui(); // a display that holds none of it: everything whole at the next frame
    bool send_display_request(const net::box::DisplayRequest& request); // (to the attached display)
    // /keypress (AutomationEnv::keypress): a key command by name, tapped (0), held (1) or let go (2); false for a name
    // that is no key command. The movement keys go to the body's controls; any other acts on its press.
    bool script_keypress(std::string_view name, int mode);
    // A key command but movement, pressed by a script: as a key from the display runs it.
    void script_key_command(int command);
    bool client_command(std::string_view h, const std::string& args); // the connection's client handlers
    bool app_command(std::string_view h, const std::string& args);
    std::optional<net::box::UiCursor> cursor_attachment(); // a hot button or book spell held, for the display to draw    // the slash commands a window's app runs
    void send_chat_layout();  // the chat windows' layout to the attached display, when it changed
    void send_ui_settings();  // the character's UI settings to it: whole, then what changed
    void load_ui_layout(); // the character's window places and UI settings, once a character's files are known
    void save_ui_layout(); // the character's UI.ini (load_ui_layout's): at a camp, a new UI and the end (any exit)

    const GameDir& game_;
    Setup setup_;
    core::LoopWake wake_; // (before what notifies it: it outlives them)
    std::unique_ptr<net::LoginClient> login_;
    std::unique_ptr<net::GameConnection> conn_;
    BoxBody body_;
    core::StepClock clock_;
    // The plugins and scripts, made before the connection (it takes their hooks and server extensions), with the
    // navigator they steer through and a CPU-only ImGui context a plugin may keep from its start (nothing is drawn
    // until the display draws a box's windows, step 5).
    void* imgui_ = nullptr;
    std::unique_ptr<Navigator> nav_;
    // MacroQuest's player commands (app/player_commands.h): before automation_, so they outlive its hooks.
    std::unique_ptr<PlayerCommands> player_commands_;
    std::unique_ptr<Automation> automation_;
    // The window's UiHost and stock windows without a Lua UI or renderer (docs/todo.md "A headless client's UiHost"):
    // /notify's and the scripts' Window reads, the cursor and the Ability Book, from the connection and the body.
    // Its textures name the pictures instead of loading them (ui/texture_names.h); kept for the run, as the names are.
    ui::TextureNames texture_names_;
    std::unique_ptr<ui::UiTextures> textures_;
    // The UI host's chat: the chat code counts the box's chat windows as live through it (the Chat Window Manager
    // lists them) on a box that never draws them, and it keeps the last lines, routed to those windows, for /report
    // (chat_visible_text reads each window's last 20). Few: the lines shown are the display's (ChatLines). The box
    // saves no chat history (the window's ClientApp does).
    ui::ChatView chat_view_ = [] {
        ui::ChatView v;
        v.max_lines = 1000;
        return v;
    }();
    UiHost ui_host_; // (after chat_view_, which it points to)
    ui::ItemWindowsState item_windows_; // the item displays' items (UiHost::item_displays)
    std::unique_ptr<UiApi> ui_api_;
    std::optional<BoxUi> ui_setup_;
    BoxDisplayOptions display_options_; // the display's options its windows read (app/box_options.h)
    bool drop_confirm_ = false;          // the ground drop's question up (UiHost::drop_confirm)
    std::unique_ptr<ui::lua::LuaUi> lua_ui_; // (after ui_api_: its hs functions call it)
    std::string plugin_ui_pack_;
    std::vector<std::pair<std::string, std::filesystem::path>> plugin_ui_sources_;
    std::chrono::steady_clock::time_point plugin_ui_rescan_{};
    std::string plugin_ui_resolving_pack_;
    std::vector<std::pair<std::string, std::filesystem::path>> plugin_ui_resolving_sources_;
    std::future<std::vector<std::pair<std::string, std::filesystem::path>>> plugin_ui_resolving_;
    bool ui_frame_wanted_ = false;
    std::uint64_t ui_frames_ = 0;
    std::chrono::steady_clock::time_point last_ui_frame_{};
    std::string layout_for_; // the UI.ini the layout was loaded from
    // Dear ImGui's settings file in the box's context (its io.IniFilename points here): the character's
    // hailstone-windows.ini once known, as the window's (the plugins' and scripts' ImGui windows: E3's places).
    std::string imgui_ini_;
    void use_imgui_places();
    void right_click_spawn_from_display(std::uint32_t id, std::int32_t options, const std::string& where);
    std::unique_ptr<ui::RemoteFrameEncoder> ui_encoder_;
    std::uint64_t ui_number_ = 0; // the last frame sent's
    std::uint64_t ui_have_ = 0;   // the frame the display says it holds (UiFrameRequest::have)
    bool ui_whole_ = true;        // the next frame goes whole, with every name and texture
    bool ui_keyboard_ = false;    // the last frame's windows take the keys (net::box::UiFrame::keyboard)
    std::vector<std::string> ui_windows_up_; // the last frame's windows, sorted (their opening and closing logged)
    std::uint64_t chat_layout_sent_ = 0;     // the chat layout's revision the display holds (0: none)
    std::uint32_t preview_requests_ = 0;     // the connection's item preview requests the display was asked to show
    bool ui_settings_whole_ = true;          // the display holds none of the character's UI settings
    std::uint64_t ui_settings_revision_ = 0; // ui::settings_revision() when last looked at
    std::map<std::string, std::string, std::less<>> ui_settings_sent_; // what the display holds
    // ImGui's textures' changes in the frame just built (frame_ui), for send_ui_frame.
    struct UiTextureChange {
        int id = 0; // ImTextureData::UniqueID
        net::box::UiTextureOp op = net::box::UiTextureOp::Create;
        void* texture = nullptr; // ImTextureData (Create, Update)
        std::vector<std::array<std::uint32_t, 4>> rects; // Update: x, y, w, h
    };
    std::vector<UiTextureChange> ui_texture_changes_;
    BoxConsoleStats console_stats_;
    std::unique_ptr<BoxStreamer> streamer_;
    net::box::CatchupLog catchup_; // kept from the login, a display or not
    bool resync_pending_ = false;
    std::uint64_t last_command_ = 0; // the display's last command run (its sequence); a new display starts again
    std::uint64_t last_motion_ = 0;  // the display's last motion taken (its own count), likewise
    bool display_present_ = false;
    bool no_display_said_ = false;
    // What the possessions were last built from: built again only when one of these changes (the inventory's encoding
    // is large). The connection's address tells a new login's inventory from the last one's.
    struct PossessionsKey {
        const void* conn = nullptr;
        std::uint64_t revision = 0;
        std::array<std::uint32_t, 4> carried{}, cursor{}, bank{};
        std::uint32_t shared_platinum = 0;
        bool operator==(const PossessionsKey&) const = default;
    };
    std::optional<PossessionsKey> possessions_key_;
    PossessionsKey possessions_key() const;
    net::box::Possessions possession_coins() const; // the coins alone
    std::string world_name_;   // the world played, as the login server's list names it (${EverQuest.Server})
    bool zone_announced_ = false; // the zone-in's hot buttons and autorun file set for this zone
    bool log_named_ = false;      // the log moved to the character's file (or tried) for this connection
    // The character's files (core/character_files.h) under Setup::servers_dir; nullopt before the world names itself
    // or without a saved server.
    std::optional<CharacterFiles> character_files_now() const;
    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
    bool play_sent_ = false;
    bool enter_sent_ = false;
    // A character to enter once a camp to character select ends (EnterCharacter while in the world); otherwise a camp
    // to character select stays there.
    std::string next_character_;
    // Added to the connection's zone generation for the stream: a camp to character select makes a new connection,
    // whose generations start again, and a display's copy must see them go on rising (a lower one is dropped as old).
    std::uint32_t generation_base_ = 0;
    bool quitting_ = false;
    bool exit_pending_ = false; // quit()'s /exit taken: the connection closes at the next update
    bool done_ = false;
    int exit_code_ = 0;
    std::string note_;
    std::string character_; // what it enters, or entered
};

// The box process: options to exit code (box_main.cpp).
int run_box(const BoxOptions& options);

} // namespace hailstone::app
