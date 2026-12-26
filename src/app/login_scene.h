#pragma once

// The login screen's 3D scene: preparing its files on a thread of its own (LoginScenePrep: the server's files, the
// character archives, the picked character's model and its look) and deciding when the option, the selected character,
// the free area and the graphics device want it (LoginSceneGate). The scene's GPU objects are made on the main thread
// from what LoginScenePrep gave; the archives are not touched on the preparing thread after they are handed over.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "app/object_index.h"
#include "assets/character.h"
#include "core/game_dir.h"
#include "game/spawn_heights.h"
#include "game/world_state.h"

namespace hailstone::app {

// What LoginScenePrep works from: copies, so nothing of the client is read on its thread.
struct LoginSceneRequest {
    GameDir game;
    std::optional<std::filesystem::path> overlay; // the picked server's assets folder; none without a server
    std::string zone;                             // the scene whose character archives are prepared
    // The archives when the client has them (a copy shares them). Left out, or when the server's files are others than
    // `game` shows, they are read anew.
    std::optional<assets::CharacterArchiveCache> characters;
    bool luclin = true;
    game::Spawn model;                         // the picked character, dressed (dress_model_player)
    std::optional<std::uint32_t> armor_filter; // display.hero_forge_filter, when it is set
    bool objects = false;                      // the client has no object index (WorldObjects::has_object_index)
};

// The picked server's files, looked up on the preparing thread before anything else.
struct LoginSceneFiles {
    bool any = false;     // the server has files of its own
    bool changed = false; // `game`'s overlay is another than the request's: the client takes it (GameDir::take_overlay)
    std::optional<std::set<std::string>> only; // the overlay files that count (net::server_asset_only)
    GameDir game;
};

class LoginScenePrep {
public:
    ~LoginScenePrep();
    LoginScenePrep() = default;
    LoginScenePrep(const LoginScenePrep&) = delete;
    LoginScenePrep& operator=(const LoginScenePrep&) = delete;

    struct Result {
        std::optional<assets::CharacterArchiveCache> characters; // the picked model built and dressed in it
        std::shared_ptr<const game::HeightTables> heights;
        std::optional<ObjectIndex> objects; // asked for, or the files changed
    };

    // False, and nothing starts, while a dropped one is still ending. An error is logged and leaves no characters in
    // the result.
    bool start(LoginSceneRequest request);
    // The server's files, once, as soon as they are there: long before ready.
    std::optional<LoginSceneFiles> take_files();
    bool started() const;
    // The job has finished, with a result or with an error.
    bool ready() const;
    // Takes the result without waiting. Called before ready, it gives an empty result and leaves the job in place.
    Result take();
    // Lets the job go without waiting: the thread frees its result when its step in hand is done.
    void drop();
    // Drops what is left and joins the thread.
    void wait_ended();

private:
    struct Job;
    std::shared_ptr<Job> job_;
    std::shared_ptr<Job> running_;
    std::thread thread_;
};

// What the login screen asks for this frame. The script's free area (scene_area) sets `area`; `picked` says a row
// is selected (for the "log in once" note).
struct LoginSceneWish {
    bool on = false, idle = false, base_files = false, has_look = false, area = false, picked = false;
    // first_start or transient: the card stays in the middle for the setup steps and a test login.
    bool setup = false;
    // The launch's first preparation: starts at once and without the script's free area (later changes wait).
    bool startup = false;
    std::string server;
    std::string scene; // display.select_scene's raw value
};
// What on the login screen keeps the scene away (LoginSceneWish::idle).
struct LoginSceneBusy {
    bool login = false;        // a login or a connection runs, or the view waits for one
    bool setup = false;        // the first-start setup or a test login
    bool box_launching = false; // boxes of a set start or run from this window: they need the GPU
    bool box = false;          // a box's own process, a box is shown, or the zone of the last one is kept
};
constexpr bool login_scene_idle(const LoginSceneBusy& b) {
    return !b.login && !b.setup && !b.box_launching && !b.box;
}
enum class LoginSceneStep { None, Prepare, Load, Drop };

class LoginSceneGate {
public:
    LoginSceneStep step(const LoginSceneWish& wish, bool ready, double now_seconds);
    void loaded(bool ok);
    // `retained`: the renderer puts its objects back itself (Display::retains_resources), so a standing scene stays
    // up through a restart and a first loss. True when nothing of the scene may stay: the caller unloads what is left.
    bool device_lost(bool restart_requested, bool while_loading, bool retained);
    void gone(); // gone: unloaded by someone else
    bool shown(const LoginSceneWish& wish) const;
    // The login card stands at the left: the option is on, a row is picked, not the first-start setup or a test
    // login, and either the character has no saved look yet (the note stays) or the scene may load for this
    // (server, scene). Busy or not does not matter, so the card does not jump while a login runs.
    bool side(const LoginSceneWish& wish) const;
    // The (server, scene) the scene last failed on is still the one asked for.
    bool failed(const LoginSceneWish& wish) const;
    static bool note(const LoginSceneWish& wish);

private:
    enum class State { Off, Preparing, Loaded };
    State state_ = State::Off;
    std::string server_;
    std::string scene_;
    std::optional<std::pair<std::string, std::string>> failed_; // the (server, scene) that failed
    bool timer_armed_ = false;
    std::string timer_server_;
    std::string timer_scene_;
    double timer_since_ = 0.0;
    bool loading_ = false;
    int standing_losses_ = 0;
};

// Holding the login screen's first visible frame until its 3D scene is ready, bounded by a short timeout. The window
// is created hidden for a normal start-up; it is shown at once when the scene is drawn or cannot come, or when this
// gate releases the hold (option off, no saved look, setup/test start, failure, timeout, device loss).
inline constexpr double kLoginHoldTimeoutSeconds = 1.25;

// Whether a launch holds its first visible frame at all (the scene is prepared before the window is made).
inline constexpr bool login_hold_start(bool normal_start, bool option_on, bool has_look, bool setup) {
    return normal_start && option_on && has_look && !setup;
}

// Whether a frame shows the scene: drawn, and under an interface painted with the scene shown. The frame the scene
// first stands in still has the login picture over it.
inline constexpr bool login_scene_complete(bool in_ui, bool shown) { return in_ui && shown; }

struct LoginHoldWish {
    bool normal_start = false;
    bool option_on = false;
    bool has_look = false;
    bool setup = false;
    bool scene_shown = false;
    bool scene_failed = false;
    bool device_lost = false;
};

enum class LoginHoldRelease {
    None,        // still holding
    NotWanted,   // not a normal start, option off, no saved look or setup/test start
    SceneShown,  // the first complete login frame has the scene
    SceneFailed, // the scene cannot appear
    DeviceLost,
    Timeout,
    LeftLogin,   // left the login screen while the hold was still on
};

class LoginHoldGate {
public:
    explicit LoginHoldGate(double timeout_seconds = kLoginHoldTimeoutSeconds) : timeout_(timeout_seconds) {}
    void reset() { release_ = LoginHoldRelease::None; }
    // `since_start`: seconds since the process started (or the hold began). True keeps the window hidden.
    bool holding(const LoginHoldWish& wish, double since_start);
    LoginHoldRelease release() const { return release_; }

private:
    double timeout_ = kLoginHoldTimeoutSeconds;
    LoginHoldRelease release_ = LoginHoldRelease::None;
};

} // namespace hailstone::app
