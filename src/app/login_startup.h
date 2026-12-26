#pragma once

// The client's early start-up for the login screen's 3D scene: resolves a saved asset folder and the login settings
// before the window, display and fonts are made, starts the first scene preparation at once (overlapping that
// start-up work) and decides whether the window starts hidden for the first-frame hold (app/login_scene.h). The
// picker path, test logins, first-start setup and boxes stay as they were.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/login_scene.h"
#include "core/asset_folder_choice.h"
#include "core/character_look.h"
#include "core/pack_seal.h"
#include "ui/dev_screens.h"

namespace hailstone {

class AddonSwitches;
class Config;
class GameDir;

namespace core {
class WorkerPool;
}

namespace app {

struct ClientOptions;

struct LoginAssetSettings {
    std::filesystem::path textures;
    std::vector<std::filesystem::path> animations;
    std::vector<std::pair<std::filesystem::path, PackKey>> keys;
    bool material_maps = true;
    bool mesh_tangents = true;
    int armor_filter = -1;
    std::vector<std::pair<std::string, std::string>> extension_settings;
    bool operator==(const LoginAssetSettings&) const = default;
};

LoginAssetSettings login_asset_settings(const Config& config, const AddonSwitches& addons, const ClientOptions& opts);
void apply_login_asset_settings(const Config& config, const LoginAssetSettings& settings, bool reuse_textures);
bool animation_pack_switched_off(const std::filesystem::path& folder, const AddonSwitches& addons);
void apply_login_animation_packs(const LoginAssetSettings& settings);

struct EarlyLoginStart {
    using Clock = std::chrono::steady_clock;
    bool asset_folder_resolved = false;
    bool asset_folder_failed = false;
    AssetFolderSource asset_source = AssetFolderSource::Picker;
    bool login_settings_loaded = false;
    bool named_server = false;
    std::filesystem::path eqhost;
    bool early_prepared = false; // the first preparation is running in the prep handed to early_login_start
    std::optional<LoginAssetSettings> asset_settings;
    bool hold = false;           // create the window hidden and hold its first visible frame for the scene
    ui::LoginView login_view;
    std::vector<std::string> scene_zones;
    std::optional<std::filesystem::path> overlay;
    int look_row = -2;
    std::string look_text;
    std::optional<CharacterLook> look;
    std::string server;
    std::string scene;
};

// The saved look text is kept separately from the live selection.
inline bool login_early_job_matches(const EarlyLoginStart& early, const LoginSceneWish& wish, std::string_view look) {
    return early.early_prepared && wish.has_look && early.server == wish.server && early.scene == wish.scene &&
           early.look_text == look;
}

// The process start clock: log times and the hold's timeout count from it.
void note_process_start(std::chrono::steady_clock::time_point when);
std::chrono::steady_clock::time_point process_start();

// The frame's worker pool (display.worker_threads), made before the early preparation so it can use the pool.
std::unique_ptr<core::WorkerPool> make_worker_pool(const Config& config);

// Does the pre-window work and starts the first preparation when a normal start can use it. `workers` must already
// be made and outlive `prep`.
EarlyLoginStart early_login_start(const ClientOptions& opts, Config& config, const std::filesystem::path& config_path,
                                  GameDir& game, AddonSwitches& addons, int& shared_cache_started_mib,
                                  core::WorkerPool* workers, LoginScenePrep& prep);

// apply_classic_folder's work, shared by the early start and the Options window's classic folder change.
void apply_classic_asset_folder(GameDir& game, const ClientOptions& opts, const Config& config, AssetFolderSource source);

// The character select scene candidates for display.select_scene, in order.
std::vector<std::string> login_scene_zones(const Config& config, const AddonSwitches& addons);

// The picked saved character's row and parsed look on the login screen (one source for update_login_scene and the
// early start).
struct LoginScenePick {
    int row = -1;
    std::string text;
    bool picked() const { return row >= 0; }
};
LoginScenePick login_scene_pick(const ui::LoginView& view, const std::vector<ui::QuickCharacter>& quick);

// The preparation request, from what the login screen has at start (one source for the early start and
// ClientApp::login_scene_request).
LoginSceneRequest login_scene_request_for(const GameDir& game, const std::optional<std::filesystem::path>& overlay,
                                          const std::vector<std::string>& zones, const std::optional<CharacterLook>& look,
                                          const Config& config, bool objects,
                                          const assets::CharacterArchiveCache* characters);

} // namespace app
} // namespace hailstone
