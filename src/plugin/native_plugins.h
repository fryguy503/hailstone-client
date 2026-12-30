#pragma once

// Compiled plugins (sdk/hailstone_plugin.h): shared libraries in the server's plugins/ folder and the player's plugin
// directories, loaded when the server's rules allow them (plugin/policy.h): the server's own always load, the
// player's when its hailstone.cfg lets them (or it has none). Loading copies the exact bytes that were hashed to the cache
// directory and loads the copy, so the file cannot change between the check and the load. A loaded plugin's MQ
// callbacks are hooked onto the bus (plugin/hooks.h), each run with the plugin's capabilities; a callback it may not
// use is left unhooked with a note in the chat window. /plugin list | /plugin <name> [load|unload].
// A plugin with HAILSTONE_CAP_EXTEND may also be a server extension (ABI 2): its hook table (HailstoneHooks), switches and
// vitals join env.extensions as one member, asked while the plugin says it is active.
// A library from the server's plugins/ folder also needs the player's word for its bytes (plugin/consent.h): until
// then it does not load, and consent() holds the question for the UI; answer_consent() takes the answer.

#include <cstddef>
#include <cstdint>
#include "plugin/world_geometry.h"
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mq/tlo.h"
#include "net/packet.h"
#include "core/sha256.h"
#include "plugin/ability_bulk.h"
#include "plugin/consent.h"
#include "plugin/callback_profile.h"
#include "plugin/hooks.h"
#include "plugin/policy.h"
#include "plugin/ui_icon.h"
#include "core/addon_switch.h"

namespace hailstone::mq { class Registry; struct Context; }
namespace hailstone::net { class GameConnection; }
namespace hailstone::game { class ExtensionChain; class NameplateCanvasRegistry; struct SpellData; }
namespace hailstone::plugin { class UiBridge; class WebAccess; }

namespace hailstone::plugin {

struct NativeEnv {
    Hooks* hooks = nullptr;
    // Why an add-on of this name may not start now, "" it may: a dependency it requires does not run
    // (app/addon_dependency_gate.h). `fresh` is set when the player was not told already. Empty: nothing waits.
    std::function<std::string(std::string_view name, bool& fresh)> start_blocked;
    // An add-on that runs now, by name: its installed version, "" for one put in by hand; nullopt when none of that
    // name runs (app/addon_dependency_gate.h; addon_version, mq.addon). Empty: none known.
    std::function<std::optional<std::string>(std::string_view name)> addon_version;
    // A hosted add-on's state for the plugin that hosts it (app/addon_hosted.h; hosted_addon_status): 0 the manager did
    // not install it there, 1 it may load, 2 it must not (`why` says why). Empty: none is the manager's.
    std::function<int(std::string_view host, std::string_view slot, std::string_view name, std::string& why)>
        hosted_status;
    // The host loaded (`running`) or unloaded a hosted add-on (hosted_addon_running); false when refused. Empty: refused.
    std::function<bool(std::string_view host, std::string_view slot, std::string_view name, bool running)>
        hosted_running;
    const Policy* policy = nullptr;
    mq::Registry* registry = nullptr;
    std::function<const mq::Context&()> context;
    std::function<void(const std::string& text, std::uint32_t color)> print; // a chat line
    // A routine automatic load or unload during zoning: `subject` names the plugin ("plugin:<name>"), `stop` is true
    // when the notice unloads it (as ScriptEnv::zone_notice).
    std::function<void(const std::string& text, const std::string& subject, bool stop)> zone_notice;
    std::function<void(const std::string& line)> run;                        // a command line (through the hooks)
    std::function<void(Stream stream, const net::AppPacket& p)> send;        // a packet to the server
    std::function<void*()> imgui_context;
    // ABI 2: the chain a plugin's server extension joins (game/server_ext_chain.h; each connection asks it), and the
    // connection its setters change (class masks, the pet list). Either may be null.
    game::ExtensionChain* extensions = nullptr;
    std::function<net::GameConnection*()> connection;
    std::function<std::optional<WorldPlacementScene>()> world_placement_scene;
    std::function<bool()> world_placement_input_allowed;
    // ABI 2: where a plugin's Lua windows, their functions, options and menu entries go (plugin/ui_bridge.h); null:
    // none.
    UiBridge* ui = nullptr;
    // The shared world-caption canvas. It outlives this native host.
    game::NameplateCanvasRegistry* nameplates = nullptr;
    // ABI 2: the camera's zoom limit (max_camera_distance / set_max_camera_distance; setting it cuts the zoom to it).
    // Empty: 0, and setting does nothing.
    std::function<float()> max_camera_distance;
    std::function<void(float)> set_max_camera_distance;
    // ABI 3: the in-game browser (web_*; plugin/web_access.h): the plugin's own tabs, as "plugin:<name>". Null: none.
    WebAccess* web = nullptr;
    // ABI 2: the hot buttons (hot_button / set_hot_button / hot_bar_page / set_hot_bar_page): a button's ini string
    // (nullopt out of range or none loaded), set one ("" clears; false not done), a bar's page (-1 none). Empty: none.
    std::function<std::optional<std::string>(int bar, int page, int button)> hot_button;
    std::function<bool(int bar, int page, int button, const std::string& spec)> set_hot_button;
    std::function<int(int bar)> hot_bar_page;
    std::function<void(int bar, int page)> set_hot_bar_page;
    // ABI 3: the player's abilities by name (use_ability, ability_state), as the Ability Book's rows use and check
    // them (app/lua_ui_abilitybook.cpp, shared with the scripts and the TLOs). Empty: none known.
    std::function<bool(mq::AbilityKind, std::string_view)> use_ability;
    std::function<std::optional<mq::AbilityState>(mq::AbilityKind, std::string_view)> ability;
    // ABI 3: the Ability Book's usable entries for get_ability_data_bulk (app/ability_bulk.h), in its list order.
    // Empty: none known.
    std::function<std::vector<AbilityBulkRow>()> ability_bulk;
    // ABI 3: a spell's description with its codes filled in for the player, as the spell display window shows it
    // (app/spell_ui.h spell_description), for get_spells_data_bulk's spells that are the player's own (spell book,
    // disciplines, owned AAs). Empty: those get dbstr_us.txt's text unfilled, as every other spell does.
    std::function<std::string(const game::SpellData&)> spell_description;
    // ABI 4: a stock UI icon for ui_icon (the UI's textures). Empty, or nullopt: none.
    std::function<std::optional<UiIconImage>(UiIconKind kind, std::int32_t icon)> ui_icon;
    // ABI 4: one of the client's ImGui fonts for ui_font (an ImFont*). Empty, or null: none.
    std::function<void*(UiFontKind kind, std::int32_t index)> ui_font;
    // A plugin has loaded (InitializePlugin returned): the client runs its <name>-AutoExec.cfg, as MacroQuest's
    // LoadMQ2Plugin does (app/autoexec.h). Null: nothing.
    std::function<void(const std::string& name)> loaded;
    // A plugin is gone (after its ShutdownPlugin): nothing it reported running (hosted_addon_running) runs. Null: nothing.
    std::function<void(const std::string& name)> unloaded;
    std::vector<std::filesystem::path> dirs; // where plugins are looked for, and one level down (plugins/<name>/)
    std::filesystem::path cache_dir;         // the approved copies
    std::filesystem::path config_dir;        // each plugin's own directory is config_dir / name
    std::filesystem::path scripts_config_dir; // the scripts' settings folder (get_scripts_config_dir); empty: none
    // The per-server and per-character folders (server_config_dir, character_config_dir) are under the connection's:
    // the server's rules' folder (servers/<profile>/) and its character's files.
};

class NativePlugins {
public:
    explicit NativePlugins(NativeEnv env);
    ~NativePlugins(); // unloads everything (ShutdownPlugin)
    // Whether a loaded plugin may take a world frame (it has the world_frame hook and its permissions): without one,
    // the client builds no frame (a stock server's case).
    bool world_wanted() const;
    void world_frame(HailstoneWorldFrame frame, WorldQueries queries);
    const std::vector<OwnedWorldBatch>& world_batches() const;
    const std::vector<OwnedWorldDecal>& world_decals() const;
    void world_recorded(std::size_t batch, std::uint32_t vertices);
    void world_decal_recorded(std::size_t index);
    void world_finish(bool submitted, bool presented);
    void world_unavailable();
    bool world_placement_aiming() const;
    void world_placement_update(std::optional<WorldPlacementPoint> ground, bool pressed, bool released);
    void world_placement_cancel();
    // The player cancelled the aim (Escape, a right click): its owner may not aim again until
    // world_placement_player_input, a press in one of the windows (WorldPlacementHost::player_cancel).
    void world_placement_player_cancel();
    void world_placement_player_input();
    NativePlugins(const NativePlugins&) = delete;
    NativePlugins& operator=(const NativePlugins&) = delete;

    struct Info {
        std::string name;
        std::filesystem::path file;
        std::string sha256;
        bool loaded = false;
        std::uint32_t caps = 0;     // what the rules grant (0: it may not run)
        bool server = false;        // one of the server's own
        bool kept = false;          // the server's under its hailstone.cfg: the player cannot unload it
        bool asks = false;          // from the server's plugins/ folder: it loads only with the player's word
        Consent consent = Consent::Unasked; // that word, for these bytes (asks only)
        std::string error;
    };
    // The plugin files in the directories, with their hashes and what the policy says.
    std::vector<Info> list() const;
    // Developer window only. Capture starts disabled. Stopping holds the previous samples.
    void profile_callbacks(bool enabled, bool reset = false);
    CallbackProfile callback_profile(std::string_view name) const;
    // list() in two steps, so the dev window lists on the reader thread (core/file_writer.h): the job lists the folders
    // and hashes the files (one whose size and time are those last hashed is not read again), touching nothing of
    // the host while it runs; list_from() applies the rules and the loaded state, on the frame.
    struct Listed {
        std::string name;
        std::filesystem::path file;
        std::uintmax_t size = 0;
        std::filesystem::file_time_type time{};
        std::optional<Sha256Digest> hash;
    };
    std::function<std::vector<Listed>()> list_job() const;
    std::vector<Info> list_from(const std::vector<Listed>& listed) const;
    // A plugin from the server's folder without the player's yes for its bytes does not load: it joins the
    // question (consent()) and load answers false. Only the player's own load (no plugin or script running:
    // plugin::caller_name() empty) asks; one from a script's or plugin's /plugin <name> load never shows the
    // question, so a script cannot put it up again after a "Don't allow" or after the player put it away.
    bool load(std::string_view name, std::string* why = nullptr);
    bool unload(std::string_view name);
    void unload_all();
    bool loaded(std::string_view name) const;
    // The client owns these aliases until a permitted copy of the original Beacon takes over.
    void set_beacon_command(std::function<void(std::string_view)> command);
    void sync_beacon(); // after policy changes, before the plugins' pulse
    // An original Beacon is running. Uses only cached load and policy decisions.
    bool legacy_beacon_active() const;
    // Whether a compiled plugin has this name (any case): loaded, or a file in the folders (the server's too). Scans
    // the folders without hashing anything.
    bool has_plugin(std::string_view name) const;
    // A loaded plugin's capabilities, by its exact name; 0 when none of that name is loaded. Cheap (no folder scan or
    // hashing, unlike list()): the Lua UI asks it at every switch to a plugin's code, many times a frame.
    std::uint32_t loaded_caps(std::string_view name) const;
    // For tests: a loaded plugin's bulk buffer (acquire_bulk_buffer; null before its first acquire) and whether it holds
    // it now; nullopt when none of that name is loaded. And how many loaded plugins have one.
    struct BulkBufferState {
        const unsigned char* data = nullptr;
        bool held = false;
    };
    std::optional<BulkBufferState> bulk_buffer_for_test(std::string_view name) const;
    std::size_t bulk_buffers_for_test() const;

    // After the server's rules changed: unloads what they no longer allow; loads the server's own plugins and the
    // allowed ones `autoload` names ("*" all) that are not loaded yet.
    void policy_changed(const std::vector<std::string>& autoload, bool zone_policy = false);
    // The add-ons the player switched off (core/addon_switch.h). A plugin of such a name is not loaded, by the rules or
    // by load(), and one loaded is unloaded now; its windows in the UI pack go with it. Switching one on loads nothing.
    void set_addon_switches(AddonOffTest off);
    // Required add-ons are active, and no loaded plugin is forbidden by the current add-on rules. False with an
    // empty problem waits for native-code consent; a nonempty problem is a refusal or a load failure.
    bool required_addons_ready(std::string* problem = nullptr) const;
    // The player's Retry (the Server add-ons warning): each required plugin that let an exception out is unloaded and
    // loaded again, once, and one that did not load is tried again, under the usual checks (policy, consent). One
    // that is running fine is left alone. A plugin inside its own callback is only marked for unloading (the next
    // pulse does it; a later Retry loads it). The number tried.
    std::size_t retry_required_addons();
    // The server's plugins/ folder (servers/<profile>/plugins), looked in before env.dirs; empty for none.
    void set_server_dir(const std::filesystem::path& dir);
    // Inside the ImGui frame: OnUpdateImGui.
    void imgui();
    // A loaded plugin's OnUpdateImGui runs, and it has not asked for a timed repaint (request_ui_refresh): it may open a
    // window from one call to the next with nothing else changed, so a cached HUD paints every routine refresh while
    // it is loaded, as before it could skip one. A plugin that asks has opted in to the skips.
    bool draws_every_refresh() const;

    // The server's plugins waiting for the player's answer (server left empty: the caller knows its name), nullopt
    // none. Asked by the automatic loads for plugins never answered, and by the player's load() (/plugin <name> load
    // typed, the developer window) also for one the player said no to.
    std::optional<ConsentPrompt> consent() const;
    // The player's answer: true allows these bytes on this server and loads them, false keeps them unloaded, both
    // remembered (servers/<profile>/plugin_approvals.txt); nullopt (the prompt put away) only clears the question,
    // which comes back at the next zone-in.
    void answer_consent(std::optional<bool> allow);
    // The answers kept in the file again (another Hailstone of a box set answered the same question): a question
    // they settle goes. Cheap enough for once a second.
    void recheck_consent();

    struct Impl;

private:
    // Who loads: the player (asks, after a "Don't allow" too), the rules' automatic loads (ask only about a plugin
    // never answered) or a plugin or script (never asks).
    enum class Asker : std::uint8_t { Player, Rules, Script };
    bool load_file(std::string_view name, std::string* why, Asker asker, bool zone_policy = false);
    bool unload_file(std::string_view name, bool zone_policy = false);
    bool check_required_addons(std::string* problem) const; // required_addons_ready's work, uncached

    std::unique_ptr<Impl> impl_;
};

// The plugin name for a file: its stem without a "lib" prefix ("libMQ2Foo.so" → "MQ2Foo").
std::string plugin_name(const std::filesystem::path& file);

} // namespace hailstone::plugin
