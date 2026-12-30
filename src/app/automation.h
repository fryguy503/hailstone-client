#pragma once

// The client's plugins and MacroQuest Lua scripts together (docs/plugins.md): the hook bus the connection raises
// (plugin/hooks.h), the server's rules (plugin/policy.h) taken from the connection, MQ's TLOs and commands
// (mq/tlo.h, mq/commands.h), the script host (mq/lua_mq.h) and the compiled plugins (plugin/native_plugins.h).
//
// Folders (platform/paths.h): scripts in the server's servers/<profile>/scripts, then <data>/scripts, then
// <install>/scripts when that is another folder and exists; mq.configDir is <data>/scripts/config. Plugins in the
// server's servers/<profile>/plugins, then <data>/plugins, then <install>/plugins likewise; a
// plugin's binary sits directly in plugins/ or in its own folder plugins/<name>/, and plugins/<name>/ under the data
// folder is the plugin's own folder for its settings (the host's config_dir). The loaded plugins' copies go to
// <data>/cache/plugins. Plugins with the 'login' capability load at the world login (the last login's rules,
// provisional: plugin/policy.h), the others at the zone-in; hailstone.ini plugins.autoload lists the
// player's to load when the rules allow them ("*", the default: all allowed).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "game/ability_book.h"
#include "mq/tlo.h"
#include "plugin/consent.h"
#include "plugin/hooks.h"
#include "plugin/ability_bulk.h"
#include "plugin/policy.h"
#include "plugin/ui_icon.h"
#include "plugin/world_geometry.h"

namespace hailstone { class Config; }
namespace hailstone::net { class GameConnection; }
namespace hailstone::mq { class ScriptHost; class Registry; class MapFilters; class ChatTextFilters; struct Context; }
namespace hailstone::game { class ExtensionChain; class NameplateCanvasRegistry; struct SpellData; }
namespace hailstone::plugin { class UiBridge; class WebAccess; }
namespace hailstone::nav { class NavControl; }
namespace hailstone::core { class LoopWake; }

namespace hailstone::app {

struct AutomationEnv {
    std::filesystem::path install_dir; // the folder of the binary (platform::install_dir())
    std::filesystem::path data_dir;    // the folder Hailstone writes to (platform::data_dir())
    Config* config = nullptr;    // shared client settings, including the global map filters
    std::string autoload = "*";       // plugins.autoload
    std::string script_autoload;      // scripts.autoload: the player's scripts started when the rules allow them
    std::function<net::GameConnection*()> connection;
    std::function<std::optional<plugin::WorldPlacementScene>()> world_placement_scene;
    // The plugins' Dear ImGui context (the SDK's imgui_context). Unset: the current one, the window's (it has one
    // for the whole run). A headless box makes its own current only for its frames, so it names it here: a plugin
    // that keeps a copy of ImGui (HSMono) has it from its load on, frame or not (E3 asks ImGui for colours from its
    // own thread before any frame).
    std::function<void*()> imgui_context;
    std::function<bool()> world_placement_input_allowed;
    std::function<std::string()> server_name;
    // The actors (require('actors'), docs/plugins.md "Actors"): whether scripts reach the other clients on this
    // machine (config actors.network, "local" or "off"; false: only this client's scripts), and the login name the
    // others see as the sender's account ("" or null: none).
    bool actors_network = false;
    std::function<std::string()> account_name;
    // The owner's loop wake-up, given to the mesh (net/actor_mesh.h MeshOptions::wake); null: none (the window).
    core::LoopWake* wake = nullptr;
    std::function<std::string()> server_profile; // the saved server's id (servers/<id>/), "" for a test login
    std::function<std::string()> profile_name;   // the saved server's name as the player knows it ("" none)
    // The .cfg files' server and character layers (app/autoexec.h): servers/<profile>/ and the character's folder
    // under it, the folders the cfg/ folders are in. Empty, or null: that layer is not looked in.
    std::function<std::filesystem::path()> server_dir;
    std::function<std::filesystem::path()> character_dir;
    std::function<bool(std::string_view window)> window_open;  // a stock window shows (hs API)
    // Window.Child's reads and MQ's window methods (mq::Context::window_child, window_act); null: none.
    std::function<std::optional<mq::WindowChild>(std::string_view, std::string_view, bool)> window_child;
    std::function<bool(std::string_view, std::string_view, std::string_view)> window_act;
    // What the mouse carries (mq::Context::cursor_attachment); null: nothing.
    std::function<std::optional<mq::CursorHold>()> cursor_attachment;
    std::function<void(double degrees, bool fast)> face;       // MQ degrees, clockwise from north
    std::function<void(float camera_angle)> look;              // /look: MQ's CameraAngle (-128..128)
    std::function<bool(std::string_view command, int mode)> keypress; // /keypress (0 tap, 1 hold, 2 release)
    std::function<nav::NavControl*()> nav; // /nav, /moveto and the Navigation TLO (app/navigator.h); null: none
    // The camera's zoom limit for plugins (plugin::NativeEnv); setting it cuts the zoom to it.
    std::function<float()> max_camera_distance;
    std::function<void(float)> set_max_camera_distance;
    // The stock UI's icons for the plugins' own ImGui drawing (plugin::NativeEnv::ui_icon); null: none.
    std::function<std::optional<plugin::UiIconImage>(plugin::UiIconKind, std::int32_t)> ui_icon;
    std::function<void*(plugin::UiFontKind, std::int32_t)> ui_font; // the client's ImGui fonts (NativeEnv::ui_font)
    // mq.CreateTexture's pictures (mq::ScriptEnv::texture); null: none.
    std::function<std::optional<mq::ScriptTexture>(const std::filesystem::path&, std::string_view)> script_texture;
    // A link a script opens on the player's click (mq::ScriptEnv::open_link): the player's page; null: none.
    std::function<void(const std::string& url)> open_link;
    // The in-game browser for the scripts (mq.web) and plugins (the host table's web_*); null: none.
    plugin::WebAccess* web = nullptr;
    // The hot buttons for plugins (plugin::NativeEnv hot_button ...).
    std::function<std::optional<std::string>(int bar, int page, int button)> hot_button;
    std::function<bool(int bar, int page, int button, const std::string& spec)> set_hot_button;
    std::function<int(int bar)> hot_bar_page;
    std::function<void(int bar, int page)> set_hot_bar_page;
    // The player's abilities for Me.AbilityReady and the rest (mq::Context::ability); null: none known.
    std::function<std::optional<mq::AbilityState>(mq::AbilityKind, std::string_view)> ability;
    // Whether the game's window has the keyboard focus (EverQuest.Foreground); null: false.
    std::function<bool()> foreground;
    // Line of sight for Spawn.LineOfSight and LineOfSight[...] (mq::Context::can_see, line_of_sight); null: none.
    // The player's autoskill list with each ability's name (hailstone.autoskill_list); null: none.
    std::function<std::vector<std::pair<game::AutoskillRule, std::string>>()> autoskill_list;
    std::function<bool(mq::AbilityKind, std::string_view)> use_ability; // hailstone.use_ability; null: none
    // The Ability Book's usable entries for get_ability_data_bulk; null: none.
    std::function<std::vector<plugin::AbilityBulkRow>()> ability_bulk;
    // A spell's description filled in for the player, for get_spells_data_bulk; null: dbstr_us.txt's text unfilled.
    std::function<std::string(const game::SpellData&)> spell_description;
    std::function<std::optional<bool>(std::uint32_t spawn)> can_see;
    std::function<std::optional<bool>(const std::array<float, 3>&, const std::array<float, 3>&)> line_of_sight;
};

class Automation {
public:
    explicit Automation(AutomationEnv env);
    // The Dear ImGui context the plugins are given (the SDK's imgui_context): AutomationEnv::imgui_context, else the
    // current one.
    void* plugin_imgui_context() const;
    ~Automation();
    Automation(const Automation&) = delete;
    Automation& operator=(const Automation&) = delete;

    plugin::Hooks& hooks();
    // The plugins' server extensions as one (game/server_ext_chain.h): a connection asks it
    // (net::ConnectionOptions::plugins).
    std::shared_ptr<game::ExtensionChain> extensions();
    game::NameplateCanvasRegistry& nameplates();
    // What the plugins give the Lua UI: their windows' folders, functions, options and menu entries.
    plugin::UiBridge& plugin_ui();
    // The script host (the Lua socials run there too) and MQ's TLOs and types.
    mq::ScriptHost& scripts();
    void set_zone_autorun_file(const std::filesystem::path& file);
    const mq::Registry& registry() const;
    const mq::Context& context(); // what the TLOs read now
    mq::MapFilters& map_filters();
    const mq::MapFilters& map_filters() const;
    // MacroQuest's /filter name texts (mq/chat_text_filter.h), loaded from the shared settings.
    mq::ChatTextFilters& chat_text_filters();
    // An owner's capabilities by its tag (plugin::UiBridge::owner_tag): "plugin:<name>" a compiled plugin's while it
    // is loaded, "script:<name>" a running Lua plugin's; 0 otherwise (a bare name too). Its windows in the UI pack act
    // with them (LuaUi::caller_tag).
    std::uint32_t plugin_caps(std::string_view tag) const;
    // A browser tab's owner (plugin/web_access.h) is still there: "script:<name>" running, "plugin:<name>" loaded;
    // "" (the player) always.
    bool web_owner_alive(const std::string& owner) const;
    // The installed add-ons' capability ceilings (docs/addons.md, app/addon_install.h addon_ceilings): what runs is
    // checked again against them. Changed/extra code identities are scanned only while the server enforces rules.
    void set_addon_ceilings(std::vector<plugin::Ceiling> ceilings);
    // False with an empty problem while required native add-ons await consent or scripts start; a nonempty
    // problem identifies refusal/failure. The login's package check separately handles missing installations.
    bool required_addons_ready(std::string* problem = nullptr) const;
    // One set of commands and input handlers, even when the original Beacon plugin runs.
    void set_beacon_command(std::function<void(std::string_view)> command);
    bool legacy_beacon_active() const;
    // The player's Retry for required add-ons that failed (NativePlugins/ScriptHost::retry_required_addons): the
    // number of plugins and scripts tried again.
    std::size_t retry_required_addons();
    void refresh_managed_addons();
    // The server's compiled plugins waiting for the player's word (plugin/consent.h, docs/plugins.md "The server's
    // compiled plugins ask first"), with the server's name; nullopt none. The UI packs show it (hs.PluginConsent),
    // else imgui() does.
    std::optional<plugin::ConsentPrompt> plugin_consent() const;
    // Refresh the world's provisional rules before character entry, without pulsing add-ons. A pending native
    // LOGIN consent question must be answered before the login's world connection is left behind.
    bool login_plugins_ready();
    // true: allowed (they load now), false: refused, both remembered for these bytes; nullopt: put away for now.
    void answer_plugin_consent(std::optional<bool> allow);
    // A running script holds the Ability Book's autoskill off (hailstone.hold_autoskill); a stopped one's hold goes.
    bool autoskill_held();
    // Once a frame after the connection's update: the server's rules, OnPulse, the scripts.
    // With `display_only` (showing a headless box on the display), only map filter rules and target path update;
    // plugins and scripts stay in the box.
    void frame(bool display_only = false);
    // Inside the ImGui frame: the scripts' and plugins' windows, the server plugins' question when no UI pack window
    // stands in for it ("PluginConsent", hs.ReplaceWindow), and with `dev` the "Plugins & Lua" window.
    void imgui(bool dev);
    // An add-on draws through a callback that has not opted in to a cached HUD's skipped refreshes (a plugin's
    // OnUpdateImGui before it calls request_ui_refresh, a script's mq.imgui window, an imgui hook): every routine
    // refresh paints, as before refreshes could be skipped, so a window it opens from one call to the next is not
    // late.
    bool draws_every_refresh() const;
    // Before the connection goes: the plugins unload, the scripts stop.
    bool world_wanted() const; // NativePlugins::world_wanted
    void world_frame(HailstoneWorldFrame frame, plugin::WorldQueries queries);
    const std::vector<plugin::OwnedWorldBatch>& world_batches() const;
    const std::vector<plugin::OwnedWorldDecal>& world_decals() const;
    void world_recorded(std::size_t batch, std::uint32_t vertices);
    void world_decal_recorded(std::size_t index);
    void world_finish(bool submitted, bool presented);
    void world_unavailable();
    bool world_placement_aiming() const;
    void world_placement_update(std::optional<plugin::WorldPlacementPoint> ground, bool pressed, bool released);
    void world_placement_cancel();
    void world_placement_player_cancel(); // NativePlugins::world_placement_player_cancel
    void world_placement_player_input();
    void shutdown();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace hailstone::app
