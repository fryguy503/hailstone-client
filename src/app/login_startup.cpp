#include "app/login_startup.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/addon_install.h"
#include "app/character_look_model.h"
#include "app/client_app.h"
#include "app/login_cover.h"
#include "app/shared_memory_options.h"
#include "assets/animation_packs.h"
#include "assets/client_scene.h"
#include "assets/mesh_tangents.h"
#include "assets/texture_overrides.h"
#include "core/addon_switch.h"
#include "core/ascii_case.h"
#include "core/asset_folder.h"
#include "core/config.h"
#include "core/extensions.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/server_profile.h"
#include "core/shared_file_cache.h"
#include "core/worker_pool.h"
#include "game/appearance.h"
#include "game/client_options.h"
#include "net/login.h"
#include "platform/credentials.h"
#include "platform/paths.h"

namespace hailstone::app {

namespace {

std::atomic<std::int64_t> g_process_start_ns{0};

} // namespace

void note_process_start(std::chrono::steady_clock::time_point when) {
    g_process_start_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(when.time_since_epoch()).count(),
                             std::memory_order_relaxed);
}

std::chrono::steady_clock::time_point process_start() {
    const std::int64_t ns = g_process_start_ns.load(std::memory_order_relaxed);
    if (ns <= 0) return std::chrono::steady_clock::now();
    return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(ns));
}

std::unique_ptr<core::WorkerPool> make_worker_pool(const Config& config) {
    const int wanted = config.get_int("display.worker_threads", -1);
    const unsigned count =
        wanted < 0 ? core::default_worker_count() : static_cast<unsigned>(std::min(wanted, core::kMaxWorkerThreads));
    return std::make_unique<core::WorkerPool>(count);
}

void apply_classic_asset_folder(GameDir& game, const ClientOptions& opts, const Config& config,
                                AssetFolderSource source) {
    std::string folder = opts.classic_dir.empty() ? config.get_string("assets.classic", "") : opts.classic_dir;
    std::optional<std::filesystem::path> classic;
    if ((source != AssetFolderSource::Override || !opts.classic_dir.empty()) && !folder.empty()) {
        if (check_classic_folder(folder).ok) classic = std::filesystem::path(folder);
        else log::warn("classic folder {}: no classic zone files there; not used", folder);
    }
    if (classic == game.classic()) return;
    game.set_classic(classic, is_live_asset_folder(game) ? GameDir::PreferRule(classic_preferred_file)
                                                         : GameDir::PreferRule());
    if (classic) log::info("classic folder {}", path_utf8(*classic));
}

std::vector<std::string> login_scene_zones(const Config& config, const AddonSwitches& addons) {
    // display.select_scene (assets/client_scene.h), a change: a scene of select-scenes/ (an add-on's or the player's),
    // else Hailstone's own, else the original's; the next one when a scene is missing or does not load.
    const std::string choice = config.get_string("display.select_scene", "");
    std::vector<std::string> names = assets::select_scene_names(platform::select_scenes_dir());
    std::erase_if(names, [&](const std::string& name) { return addons.off(AddonKind::Scene, name); });
    if (addons.off(AddonKind::Scene, choice))
        log::info("character select: the scene \"{}\" is switched off in Add-ons", choice);
    else if (assets::select_scene_choice(choice, names) < 0)
        log::warn("character select: no scene \"{}\" in {}", choice, path_utf8(platform::select_scenes_dir()));
    return assets::select_scene_zones(choice, names, assets::has_select_scene(), "clz");
}

LoginScenePick login_scene_pick(const ui::LoginView& view, const std::vector<ui::QuickCharacter>& quick) {
    LoginScenePick out;
    const int row = view.quick_selected;
    if (row < 0 || row >= static_cast<int>(quick.size())) return out;
    out.row = row;
    out.text = quick[static_cast<std::size_t>(row)].character.look;
    return out;
}

LoginSceneRequest login_scene_request_for(const GameDir& game, const std::optional<std::filesystem::path>& overlay,
                                          const std::vector<std::string>& zones, const std::optional<CharacterLook>& look,
                                          const Config& config, bool objects,
                                          const assets::CharacterArchiveCache* characters) {
    LoginSceneRequest in;
    in.game = game;
    in.overlay = overlay;
    if (!zones.empty()) in.zone = zones.front();
    if (characters && characters->loaded()) in.characters = *characters;
    if (look) dress_model_player(in.model, *look, {}, 1);
    const int filter = config.get_int("display.hero_forge_filter", -1);
    if (filter >= 0) in.armor_filter = static_cast<std::uint32_t>(filter) & static_cast<std::uint32_t>(game::kNewArmorAllBits);
    in.objects = objects;
    return in;
}

bool animation_pack_switched_off(const std::filesystem::path& folder, const AddonSwitches& addons) {
    const auto packs = platform::animations_dir().lexically_normal();
    return folder.parent_path().lexically_normal() == packs &&
           addons.off(AddonKind::Animation, path_utf8(folder.filename()));
}

LoginAssetSettings login_asset_settings(const Config& config, const AddonSwitches& addons, const ClientOptions& opts) {
    LoginAssetSettings settings;
    settings.textures = assets::texture_folder_setting(config.get_string("display.texture_folder", ""),
                                                      platform::textures_dir());
    settings.animations = assets::animation_pack_setting(config.get_string("display.animation_packs", ""),
                                                         platform::animations_dir());
    std::erase_if(settings.animations, [&](const auto& f) { return animation_pack_switched_off(f, addons); });
    settings.keys = installed_animation_pack_keys(platform::data_dir());
    settings.material_maps = config.get_bool("display.material_maps", true);
    settings.mesh_tangents = config.get_bool("display.mesh_tangents", true);
    settings.armor_filter = config.get_int("display.hero_forge_filter", -1);
    // Extensions may read any setting, including the run's display overrides.
    if (!extensions::names().empty()) {
        for (const auto& [key, value] : config.entries())
            settings.extension_settings.emplace_back(key, config.get_string(key, value));
        for (const auto& setting : opts.display_settings)
            settings.extension_settings.emplace_back(setting.first, config.get_string(setting.first, ""));
        std::sort(settings.extension_settings.begin(), settings.extension_settings.end());
    }
    return settings;
}

void apply_login_animation_packs(const LoginAssetSettings& settings) {
    assets::set_animation_packs(settings.animations);
    assets::set_animation_pack_keys(settings.keys);
}

void apply_login_asset_settings(const Config& config, const LoginAssetSettings& settings, bool reuse_textures) {
    if (reuse_textures) assets::texture_overrides().use_folder(settings.textures);
    else assets::texture_overrides().set_folder(settings.textures);
    assets::texture_overrides().set_material_maps(settings.material_maps);
    apply_login_animation_packs(settings);
    assets::set_mesh_tangents_enabled(settings.mesh_tangents);
    extensions::configure(config);
}

EarlyLoginStart early_login_start(const ClientOptions& opts, Config& config, const std::filesystem::path& config_path,
                                  GameDir& game, AddonSwitches& addons, int& shared_cache_started_mib,
                                  core::WorkerPool* workers, LoginScenePrep& prep) {
    EarlyLoginStart out;
    // The add-on switches are read before the window as before, now early enough for the scene candidates.
    addons = addon_switches(platform::data_dir(), read_installed_addons(platform::data_dir()));
    core::set_workers(workers);
    log::info("worker threads: {}", workers ? workers->workers() : 0);

    // The asset folder: the saved one (or --game-dir / EQ_GAME_DIR) is resolved here, before the window; the picker
    // path stays in ClientApp::choose_asset_folder after the UI exists.
    std::filesystem::path beside;
    if (data_folder_subfolder_allowed()) {
        std::filesystem::path own = platform::install_dir();
        if (!own.has_filename()) own = own.parent_path();
        const std::u8string name = own.filename().u8string();
        if (iequals(std::string_view(reinterpret_cast<const char*>(name.data()), name.size()), GameDir::kOwnFolder))
            beside = own.parent_path();
    }
    const AssetFolderResolution r = resolve_asset_folder(opts.game_dir, config, {}, platform::data_dir(), beside);
    if (r.source == AssetFolderSource::Picker) return out;
    if (const AssetFolderCheck check = validate_asset_folder(r.path); !check.ok)
        log::warn("asset folder {}: {}", path_utf8(r.path), describe(check));
    if (std::string why = data_folder_conflict(r.path, platform::data_dir()); !why.empty())
        log::error("asset folder {}: {}", path_utf8(r.path), why);
    try {
        game.set_base(r.path);
    } catch (const std::exception& e) {
        log::error("asset folder: {}", e.what());
        out.asset_folder_failed = true;
        return out;
    }
    out.asset_folder_resolved = true;
    out.asset_source = r.source;
    log::info("asset folder {}{}", path_utf8(r.path),
              r.source == AssetFolderSource::Override ? " (--game-dir / EQ_GAME_DIR)"
              : r.source == AssetFolderSource::Found  ? " (the EverQuest folder Hailstone is in)"
                                                      : "");
    const bool new_profile = config.entries().empty();
    if (game::seed_client_defaults(game, config, new_profile)) config.save(config_path);
    apply_classic_asset_folder(game, opts, config, r.source);
    const std::filesystem::path shared_dir = platform::cache_dir() / "assets" / "v1" / "pfs";
    switch (app::clear_shared_cache_if_asked(config, shared_dir)) {
    case app::SharedCacheClear::NotAsked: break;
    case app::SharedCacheClear::Cleared:
        log::info("shared asset cache: cleared, as the Options window asked");
        config.save(config_path);
        break;
    case app::SharedCacheClear::NotAll:
        log::warn("shared asset cache: not all of it could be cleared (another client is using it, or its folder "
                  "is not private); the rest stays");
        config.save(config_path);
        break;
    }
    if (auto shared = SharedFileCache::configured(config.get_string("assets.shared_memory", "off"),
                                                  config.get_int("assets.shared_memory_cache_mb", 1024), shared_dir)) {
        log::info("shared asset cache: on, {} MiB disk budget", shared->budget_bytes >> 20);
        shared_cache_started_mib = static_cast<int>(shared->budget_bytes >> 20);
        game.set_shared_file_cache(std::make_shared<SharedFileCache>(std::move(*shared)));
    }

    // The saved servers, the saved passwords (not for test logins), and the asset folder's eqhost.txt.
    if (opts.auto_user.empty() && !opts.login_launch.token_requested)
        out.login_view.credentials = &platform::system_credentials();
    out.eqhost = game.find_base("eqhost.txt").value_or(std::filesystem::path());
    if (ui::load_login_settings(out.login_view, config, platform::servers_dir(), out.eqhost)) config.save(config_path);
    out.login_view.show_character = config.get_bool("login.show_character", true);
    out.named_server = !opts.server.empty() && ui::select_profile_named(out.login_view, opts.server);
    if (!opts.server.empty() && !out.named_server)
        log::warn("--server {}: no saved server has this id or name", opts.server);
    if (auto strings = game.find("eqlsstr_us.txt")) net::load_login_strings(*strings);
    out.login_settings_loaded = true;

    const bool test_login = !opts.auto_user.empty() || !opts.auto_host.empty() || !opts.auto_password.empty() ||
                            opts.login_launch.token_requested || !opts.account.empty();
    const bool box = opts.box_child || opts.start_minimized;
    const bool driven = opts.frames > 0 || !opts.screenshot.empty() || opts.bench_frames > 0 || opts.soak;
    const bool setup = out.login_view.first_start || out.login_view.transient;
    const bool normal_start = !test_login && !box && !driven && !setup;
    const bool option_on = out.login_view.show_character;
    const auto quick = ui::quick_characters(out.login_view);
    const LoginScenePick pick = login_scene_pick(out.login_view, quick);
    out.look_row = pick.row;
    out.look_text = pick.text;
    if (pick.picked()) out.look = parse_look(pick.text);
    out.server = ui::selected_profile_id(out.login_view);
    out.scene = config.get_string("display.select_scene", "");
    if (normal_start && option_on && game.has_base() && out.look) {
        out.scene_zones = login_scene_zones(config, addons);
        if (!out.server.empty()) out.overlay = profile_assets_dir(out.server, out.login_view.servers_dir);
        try {
            auto settings = login_asset_settings(config, addons, opts);
            apply_login_asset_settings(config, settings, false);
            out.asset_settings = std::move(settings);
            const LoginSceneRequest request =
                login_scene_request_for(game, out.overlay, out.scene_zones, out.look, config, true, nullptr);
            if (prep.start(request)) out.early_prepared = true;
        } catch (const std::exception& e) {
            log::warn("login scene: preparation: {}", e.what());
            prep.drop();
        }
    }
    out.cover = out.early_prepared && login_cover_start(normal_start, option_on, out.look.has_value(), setup);
    return out;
}

} // namespace hailstone::app
