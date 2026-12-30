// ClientApp: the options the Options window (ui/<pack>/options.lua) shows and changes, by name, and the window /
// frame settings (window mode, resolution, vertical sync, frame caps, field of view, UI scale).

#include "app/client_app_internal.h"
#include "app/chat_speech_routing.h"
#include "ui/text_floor.h"
#include <algorithm>
#include <limits>
#include "app/camera_fade_options.h"
#include "app/connection_settings.h"
#include "app/fast_camp_option.h"
#include "app/qol_policy.h"
#include "app/frame_pace.h"
#include "app/ui_refresh_option.h"
#include "app/addon_install.h"
#include "platform/child_processes.h"
#include "platform/executable_path.h"
#include "assets/animation_packs.h"
#include "assets/client_scene.h"
#include "assets/mesh_tangents.h"
#include "audio/individual_sounds.h"
#include "core/ascii_case.h"
#include "core/path_utf8.h"
#include "core/ui_revision.h"
#include "core/extensions.h"
#include "game/appearance.h"
#include "mq/calc.h"
#include "mq/map_filter.h"
#include "render/actor_surface.h"

namespace hailstone::app {

namespace client_internal {

namespace {

constexpr const char* kWindowModes[] = {"windowed", "borderless", "fullscreen"};
constexpr const char* kVsyncModes[] = {"off", "on", "adaptive"};
// game::camera_fov: below an aspect of 2 the horizontal field of view is fov_units x 0.703125 degrees.
constexpr float kDegreesPerFovUnit = 360.0f / 512.0f;

int index_of(const char* const* names, int count, const std::string& name, int fallback) {
    for (int i = 0; i < count; ++i)
        if (name == names[i]) return i;
    return fallback;
}

// The gamepad's numbers as options (gamepad_<setting>, game/gamepad_bindings.h GamepadSettings; a client extension):
// whole steps, so the thresholds are in percent and the camera speed in tenths of a radian a second; booleans 0 / 1
// and the cursor speed (pixels a second) as they are. 0 for a name that is not a gamepad setting.
float gamepad_option_scale(std::string_view setting) {
    if (setting == "deadzone" || setting == "trigger_threshold" || setting == "move_threshold" ||
        setting == "strafe_threshold")
        return 100.0f;
    if (setting == "camera_speed") return 10.0f;
    auto names = game::GamepadSettings::names();
    return std::find(names.begin(), names.end(), setting) != names.end() ? 1.0f : 0.0f;
}

// display.resolution: "WxH" (none: 0 x 0).
platform::DisplayMode parse_resolution(const std::string& s) {
    platform::DisplayMode m;
    if (std::sscanf(s.c_str(), "%dx%d", &m.width, &m.height) != 2) m = {};
    return m;
}

} // namespace

std::optional<int> ClientApp::video_option(std::string_view name) const {
    if (name.starts_with("streamer_")) return stream_options_.option(name);
    if (name == "window_mode") return static_cast<int>(window_.mode());
    if (name == "resolution") {
        // The display mode the window is at: the fullscreen mode (the desktop's when none is chosen, as borderless),
        // or the windowed size when it is one of them (-1: a size of its own).
        auto modes = window_.display_modes();
        platform::DisplayMode at = parse_resolution(config_.get_string("display.resolution", ""));
        if (window_.mode() == platform::WindowMode::Windowed) {
            platform::WindowGeometry g = window_.geometry();
            at = {g.width, g.height, 0.0f};
        } else if (window_.mode() == platform::WindowMode::Borderless) {
            at = {};
        }
        const bool desktop = at.width <= 0 || at.height <= 0;
        for (std::size_t i = 0; i < modes.size(); ++i) {
            if (desktop ? window_.is_desktop_resolution(modes[i])
                        : modes[i].width == at.width && modes[i].height == at.height)
                return static_cast<int>(i);
        }
        return -1;
    }
    if (name == "renderer") { // display.renderer, for the next start; no row while Vulkan is all there is
        const auto& choices = choice_.menu();
        const auto saved = config_.get_string("display.renderer", std::string(render::kDefaultRenderer));
        if (choices.size() < 2 && saved == render::kDefaultRenderer) return std::nullopt;
        for (std::size_t i = 0; i < choices.size(); ++i)
            if (saved == choices[i].key) return static_cast<int>(i);
        return -1; // one removed since it was chosen
    }
    // The renderer saved since the start, which takes a restart (restart_client): 0 none changed, 1 a restart comes
    // back into the world as this character, 2 at character select, 3 at the login screen (no saved password, a
    // launcher ticket), 4 it cannot be done from here (a box set's window: its launcher starts it again).
    if (name == "renderer_restart") {
        if (config_.get_string("display.renderer", std::string(render::kDefaultRenderer)) == renderer_saved_at_start_)
            return 0;
        if (opts_.box_child) return 4;
        switch (restart_resume(restart_login())) {
        case RestartResume::World: return 1;
        case RestartResume::CharacterSelect: return 2;
        case RestartResume::LoginScreen: return 3;
        }
        return 3;
    }
    if (name == "vsync") return static_cast<int>(display_.vsync());
    if (name == "max_fps") return opts_.max_fps;
    if (name == "background_fps") return window_background_rate();
    if (name == "ui_refresh_fps") return ui_refresh_fps_;
    if (name == "ui_skip_unchanged_refreshes") return hud_skip_unchanged_ ? 1 : 0;
    if (name == "fov") return static_cast<int>(std::lround(camera_.fov_units * kDegreesPerFovUnit));
    if (name == "ui_scale") return std::clamp(config_.get_int("ui.scale", 0), 0, 300);
    if (name == "ui_scale_now") return static_cast<int>(std::lround(ui::ui_scale() * 100.0f));
    // The user interface: its index in option_choices("ui_name") (the server's, at the next login), and the running
    // one's.
    auto ui_index = [&](std::string_view id) {
        for (std::size_t i = 0; i < ui_packs_.size(); ++i)
            if (ui_packs_[i].id == id) return static_cast<int>(i);
        return -1;
    };
    if (name == "ui_name") return ui_index(wanted_ui_pack());
    if (name == "ui_name_now") return ui_index(ui_name_);
    return std::nullopt;
}

bool ClientApp::animation_pack_switched_off(const std::filesystem::path& folder) const {
    return app::animation_pack_switched_off(folder, addon_switches_);
}

std::vector<std::string> ClientApp::animation_pack_choices() const {
    std::vector<std::string> names;
    for (auto& p : assets::animation_pack_names(platform::animations_dir()))
        if (!addon_switches_.off(AddonKind::Animation, p)) names.push_back(std::move(p));
    return names;
}

std::vector<std::string> ClientApp::select_scene_choices() const {
    auto names = assets::select_scene_names(platform::select_scenes_dir());
    std::erase_if(names, [&](const std::string& name) { return addon_switches_.off(AddonKind::Scene, name); });
    return names;
}

void ClientApp::apply_animation_packs() {
    const auto settings = login_asset_settings(config_, addon_switches_, opts_);
    auto& applied = login_startup_.asset_settings;
    if (applied && applied->animations == settings.animations && applied->keys == settings.keys) return;
    // A dropped login job can still be reading the old pack and its key.
    login_scene_prep_.wait_ended();
    if (login_scene_preparing_) drop_login_scene();
    login_scene_early_job_ = false;
    login_startup_.early_prepared = false;
    apply_login_animation_packs(settings);
    if (applied) {
        applied->animations = settings.animations;
        applied->keys = settings.keys;
    }
}

bool ClientApp::select_ui_pack(std::string_view requested) {
    const auto* pack = ui::find_ui_pack_exact(ui_packs_, requested);
    if (!pack) return false;
    const std::string id = pack->id;
    auto failed = [&](const char* reason) {
        ui_selection_error_ = reason;
        return false;
    };
    if (!server_profile_.id.empty()) {
        auto saved = load_profile(server_profile_.id, login_view_.servers_dir);
        if (!saved) return failed("Cannot read this server's interface selection");
        saved->ui = id;
        if (!save_profile(*saved, login_view_.servers_dir)) return failed("Cannot save this server's interface selection");
        server_profile_.ui = id;
        for (auto& profile : login_view_.profiles) if (profile.id == saved->id) profile.ui = id;
        if (ui::selected_profile_id(login_view_) == saved->id) login_view_.ui = id;
    } else {
        // Save only the shared default, independently of unrelated character-layer writes. Neither live state nor
        // the pending load changes on failure; after the atomic write succeeds, update the in-memory setting too.
        Config shared;
        std::error_code ec;
        const bool exists = std::filesystem::exists(config_path_, ec);
        if (ec || (exists && !shared.load(config_path_))) return failed("Cannot read the default interface selection");
        shared.set("ui.name", id);
        if (!shared.save(config_path_)) return failed("Cannot save the default interface selection");
        config_.set("ui.name", id);
        login_view_.default_ui = id;
        if (login_view_.transient || ui::selected_profile_id(login_view_).empty()) login_view_.ui = id;
    }
    ui_selection_error_.clear();
    pending_ui_pack_ = id;
    return true;
}

bool ClientApp::set_video_option(std::string_view name, int value) {
    if (name == "window_mode") {
        int m = std::clamp(value, 0, 2);
        config_.set("display.window_mode", kWindowModes[m]);
        platform::DisplayMode size = parse_resolution(config_.get_string("display.resolution", ""));
        // Back to a window: the size it had before (the window keeps it), not the fullscreen resolution.
        window_.set_mode(static_cast<platform::WindowMode>(m), m == 2 ? size : platform::DisplayMode{});
    } else if (name == "resolution") {
        auto modes = window_.display_modes();
        if (value < 0 || value >= static_cast<int>(modes.size())) return true;
        const platform::DisplayMode& m = modes[static_cast<std::size_t>(value)];
        config_.set("display.resolution", std::format("{}x{}", m.width, m.height));
        if (window_.mode() != platform::WindowMode::Borderless) window_.set_mode(window_.mode(), m);
    } else if (name == "renderer") {
        const auto& choices = choice_.menu();
        if (value < 0 || static_cast<std::size_t>(value) >= choices.size()) return true;
        config_.set("display.renderer", std::string(choices[static_cast<std::size_t>(value)].key));
    } else if (name == "restart_renderer") {
        // The Options window's restart, after its warning: this client closes, another starts with the new renderer.
        if (value != 0) restart_client();
    } else if (name.starts_with("streamer_")) {
        if (!stream_options_.set(config_, name, value)) return true;
    } else if (name == "vsync") {
        int v = std::clamp(value, 0, 2);
        config_.set("display.vsync", kVsyncModes[v]);
        apply_vsync();
    } else if (name == "max_fps") {
        opts_.max_fps = max_fps_setting(value); // kMaxFpsAuto: just under the display's refresh rate
        config_.set_int("display.max_fps", opts_.max_fps);
    } else if (name == "background_fps") {
        background_fps_ = background_fps_setting(value);
        background_override_ = true;
        config_.set_int("display.background_fps", *background_fps_);
    } else if (name == "ui_refresh_fps") {
        ui_refresh_fps_ = normalize_ui_refresh_fps(value);
        config_.set_int("ui.refresh_fps", ui_refresh_fps_);
    } else if (name == "ui_skip_unchanged_refreshes") {
        hud_skip_unchanged_ = value != 0;
        config_.set_int("ui.skip_unchanged_refreshes", hud_skip_unchanged_ ? 1 : 0);
    } else if (name == "fov") {
        // Degrees across (below an aspect of 2); below 0 the original's 90 units (63.3 degrees).
        float units = value < 0 ? game::kStockFovUnits : std::clamp(static_cast<float>(value), 45.0f, 120.0f) / kDegreesPerFovUnit;
        (iso() ? iso_saved_fov_ : camera_.fov_units) = units; // the isometric camera keeps its own until it is left
        config_.set("display.fov", value < 0 ? std::string() : std::format("{:.2f}", units));
    } else if (name == "ui_name") {
        if (value < 0 || value >= static_cast<int>(ui_packs_.size())) return true;
        select_ui_pack(ui_packs_[static_cast<std::size_t>(value)].id);
        return true; // handled here; the helper separately reports whether the choice was saved and queued
    } else if (name == "ui_scale") {
        config_.set_int("ui.scale", value <= 0 ? 0 : std::clamp(value, 50, 300)); // ui_scale_setting, at the next start
    } else {
        return false;
    }
    save_config_soon();
    return true;
}

void ClientApp::apply_vsync() {
    const int saved = index_of(kVsyncModes, 3, config_.get_string("display.vsync", "on"), 1);
    display_.set_vsync(perf_gather_.unheld() ? render::Vsync::Off : static_cast<render::Vsync>(saved));
}

int ClientApp::window_background_rate(bool settling) const {
    std::optional<int> set;
    // A launch's rows survive the last child exiting. box_launching follows queued and running children.
    if (login_view_.box_launching && !box_self_written_.empty() && !box_launcher_.empty())
        set = box_launcher_.set_of(box_launcher_.find_account(box_self_written_).value_or(0)).background_fps;
    return background_rate(background_fps_, background_override_, choice_.name() == "metal", opts_.box_child, set,
                           settling);
}

void ClientApp::apply_frame_options() {
    apply_vsync();
    // --max-fps first (0 included); -1 (kMaxFpsAuto) is auto.
    opts_.max_fps = max_fps_in_use(max_fps_arg_, config_.get_int("display.max_fps", 0));
    background_fps_.reset();
    if (config_.get("display.background_fps"))
        background_fps_ = background_fps_setting(config_.get_int("display.background_fps", kBackgroundFpsDefault));
    ui_refresh_fps_ = normalize_ui_refresh_fps(config_.get_int("ui.refresh_fps", kDefaultUiRefreshFps));
    hud_skip_unchanged_ = config_.get_int("ui.skip_unchanged_refreshes", kDefaultSkipUnchangedRefreshes ? 1 : 0) != 0;
    float fov = config_float("display.fov", 0.0f);
    (iso() ? iso_saved_fov_ : camera_.fov_units) = fov > 0.0f ? fov : game::kStockFovUnits;
}

std::uint32_t ClientApp::hero_forge_filter() const {
    // A character's choice overrides the library's initial ActorNewArmorFilter (default 24).
    const int saved = config_.get_int("display.hero_forge_filter", -1);
    if (saved >= 0) return static_cast<std::uint32_t>(saved) & static_cast<std::uint32_t>(game::kNewArmorAllBits);
    return actor_library_ ? actor_library_->new_armor_filter() : 24u;
}

void ClientApp::apply_hero_forge_filter() {
    if (!actor_library_) return;
    if (config_.get_int("display.hero_forge_filter", -1) < 0) return; // never set here: the library's stands
    actor_library_->set_new_armor_filter(hero_forge_filter());
    // The reply and the player's raw appearance stay the same when the filter changes.
    for (auto& slot : previews_) slot.serial = 0xffffffffu;
}

void ClientApp::apply_video_options() {
    stream_options_ = StreamOptions::load(config_, choice_.name(), opts_.box_child);
    int mode = index_of(kWindowModes, 3, config_.get_string("display.window_mode", "windowed"), 0);
    // Screenshot runs stay in a window of the size asked for.
    if (mode != 0 && opts_.screenshot.empty())
        window_.set_mode(static_cast<platform::WindowMode>(mode),
                         mode == 2 ? parse_resolution(config_.get_string("display.resolution", "")) : platform::DisplayMode{});
}

bool ClientApp::choose_asset_folder() {
    // A build for a patcher that installs Hailstone in <EverQuest>/hailstone/ starts on that EverQuest folder when
    // nothing saved works (HAILSTONE_ALLOW_IN_EQ_FOLDER); others keep asking.
    // install_dir() ends in a separator (SDL_GetBasePath), so its parent_path() is the folder itself: drop the
    // empty last part first, else the "EverQuest folder" checked is Hailstone's own. Only a folder named as
    // GameDir::kOwnFolder counts, the one name GameDir does not index in the EverQuest folder.
    std::filesystem::path beside;
    if (data_folder_subfolder_allowed()) {
        std::filesystem::path own = platform::install_dir();
        if (!own.has_filename()) own = own.parent_path();
        const std::u8string name = own.filename().u8string();
        if (iequals(std::string_view(reinterpret_cast<const char*>(name.data()), name.size()), GameDir::kOwnFolder))
            beside = own.parent_path();
    }
    AssetFolderResolution r = resolve_asset_folder(opts_.game_dir, config_, {}, platform::data_dir(), beside);
    std::optional<std::filesystem::path> folder;
    if (r.source != AssetFolderSource::Picker) {
        folder = r.path;
        AssetFolderCheck check = validate_asset_folder(r.path);
        if (!check.ok) log::warn("asset folder {}: {}", r.path.string(), describe(check));
        // --game-dir / EQ_GAME_DIR is used as asked; the player is told it holds Hailstone's own files.
        if (std::string why = data_folder_conflict(r.path, platform::data_dir()); !why.empty())
            log::error("asset folder {}: {}", r.path.string(), why);
    } else {
        if (r.reason.empty()) log::info("asset folder: none chosen yet, asking");
        else log::info("asset folder: {} {}", r.reason, r.check.is_directory ? describe(r.check) : "");
        ui::AssetPickerView view;
        view.gamepad_enabled = config_.get_bool("gamepad.enabled", true);
        view.reason = r.reason;
        view.data_folder = platform::data_dir();
        view.recent = recent_asset_folders(config_);
        if (!r.path.empty()) ui::set_picker_folder(view, r.path.string());
        else if (!view.recent.empty()) ui::set_picker_folder(view, view.recent.front());
        folder = display_.bind([&](auto& device) {
            return ui::run_asset_picker(window_, device, ui_, view, opts_.frames, opts_.screenshot);
        });
        if (view.recent != recent_asset_folders(config_)) config_.set("assets.recent", join_recent_folders(view.recent));
        if (folder) remember_asset_folder(config_, *folder);
        config_.save(config_path_);
        if (!folder) return false;
    }
    try {
        game_.set_base(*folder);
    } catch (const std::exception& e) {
        log::error("asset folder: {}", e.what());
        return false;
    }
    asset_source_ = r.source;
    log::info("asset folder {}{}", folder->string(),
              r.source == AssetFolderSource::Override ? " (--game-dir / EQ_GAME_DIR)"
              : r.source == AssetFolderSource::Found  ? " (the game files beside Hailstone)"
                                                      : "");
    return true;
}

void ClientApp::change_asset_folder_at_login() {
    // Only on the idle login screen: no login, connection or zone holds what the old folder's files gave them.
    if (screen_ != Screen::Login || login_ || conn_ || asset_source_ == AssetFolderSource::Override ||
        !asset_folder_pick_requested(config_))
        return;
    drop_login_scene(); // the login scene's files are the old folder's
    log::info("asset folder: changing it ({} now)", game_.root().string());
    ui::AssetPickerView view;
    view.gamepad_enabled = gamepad_ && gamepad_->settings().enabled;
    view.reason = "Choose the asset folder to play with.";
    view.data_folder = platform::data_dir();
    view.recent = recent_asset_folders(config_);
    view.cancel = true;
    ui::set_picker_folder(view, game_.root().string());
    std::optional<std::filesystem::path> folder = display_.bind([&](auto& device) {
        return ui::run_asset_picker(window_, device, ui_, view);
    });
    if (view.recent != recent_asset_folders(config_)) config_.set("assets.recent", join_recent_folders(view.recent));
    if (view.window_closed) {
        config_.save(config_path_); // assets.pick stays: the picker shows at the next start
        quit_ = true;
        return;
    }
    request_asset_folder_pick(config_, false);
    if (!folder || same_folder(std::filesystem::absolute(*folder), game_.root())) {
        if (folder) remember_asset_folder(config_, *folder);
        config_.save(config_path_);
        refresh_game_folders();
        return;
    }
    switch_asset_folder(*folder);
}

bool ClientApp::switch_asset_folder(const std::filesystem::path& folder) {
    drop_login_scene();
    // The folder is remembered only once the game runs with it: one that went away after it was checked (removed,
    // unmounted) leaves assets.path naming the folder in use.
    bool ok = true;
    try {
        game_.set_base(folder);
    } catch (const std::exception& e) {
        log::error("asset folder: {}", e.what());
        ok = false;
    }
    if (ok) remember_asset_folder(config_, folder);
    config_.save(config_path_);
    if (ok) {
        log::info("asset folder {}", game_.root().string());
        apply_classic_folder(); // the classic folder's preferred files depend on the base being live
        reload_server_files();
    }
    refresh_game_folders();
    return ok;
}

void ClientApp::refresh_game_folders() {
    auto& folders = login_view_.game_folders;
    folders.clear();
    login_view_.game_folder_fixed = asset_source_ == AssetFolderSource::Override;
    if (!game_.has_base()) return;
    folders.push_back({game_.root().string(), is_live_asset_folder(game_), true});
    if (login_view_.game_folder_fixed) return;
    for (const std::string& recent : recent_asset_folders(config_)) {
        if (same_folder(recent, game_.root())) continue;
        AssetFolderCheck check = validate_asset_folder(std::filesystem::path(recent));
        folders.push_back({recent, check.live, check.ok});
    }
}

void ClientApp::apply_classic_folder() {
    apply_classic_asset_folder(game_, opts_, config_, asset_source_);
}

const std::vector<ui::FontFace>& ClientApp::font_faces() const {
    if (!font_faces_) {
        // Hailstone's own fonts/ first (Roboto), so its copy of a face the system also has is the one used; its
        // FontAwesome and Material Icons are icon fonts with no letters, so not faces to pick.
        auto dirs = ui::system_font_dirs();
        dirs.insert(dirs.begin(), platform::fonts_dir());
        font_faces_ = ui::scan_font_faces(dirs);
        const std::filesystem::path awesome = platform::fonts_dir() / "fontawesome-webfont.ttf";
        const std::filesystem::path material = platform::fonts_dir() / "MaterialIcons-Regular.ttf";
        std::erase_if(*font_faces_,
                      [&](const ui::FontFace& f) { return f.file == awesome || f.file == material; });
        log::info("fonts: {} faces in {} folders", font_faces_->size(), dirs.size());
    }
    return *font_faces_;
}

void ClientApp::apply_font_face() {
    std::string face = config_.get_string("ui.font_face", "");
    if (face.empty()) {
        ui_.set_font_face({}, {});
        return;
    }
    ui::FontFiles files = ui::find_font_family(font_faces(), face);
    if (files.regular.empty()) files.regular = files.bold; // a face with only a bold file
    if (files.regular.empty()) log::warn("fonts: no face \"{}\"; the default font stays", face);
    else {
        // As UTF-8: path::string() throws on Windows for a file name the ANSI code page cannot show.
        auto text = [](const std::filesystem::path& p) {
            const std::u8string u = p.u8string();
            return std::string(u.begin(), u.end());
        };
        log::info("fonts: {} ({}{})", face, text(files.regular), files.bold.empty() ? "" : ", " + text(files.bold));
    }
    ui_.set_font_face(files.regular, files.bold);
}

void ClientApp::apply_font_size() {
    const int percent = ui::clamp_font_size_percent(config_.get_int("ui.font_size", ui::kFontSizeDefault));
    ui_.set_text_scale(static_cast<float>(percent) / 100.0f);
}

void ClientApp::apply_accessibility() {
    const auto& old = game::accessibility();
    if (old.colour_vision != accessibility_.colour_vision || old.vision_chat != accessibility_.vision_chat ||
        old.vision_symbols != accessibility_.vision_symbols)
        core::ui_revision::bump(core::ui_revision::Source::Chat);
    game::set_accessibility(accessibility_);
    ui_.set_min_text_size(static_cast<float>(accessibility_.min_text_size));
}

void ClientApp::apply_plate_font() {
    ui::FontFiles files;
    if (!plate_style_.face.empty()) {
        files = ui::find_font_family(font_faces(), plate_style_.face);
        if (files.regular.empty()) files.regular = files.bold; // a face with only a bold file
        if (files.regular.empty()) log::warn("fonts: no face \"{}\" for the name plates; the UI's font stays", plate_style_.face);
    }
    ui_.set_plate_font(files.regular, files.bold, static_cast<float>(plate_style_.size), plate_style_.bold);
}

static_assert(LightTweaks{}.lamp_light_distance == static_cast<int>(render::kLampLightDistance));

LightTweaks ClientApp::light_tweaks() const {
    return {ambient_light_,       baked_lamp_light_,       lamp_light_distance_,  carried_light_,
            carried_light_reach_, carried_light_stacking_, infravision_strength_, ultravision_strength_};
}

void ClientApp::apply_light_tweaks(const LightTweaks& v) {
    // Through set_display_option, so each is held to its slider's range and saved as the slider saves it.
    set_display_option("ambient_light", v.ambient_light);
    set_display_option("baked_lamp_light", v.baked_lamp_light);
    set_display_option("lamp_light_distance", v.lamp_light_distance);
    set_display_option("carried_light", v.carried_light);
    set_display_option("carried_light_reach", v.carried_light_reach);
    set_display_option("carried_light_stacking", v.carried_light_stacking);
    set_display_option("infravision_strength", v.infravision_strength);
    set_display_option("ultravision_strength", v.ultravision_strength);
}

GrassTweaks ClientApp::grass_tweaks() const {
    const auto percent = [](float share) { return static_cast<int>(std::lround(share * 100.0f)); };
    GrassTweaks now = grass_fine_; // the finer ones
    now.density = grass_density_;
    now.full_distance = grass_full_distance_;
    now.slope_limit = grass_slope_limit_;
    now.slope_thickness = percent(lawn_look_.thicken);
    now.slope_fade = grass_slope_fade_;
    now.lean = percent(lawn_look_.lean);
    now.fill = percent(lawn_look_.fill);
    now.fill_angle = grass_fill_angle_;
    now.face = percent(lawn_look_.face);
    now.moss_height = grass_moss_height_;
    now.fade_amount = grass_fade_amount_;
    now.fade_length = grass_fade_length_;
    now.density_far = grass_density_far_;
    now.far_start = grass_far_start_;
    now.far_end = grass_far_end_;
    now.length = grass_length_;
    now.length_far = grass_length_far_;
    return now;
}

void ClientApp::apply_grass_tweaks(const GrassTweaks& v) {
    // As apply_light_tweaks: held to each slider's range and saved as it saves it.
    for (const auto& field : kGrassTweakFields) set_display_option(field.option, v.*field.value);
}

void ClientApp::choose_grass_tweaks(int entry) {
    const GrassTweaks now = grass_tweaks();
    const bool custom = grass_tweak_preset(now) == kGrassTweakPresets.size();
    if (entry >= 0 && static_cast<std::size_t>(entry) < kGrassTweakPresets.size()) {
        if (custom) config_.set("display.grass_custom", grass_tweaks_text(now));
        apply_grass_tweaks(kGrassTweakPresets[static_cast<std::size_t>(entry)].values);
        if (entry == 0) follow_default_grass(config_); // not its numbers of today
    } else if (!custom && entry >= 0) {
        // None kept yet: the preset stays until a slider is moved.
        if (const auto kept = parse_grass_tweaks(config_.get("display.grass_custom").value_or(""))) {
            apply_grass_tweaks(*kept);
            follow_default_grass(config_, true); // the sliders the player never moved
        }
    }
}

RestartLogin ClientApp::restart_login() const {
    RestartLogin login;
    login.server_id = server_profile_.id;
    login.account = login_view_.username;
    login.ticket = opts_.login_launch.token_requested;
    // As ui::pick_account finds it again: the account saved with Save password, where passwords can be saved. (Not
    // read from the keyring here: the Options window asks every frame.)
    for (const auto& account : login_view_.accounts)
        if (iequals(account.username, login.account))
            login.password_saved = account.save_password && ui::can_save_passwords(login_view_);
    if (screen_ == Screen::InGame && conn_) {
        login.character = conn_->character_name();
        login.world = char_view_.server_name;
    }
    return login;
}

bool ClientApp::restart_client() {
    // Only for what it is offered for: a renderer saved since the start, and not in a box set's window.
    if (opts_.box_child || video_option("renderer_restart").value_or(0) == 0) return false;
    const auto exe = platform::process_executable_path();
    if (!exe) {
        log::warn("Restart: this program's own file was not found");
        game_view_.chat.add(ui::ChatChannel::Error, "[Hailstone] Could not restart: start Hailstone again yourself.");
        return false;
    }
    const RestartLogin login = restart_login();
    flush_config(); // the new process reads the renderer from hailstone.ini
    std::string error;
    platform::ChildProcesses starter; // forgets it on the way out: it goes on running
    if (!starter.start(restart_args(*exe, login, opts_.game_dir, opts_.classic_dir), error)) {
        log::warn("Restart: could not start Hailstone again: {}", error);
        game_view_.chat.add(ui::ChatChannel::Error, "[Hailstone] Could not restart: " + error);
        return false;
    }
    const auto resume = restart_resume(login);
    log::info("Restart: Hailstone starts again with the renderer {} ({}); this one closes",
              config_.get_string("display.renderer", std::string(render::kDefaultRenderer)),
              resume == RestartResume::World ? "into the world as " + login.character
              : resume == RestartResume::CharacterSelect ? "at character select" : "at the login screen");
    quit_ = true;
    return true;
}

std::vector<std::string> ClientApp::option_choices(std::string_view name) const {
    if (name == "speech_voice") {
        speech_output_.start();
        return speech_output_.voices();
    }
    if (name.starts_with("speech_")) return chat_speech_.choices(name);
    std::vector<std::string> out;
    if (name == "cursor_hotkey") return {game::cursor_hotkey_label(accessibility_.cursor_hotkey)};
    if (name == "box_attachable") return ui::box_attachable_names(box_launch_view_);
    if (name == "renderer")
        for (const auto& entry : choice_.menu()) out.emplace_back(entry.label);
    // Light Tweaks (app/light_tweaks.h): each preset, then Custom (the sliders matching none).
    if (name == "light_tweaks") {
        for (const auto& p : kLightTweakPresets) out.emplace_back(p.name);
        out.emplace_back("Custom");
    }
    if (name == "grass_tweaks") {
        for (const auto& p : kGrassTweakPresets) out.emplace_back(p.name);
        out.emplace_back("Custom");
    }
    // Hailstone: the colour-vision modes (game/accessibility.h), in the option's order.
    if (name == "colour_vision")
        for (int i = 0; i < game::kColourVisionModes; ++i)
            out.emplace_back(game::colour_vision_label(static_cast<game::ColourVision>(i)));
    // The texture packs (display.texture_folder): "Off", then each folder of textures/.
    if (name == "texture_pack") {
        out.push_back("Off");
        for (auto& p : assets::texture_pack_names(platform::textures_dir())) out.push_back(std::move(p));
    }
    // The animation pack (display.animation_packs, one pack): "Off", then each folder of animations/.
    if (name == "animation_pack") {
        out.push_back("Off");
        for (auto& p : animation_pack_choices()) out.push_back(std::move(p));
    }
    // The scene behind character select (display.select_scene): Hailstone's, the original's, then each of select-scenes/.
    if (name == "select_scene") {
        out = {"Hailstone", "Original"};
        for (auto& p : select_scene_choices()) out.push_back(std::move(p));
    }
    // The Options window's font list (EnumerateSystemFonts): "Default" (the Arial-class font), then every family.
    if (name == "font_face") {
        out.push_back("Default");
        for (auto& f : ui::font_families(font_faces())) out.push_back(f);
    }
    // The Beep sound (/beep's, audio.beep_sound): the tone, then the short list (beep_sound_featured), then every
    // other sound file of the game folder (the packs' search).
    if (name == "beep_sound") return beep_choices();
    if (name == "beep_sound_featured") {
        const auto& all = beep_choices();
        return std::vector<std::string>(all.begin() + 1, all.begin() + 1 + static_cast<std::ptrdiff_t>(beep_featured_));
    }
    // The name plates' font list: "Same as UI", then every family.
    if (name == "plate_font_face") {
        out.push_back("Same as UI");
        for (auto& f : ui::font_families(font_faces())) out.push_back(f);
    }
    // The upscaler providers installed (render/upscaler_provider.h): the Upscaler choices after FSR 3.1
    // (display_option "upscaler" 4 on), each by its own name where the renderer has it or it runs, else by its folder's.
    if (name == "upscaler_providers") {
        const render::UpscalerProvider* running = display_.upscaler_provider();
        for (const auto& p : upscaler_providers()) {
            const auto own = std::ranges::find(built_in_upscalers(), p, &render::BuiltInUpscaler::name);
            out.push_back(own != built_in_upscalers().end()          ? own->label
                          : running && running->name() == p ? running->label()
                                                            : p);
        }
    }
    // The asset folder the game runs with (one entry; "asset_folder_pick" changes it on the login screen).
    if (name == "asset_folder") out.push_back(game_.root().string());
    if (name == "ui_name")
        for (const auto& p : ui_packs_) out.push_back(p.name);
    if (name == "ui_name_info") // each one's description and input, as "description\ninput"
        for (const auto& p : ui_packs_) out.push_back(p.description + "\n" + p.input);
    if (name == "resolution")
        for (const auto& m : window_.display_modes())
            out.push_back(m.refresh > 0.0f ? std::format("{} x {} ({:.0f} Hz)", m.width, m.height, m.refresh)
                                           : std::format("{} x {}", m.width, m.height));
    return out;
}

int ClientApp::shared_cache_disk_mib() const {
    const auto now = std::chrono::steady_clock::now();
    if (shared_cache_disk_at_ && now - *shared_cache_disk_at_ < std::chrono::seconds(2)) return shared_cache_disk_mib_;
    shared_cache_disk_at_ = now;
    const auto bytes = SharedFileCache::disk_bytes(shared_cache_dir());
    constexpr std::uint64_t kMib = std::uint64_t{1} << 20;
    shared_cache_disk_mib_ =
        bytes ? static_cast<int>(std::min<std::uint64_t>((*bytes + kMib - 1) / kMib, std::numeric_limits<int>::max()))
              : -1;
    return shared_cache_disk_mib_;
}

std::optional<int> ClientApp::option_value(std::string_view o) const {
    if (o == "speech_voice") return speech_output_.discovering() ? -2 : chat_speech_.voice_index(speech_output_.voices());
    if (o.starts_with("speech_")) return chat_speech_.option(o);
    if (o == "cursor_hotkey_capture") return cursor_hotkey_.capture_status();
    // Hailstone: the boxes this window can attach to now (their names the choices; set: attach to that one). A shown
    // box's group and raid windows are the box's, so they read and set it through the display's options.
    if (o == "box_attachable") {
        // (the value: how many can be attached to now; it changing sends the choices too)
        int n = 0;
        for (const auto& name : ui::box_attachable_names(box_launch_view_)) n += name.empty() ? 0 : 1;
        return n;
    }
    // Hailstone: the server's [qol] over the QoL tab's options (app/qol_policy.h): 0 while it turns one off.
    if (o == "login_character") return login_view_.show_character ? 1 : 0;
    if (auto blocked = app::qol_blocked_option(server_rules(), o)) return *blocked ? 1 : 0;
    if (app::qol_allowed(server_rules(), o) == false) return 0;
    if (auto v = group_indicator_options_.option(o)) return v;
    if (auto value = game::startup_option(config_, o)) return value;
    if (o == "hide_swarm_pet_deaths")
        return conn_ ? std::optional<int>(conn_->chat_filters().mode(game::kFilterSwarmPetDeath) == 1) : std::nullopt;
    if (o == "server_filter") return conn_ ? std::optional<int>(conn_->server_filter()) : std::nullopt;
    // The game options (game/client_options.h): the character's, so only with a connection.
    if (auto id = game::find_client_option(o)) return conn_ ? std::optional<int>(conn_->client_options().get(*id)) : std::nullopt;
    // The boxes of the character's own state (auto split, auto consent, show helm): once the profile is in.
    if (conn_)
        if (auto v = conn_->character_setting(o)) return v;
    // The pet window's PopupOnPet (COptionsWnd +0x250 shows CPetInfoWnd +0x765): the window keeps it in the UI ini.
    if (o == "pet_window_popup")
        return conn_ && ui_api_ ? ui_api_->window_setting("PetInfoWindow", "popup") : std::nullopt;
    if (auto d = display_option(o)) return d;
    if (auto v = video_option(o)) return v;
    if (auto i = iso_option(o)) return i;
    if (auto value = camera_fade_option(camera_fade_settings_, o)) return value;
    // Hailstone: the shared asset cache (app/shared_memory_options.h), hailstone.ini's, and what this run started with.
    if (auto v = app::shared_memory_option(config_, o)) return v;
    if (o == "shared_memory_now") return shared_cache_started_mib_ > 0 ? 1 : 0;
    if (o == "shared_memory_cache_mb_now") return shared_cache_started_mib_;
    if (o == "shared_memory_disk_mb") return shared_cache_disk_mib();
    // The hero's forge armour shown (game::kHeroForgeArmorFilters, the original Options Display page's nine):
    // its place in that list for the filter in force (game::hero_forge_armor_index; All when none fits).
    if (o == "hero_forge_armor") return game::hero_forge_armor_index(hero_forge_filter());
    if (o == "pc_names") return pc_names_ ? 1 : 0;
    // Hailstone: the player's own name over its head (game::NameSpriteSwitches), on by default.
    if (o == "own_name") return own_name_ ? 1 : 0;
    // Hailstone: a rider under an illusion still rides (game::WorldState::illusion_mounts), on by default.
    if (o == "illusion_mounts") return config_.get_bool("game.illusion_mounts", true) ? 1 : 0;
    // Hailstone: buff stacking passes over empty effect slots as EQEmu does (GameConnection::set_emu_stacking), on
    // by default.
    if (o == "emu_stacking") return config_.get_bool("game.emu_stacking", true) ? 1 : 0;
    // Hailstone: a proc's cast animation for a spell without one (game::spell_cast_animation), on by default.
    if (o == "cast_animation_fallback") return config_.get_bool("game.cast_animation_fallback", true) ? 1 : 0;
    // Hailstone: a fall under 1% of the maximum HP flinches (D01) rather than D03 (GameConnection::
    // set_fall_reaction_by_damage), on by default.
    if (o == "fall_reaction_by_damage") return config_.get_bool("game.fall_reaction_by_damage", true) ? 1 : 0;
    // Hailstone: an environmental hit's line ends with its damage (GameConnection::set_environment_damage_amounts),
    // off by default.
    if (o == "environment_damage_amounts") return config_.get_bool("game.environment_damage_amounts", false) ? 1 : 0;
    // Hailstone: auto-inventory tops up pack stacks before an empty worn slot (GameConnection::set_pack_stacks_first),
    // on by default; off is RoF2's order.
    if (o == "pack_stacks_first") return config_.get_bool("game.pack_stacks_first", true) ? 1 : 0;
    // Hailstone: a slot click may put down or swap while casting (GameConnection::set_cast_put_down), on by default;
    // off is RoF2's, every slot click does nothing during the cast.
    if (o == "cast_put_down") return config_.get_bool("game.cast_put_down", true) ? 1 : 0;
    // Hailstone: hot buttons that cannot cast, use an item or a skill are pressed while casting
    // (GameConnection::set_buttons_while_casting), on by default; off is RoF2's, every hot button is refused.
    if (o == "buttons_while_casting") return config_.get_bool("game.buttons_while_casting", true) ? 1 : 0;
    // Hailstone: a cast the server never answers is let go after its cast time and recovery
    // (GameConnection::set_cast_reply_timeout), on by default; off is RoF2's, the gems stay locked until a zone.
    if (o == "cast_reply_timeout") return config_.get_bool("game.cast_reply_timeout", true) ? 1 : 0;
    // Hailstone: the right-click menu on other players (game::opens_player_menu), on by default.
    if (o == "player_menu") return player_menu_ ? 1 : 0;
    if (o == "right_click_consider") return right_click_consider_ ? 1 : 0;
    if (o == "right_click_corpse_consider") return right_click_corpse_consider_ ? 1 : 0;
    if (o == "beep_sound") {
        // Its place in option_choices("beep_sound"): 0 the tone, -1 a sound this game folder does not have.
        const std::string sound = config_.get_string("audio.beep_sound", "");
        if (sound.empty()) return 0;
        const auto& choices = beep_choices();
        for (std::size_t i = 1; i < choices.size(); ++i)
            if (game::same_no_case(choices[i], sound)) return static_cast<int>(i);
        return -1;
    }
    if (o == "font_size") return ui::clamp_font_size_percent(config_.get_int("ui.font_size", ui::kFontSizeDefault));
    if (o == "font_face") {
        // The face's place in option_choices("font_face"): 0 the default, -1 one not in the list.
        std::string face = config_.get_string("ui.font_face", "");
        if (face.empty()) return 0;
        auto choices = option_choices("font_face");
        for (std::size_t i = 1; i < choices.size(); ++i)
            if (game::same_no_case(choices[i], face)) return static_cast<int>(i);
        return -1;
    }
    // The story window's eqclient.ini [News] LastRead (a file time) and Automatic, here hailstone.ini news.*.
    if (o == "news_last_read") return config_.get_int("news.last_read", 0);
    if (o == "news_automatic") return config_.get_bool("news.automatic", false) ? 1 : 0;
    if (o == "npc_names") return npc_names_ ? 1 : 0;
    // Hailstone: NPC names in their consider colour, on by default (draw_nameplates).
    if (o == "con_name_colour") return con_name_colour_ ? 1 : 0;
    // Hailstone: "[Name]" for invisibility versus undead the client knows of, off by default (name_invisibility).
    if (o == "show_invis_undead") return show_invis_undead_ ? 1 : 0;
    // Hailstone: the item comparison in the item tooltips and displays (docs/item-compare.md), and its verdict; on by
    // default. Read by the UI packs only.
    if (o == "item_compare") return config_.get_bool("items.compare", true) ? 1 : 0;
    if (o == "item_compare_verdict") return config_.get_bool("items.compare_verdict", true) ? 1 : 0;
    if (o == "item_show_id") return config_.get_bool("items.show_id", true) ? 1 : 0;
    // Hailstone: the target's name on a dark plate edged in its colour with a bobbing marker (draw_nameplates), on by default.
    if (o == "target_plate_highlight") return target_plate_highlight_ ? 1 : 0;
    // Hailstone: names a nearer name covers fade (draw_nameplates), on by default.
    if (o == "plate_overlap_fade") return plate_overlap_fade_ ? 1 : 0;
    // Hailstone: models turn their heads to whom they look at (render/head_look.h), on by default.
    if (o == "head_tracking") return head_tracking_ ? 1 : 0;
    // Hailstone: NPCs look at the player near them (render::HeadLookNear), on by default.
    if (o == "npc_looks") return npc_looks_ ? 1 : 0;
    // Hailstone: the target's name is not hidden by walls (draw_nameplates), off by default.
    if (o == "target_plate_through_walls") return target_plate_through_walls_ ? 1 : 0;
    // Hailstone: the name plates' text (game/nameplate_style.h); the face is its place in
    // option_choices("plate_font_face"), 0 the UI's, -1 one not in the list.
    if (auto v = game::plate_style_option(plate_style_, o)) return v;
    // Hailstone: the QoL tab's own switches (game/qol_options.h), and its rows over /mapfilter's filters
    // (mq/map_filter.h): qol_map_npcs, qol_map_target_line, and qol_map_held (read only) while they draw nothing.
    if (auto v = game::qol_option(qol_, o)) return v;
    if (automation_) {
        const auto& filters = automation_->map_filters();
        if (o == "qol_map_npcs") return mq::map_npcs_con_on(filters) ? 1 : 0;
        if (o == "qol_map_target_line") return mq::map_target_line_on(filters) ? 1 : 0;
        if (o == "qol_map_held") return mq::map_filters_held(filters) ? 1 : 0;
    }
    // Hailstone's shared presentation settings (game/accessibility.h).
    if (auto v = game::accessibility_option(accessibility_, o)) return v;
    if (o == "plate_font_face") {
        if (plate_style_.face.empty()) return 0;
        auto choices = option_choices("plate_font_face");
        for (std::size_t i = 1; i < choices.size(); ++i)
            if (game::same_no_case(choices[i], plate_style_.face)) return static_cast<int>(i);
        return -1;
    }
    // Hailstone: the hot button states the original leaves out (game/hot_button_state.h), on by default.
    if (o == "hotbutton_extras") return config_.get_bool("ui.hotbutton_extras", true) ? 1 : 0;
    // Hailstone: the layout copy window offered at a character's first entry (app/lua_ui_layout.cpp), on by default.
    if (o == "offer_layout_copy") return config_.get_bool("ui.offer_layout_copy", true) ? 1 : 0;
    // Hailstone: Tab's NPC cycle leaves out players' pets and mercenaries (game/targeting.h), on by default.
    if (o == "tab_skip_pets") return config_.get_bool("target.skip_pets", true) ? 1 : 0;
    // Keep the original line-of-sight key and script option so existing preferences still apply.
    if (o == "tab_line_of_sight" || o == "tab_target_through_walls") {
        const bool require_line_of_sight = config_.get_bool("target.line_of_sight", true);
        return o == "tab_line_of_sight" ? require_line_of_sight : !require_line_of_sight;
    }
    if (o == "tab_target_offscreen") return config_.get_bool("target.offscreen", false) ? 1 : 0;
    // Hailstone: a book spell dropped on a gem that holds another spell memorizes over it (app/lua_ui_spellbook.cpp
    // gem_takes_book_spell), on by default; off, the gem refuses it as the original's does.
    if (o == "replace_gem_spell") return config_.get_bool("spells.replace_gem", true) ? 1 : 0;
    // Hailstone: auto attack stays on past the target's death while the extended target list holds a spawn
    // (net::GameConnection::set_attack_until_xtarget_clear), off by default.
    if (o == "attack_until_xtarget_clear") return config_.get_bool("combat.attack_until_xtarget_clear", false) ? 1 : 0;
    // Hailstone: with no target, an NPC that attacks the player becomes the target
    // (net::GameConnection::set_auto_target_xtarget), on by default.
    if (o == "auto_target_xtarget") return config_.get_bool("combat.auto_target_xtarget", true) ? 1 : 0;
    // Hailstone: off, the attack key and buttons leave the player's heading alone; on (the default) they turn the
    // player to the target as the original does (net::GameConnection::set_face_on_attack).
    if (o == "face_on_attack") return config_.get_bool("combat.face_on_attack", true) ? 1 : 0;
    if (o == "red_con_attack_guard") return config_.get_bool("combat.red_con_attack_guard", false) ? 1 : 0;
    if (o == "temporary_item_warning") return config_.get_bool("game.temporary_item_warning", true) ? 1 : 0;
    // Hailstone: a camp logs out at once unless the server blocks it (app/fast_camp_option.h), off by default.
    if (auto v = app::fast_camp_option(config_, conn_.get(), o)) return v;
    if (o == "clip_plane") return opts_.clip_plane;
    if (o == "max_camera_distance") return static_cast<int>(std::lround(max_camera_distance_));
    if (o == "shoulder_offset") return shoulder_offset_;
    if (o == "mouse_invert_y") return mouse_invert_y_ ? 1 : 0;
    if (o == "mouse_wheel_zoom") return mouse_wheel_zoom_ ? 1 : 0;
    if (o == "mouse_sensitivity") return mouse_sensitivity_;
    if (o.starts_with("gamepad_") && gamepad_)
        if (float scale = gamepad_option_scale(o.substr(8)); scale > 0.0f)
            if (auto v = gamepad_->setting(o.substr(8))) return static_cast<int>(std::lround(*v * scale));
    // 1: the asset-folder picker shows on the login screen, or at the next start (assets.pick); 1: this start's
    // folder came from --game-dir or EQ_GAME_DIR, which the picker does not change.
    if (o == "asset_folder_pick") return asset_folder_pick_requested(config_) ? 1 : 0;
    // The texture pack: its index in option_choices("texture_pack") (0 off; -1 a folder given by path, or a missing
    // one). Hailstone Texture Studio (projecthailstone/hailstone-texstudio, the tool add-on "texstudio",
    // docs/addons.md): 1 when it is installed (setting it starts it), 0 when it is not.
    if (o == "texture_pack")
        return assets::texture_pack_choice(config_.get_string("display.texture_folder", ""),
                                           assets::texture_pack_names(platform::textures_dir()));
    // 0 not installed, 1 installed and on, 2 installed and switched off in Add-ons (its button says so).
    if (o == "texture_studio")
        return !texture_studio_installed() ? 0 : addon_switches_.off(AddonKind::Tool, kTextureStudio) ? 2 : 1;
    // The animation pack: its index in option_choices("animation_pack") (0 off; -1 several packs, a path or a missing
    // folder, which only hailstone.ini can name).
    if (o == "animation_pack") {
        // A pack switched off shows as Off: it is not offered, and loads nothing while the saved setting keeps it.
        const auto saved = config_.get_string("display.animation_packs", "");
        const auto folders = assets::animation_pack_setting(saved, platform::animations_dir());
        if (folders.size() == 1 && animation_pack_switched_off(folders[0])) return 0;
        return assets::animation_pack_choice(saved, animation_pack_choices());
    }
    // The scene behind character select: its index in option_choices("select_scene") (-1 one that is not there).
    if (o == "select_scene") {
        // As a pack: a scene switched off shows as Hailstone's, which loads in its place.
        const auto saved = config_.get_string("display.select_scene", "");
        if (addon_switches_.off(AddonKind::Scene, saved)) return 0;
        return assets::select_scene_choice(saved, select_scene_choices());
    }
    if (o == "asset_folder_override") return asset_source_ == AssetFolderSource::Override ? 1 : 0;
    audio::AudioSettings s = audio_ ? audio_->settings() : audio::load_audio_settings(config_);
    if (o == "master") return s.master;
    if (o == "music") return s.music;
    if (o == "effects") return s.effects;
    if (o == "npc_hits") return s.npc_hits;
    // Hailstone: the Individual Sounds volumes (audio/individual_sounds.h).
    if (const audio::IndividualSound* sound = audio::find_individual_sound(o)) return s.individual[sound->group];
    if (o == "realism") return s.realism;
    if (o == "environment") return s.environment ? 1 : 0;
    if (o == "combat_music") return s.combat_music ? 1 : 0;
    if (o == "mute") return s.mute ? 1 : 0;
    if (o == "mute_in_background") return s.mute_in_background ? 1 : 0;
    if (o == "reverb") return s.reverb ? 1 : 0;
    if (o == "reverse_sound") return s.reverse_sound ? 1 : 0;
    return std::nullopt;
}

void ClientApp::save_chat_speech() {
    chat_speech_.store(config_);
    save_config_soon();
}

void ClientApp::speak_chat(std::string text) {
    const int voice = chat_speech_.voice_index(speech_output_.voices());
    speech_output_.speak(std::move(text), voice, chat_speech_.speed, chat_speech_.volume);
}

void ClientApp::set_option_value(std::string_view o, int v) {
    if (o.starts_with("speech_")) {
        if (o == "speech_test" || o == "speech_stop") {
            speech_output_.stop();
            if (o == "speech_test" && v) speak_chat("Chat text-to-speech is ready.");
            return;
        }
        if (set_chat_speech_option(chat_speech_, speech_output_, o, v)) save_chat_speech();
        return;
    }
    if (o == "cursor_hotkey_capture") {
        cursor_hotkey_.request_capture(accessibility_.find_cursor ? v : 0);
        return;
    }
    if (o == "box_attachable") {
        // Attach to launch row v, when it can be attached to now (checked again here: a box's list may be a little
        // late), as the Box Set window's Attach: run at the next update_box_launch, never inside the call that asked.
        if (v < 0 || v >= static_cast<int>(box_launch_view_.rows.size())) return;
        if (ui::box_attach_row(box_launch_view_, box_launch_view_.rows[static_cast<std::size_t>(v)].character) != v) {
            log::info("box: {} cannot be attached to now",
                      box_launch_view_.rows[static_cast<std::size_t>(v)].character);
            return;
        }
        hsbox_actions_.emplace_back(ui::BoxLaunchAction::Focus, v);
        return;
    }
    if (o == "login_character") {
        login_view_.show_character = v != 0;
        config_.set_bool("login.show_character", login_view_.show_character);
        save_config_soon();
        return;
    }
    // A QoL option the server turns off keeps the player's choice for other servers; *_blocked cannot be set.
    if (app::qol_blocked_option(server_rules(), o) || app::qol_allowed(server_rules(), o) == false) return;
    if (group_indicator_options_.set(config_, o, v)) {
        save_config_soon();
        return;
    }
    if (game::set_startup_option(config_, o, v)) {
        save_config_soon();
        return;
    }
    if (o == "hide_swarm_pet_deaths") {
        if (conn_) conn_->change_chat_filter(game::kFilterSwarmPetDeath, v != 0 ? 1 : 0);
        return;
    }
    if (o == "server_filter") {
        if (conn_) conn_->change_server_filter(v != 0);
        return;
    }
    if (auto id = game::find_client_option(o)) {
        if (conn_) conn_->change_client_option(*id, v);
        return;
    }
    if (conn_ && conn_->set_character_setting(o, v)) return;
    if (o == "pet_window_popup") {
        // GeneralPageWndNotification's +0x250: CPetInfoWnd::SetShowOnSummon (only with a pet window).
        if (ui_api_) ui_api_->set_window_setting("PetInfoWindow", "popup", v);
        return;
    }
    if (set_display_option(o, v) || set_video_option(o, v) || set_iso_option(o, v)) return;
    if (set_camera_fade_option(camera_fade_settings_, config_, o, v)) {
        save_config_soon();
        return;
    }
    if (app::set_shared_memory_option(config_, o, v)) { // at the next start
        save_config_soon();
        return;
    }
    if (o == "beep_sound") { // kept by name, so another game folder's list does not move it
        const auto& choices = beep_choices();
        if (v < 0 || v >= static_cast<int>(choices.size())) return;
        config_.set("audio.beep_sound", v == 0 ? std::string() : choices[static_cast<std::size_t>(v)]);
        save_config_soon();
        return;
    }
    if (o == "font_face") {
        // GeneralPageWndNotification's font button: the face set and saved (Fonts / Font.<set>.0).
        auto choices = option_choices("font_face");
        if (v < 0 || v >= static_cast<int>(choices.size())) return;
        config_.set("ui.font_face", v == 0 ? std::string() : choices[static_cast<std::size_t>(v)]);
        save_config_soon();
        apply_font_face();
        return;
    }
    if (o == "font_size") {
        config_.set_int("ui.font_size", ui::clamp_font_size_percent(v));
        save_config_soon();
        apply_font_size();
        return;
    }
    if (o == "offer_layout_copy") {
        config_.set_bool("ui.offer_layout_copy", v != 0);
        save_config_soon();
        return;
    }
    if (o == "hotbutton_extras") {
        config_.set_bool("ui.hotbutton_extras", v != 0);
        save_config_soon();
        return;
    }
    if (o == "tab_skip_pets") {
        config_.set_bool("target.skip_pets", v != 0);
        save_config_soon();
        return;
    }
    if (o == "tab_line_of_sight" || o == "tab_target_through_walls") {
        const bool require_line_of_sight = o == "tab_line_of_sight" ? v != 0 : v == 0;
        config_.set_bool("target.line_of_sight", require_line_of_sight);
        save_config_soon();
        return;
    }
    if (o == "tab_target_offscreen") {
        config_.set_bool("target.offscreen", v != 0);
        save_config_soon();
        return;
    }
    if (o == "replace_gem_spell") {
        config_.set_bool("spells.replace_gem", v != 0);
        save_config_soon();
        return;
    }
    if (o == "attack_until_xtarget_clear") {
        config_.set_bool("combat.attack_until_xtarget_clear", v != 0);
        save_config_soon();
        if (conn_) conn_->set_attack_until_xtarget_clear(v != 0);
        return;
    }
    if (o == "auto_target_xtarget") {
        config_.set_bool("combat.auto_target_xtarget", v != 0);
        save_config_soon();
        if (conn_) conn_->set_auto_target_xtarget(v != 0);
        return;
    }
    if (o == "face_on_attack") {
        config_.set_bool("combat.face_on_attack", v != 0);
        save_config_soon();
        if (conn_) conn_->set_face_on_attack(v != 0);
        return;
    }
    if (o == "red_con_attack_guard") {
        config_.set_bool("combat.red_con_attack_guard", v != 0);
        save_config_soon();
        return;
    }
    if (o == "temporary_item_warning") {
        config_.set_bool("game.temporary_item_warning", v != 0);
        save_config_soon();
        return;
    }
    if (app::set_fast_camp_option(config_, conn_.get(), o, v)) {
        save_config_soon();
        return;
    }
    if (o == "news_last_read" || o == "news_automatic") {
        if (o == "news_last_read") config_.set_int("news.last_read", v);
        else config_.set_bool("news.automatic", v != 0);
        save_config_soon();
        return;
    }
    if (o == "item_compare" || o == "item_compare_verdict") {
        config_.set_bool(o == "item_compare" ? "items.compare" : "items.compare_verdict", v != 0);
        save_config_soon();
        return;
    }
    if (o == "item_show_id") {
        config_.set_bool("items.show_id", v != 0);
        save_config_soon();
        return;
    }
    if (o == "con_name_colour") {
        con_name_colour_ = v != 0;
        config_.set_bool("display.con_name_colour", v != 0);
        save_config_soon();
        return;
    }
    if (o == "show_invis_undead") {
        show_invis_undead_ = v != 0;
        config_.set_bool("display.show_invis_undead", show_invis_undead_);
        save_config_soon();
        return;
    }
    if (o == "plate_overlap_fade") {
        plate_overlap_fade_ = v != 0;
        config_.set_bool("display.plate_overlap_fade", v != 0);
        save_config_soon();
        return;
    }
    if (o == "head_tracking") {
        head_tracking_ = v != 0;
        config_.set_bool("display.head_tracking", v != 0);
        save_config_soon();
        return;
    }
    if (o == "npc_looks") {
        npc_looks_ = v != 0;
        config_.set_bool("display.npc_looks", v != 0);
        save_config_soon();
        return;
    }
    if (o == "target_plate_through_walls") {
        target_plate_through_walls_ = v != 0;
        config_.set_bool("display.target_plate_through_walls", v != 0);
        save_config_soon();
        return;
    }
    if (o == "plate_font_face") {
        auto choices = option_choices("plate_font_face");
        if (v < 0 || v >= static_cast<int>(choices.size())) return;
        plate_style_.face = v == 0 ? std::string() : choices[static_cast<std::size_t>(v)];
    }
    if (o == "plate_font_face" || game::set_plate_style_option(plate_style_, o, v)) {
        game::store_plate_style(plate_style_, config_);
        save_config_soon();
        if (o != "plate_full_names") apply_plate_font();
        return;
    }
    if (game::set_qol_option(qol_, o, v)) {
        game::store_qol_options(qol_, config_);
        save_config_soon();
        return;
    }
    if (automation_ && (o == "qol_map_npcs" || o == "qol_map_target_line")) {
        auto& filters = automation_->map_filters(); // saved into config_ by MapFilters itself
        if (o == "qol_map_npcs") mq::set_map_npcs_con(filters, v != 0);
        else mq::set_map_target_line(filters, v != 0);
        save_config_soon();
        return;
    }
    if (game::set_accessibility_option(accessibility_, o, v)) {
        if (!accessibility_.find_cursor || o == "cursor_hotkey") cursor_hotkey_.request_capture(0);
        game::store_accessibility(accessibility_, config_);
        save_config_soon();
        apply_accessibility();
        return;
    }
    if (o == "target_plate_highlight") {
        target_plate_highlight_ = v != 0;
        config_.set_bool("display.target_plate_highlight", v != 0);
        save_config_soon();
        return;
    }
    if (o == "hero_forge_armor") {
        if (v < 0 || v >= game::kHeroForgeArmorFilterCount) return;
        config_.set_int("display.hero_forge_filter",
                        static_cast<int>(game::kHeroForgeArmorFilters[static_cast<std::size_t>(v)]));
        save_config_soon();
        apply_hero_forge_filter();
        return;
    }
    if (o == "pc_names" || o == "npc_names") {
        (o == "pc_names" ? pc_names_ : npc_names_) = v != 0;
        config_.set_bool(o == "pc_names" ? "display.pc_names" : "display.npc_names", v != 0);
        save_config_soon();
        return;
    }
    if (o == "own_name") {
        own_name_ = v != 0;
        config_.set_bool("display.own_name", own_name_);
        save_config_soon();
        return;
    }
    if (o == "illusion_mounts") {
        config_.set_bool("game.illusion_mounts", v != 0);
        save_config_soon();
        if (conn_) conn_->set_illusion_mounts(v != 0);
        return;
    }
    if (o == "emu_stacking") {
        config_.set_bool("game.emu_stacking", v != 0);
        config_.save(config_path_);
        if (conn_) conn_->set_emu_stacking(v != 0);
        return;
    }
    if (o == "cast_animation_fallback") {
        config_.set_bool("game.cast_animation_fallback", v != 0);
        save_config_soon();
        if (conn_) conn_->set_cast_animation_fallback(v != 0);
        return;
    }
    if (o == "fall_reaction_by_damage") {
        config_.set_bool("game.fall_reaction_by_damage", v != 0);
        save_config_soon();
        if (conn_) conn_->set_fall_reaction_by_damage(v != 0);
        return;
    }
    if (o == "environment_damage_amounts") {
        config_.set_bool("game.environment_damage_amounts", v != 0);
        save_config_soon();
        if (conn_) conn_->set_environment_damage_amounts(v != 0);
        return;
    }
    if (o == "pack_stacks_first") {
        config_.set_bool("game.pack_stacks_first", v != 0);
        save_config_soon();
        if (conn_) conn_->set_pack_stacks_first(v != 0);
        return;
    }
    if (o == "cast_put_down") {
        config_.set_bool("game.cast_put_down", v != 0);
        save_config_soon();
        if (conn_) conn_->set_cast_put_down(v != 0);
        return;
    }
    if (o == "buttons_while_casting") {
        config_.set_bool("game.buttons_while_casting", v != 0);
        save_config_soon();
        if (conn_) conn_->set_buttons_while_casting(v != 0);
        return;
    }
    if (o == "cast_reply_timeout") {
        config_.set_bool("game.cast_reply_timeout", v != 0);
        save_config_soon();
        if (conn_) conn_->set_cast_reply_timeout(v != 0);
        return;
    }
    if (o == "player_menu") {
        player_menu_ = v != 0;
        config_.set_bool("mouse.player_menu", player_menu_);
        save_config_soon();
        return;
    }
    if (o == "right_click_consider") {
        right_click_consider_ = v != 0;
        config_.set_bool("mouse.right_click_consider", right_click_consider_);
        save_config_soon();
        return;
    }
    if (o == "right_click_corpse_consider") {
        right_click_corpse_consider_ = v != 0;
        config_.set_bool("mouse.right_click_corpse_consider", right_click_corpse_consider_);
        save_config_soon();
        return;
    }
    if (o == "mouse_invert_y" || o == "mouse_wheel_zoom") {
        (o == "mouse_invert_y" ? mouse_invert_y_ : mouse_wheel_zoom_) = v != 0;
        config_.set_bool(o == "mouse_invert_y" ? "mouse.invert_y" : "mouse.wheel_zoom", v != 0);
        save_config_soon();
        return;
    }
    if (o == "mouse_sensitivity") {
        mouse_sensitivity_ = std::clamp(v, 0, 20);
        config_.set("mouse.sensitivity", std::to_string(mouse_sensitivity_));
        save_config_soon();
        return;
    }
    if (o.starts_with("gamepad_") && gamepad_)
        if (float scale = gamepad_option_scale(o.substr(8)); scale > 0.0f) {
            gamepad_->set_setting(o.substr(8), static_cast<float>(v) / scale); // saved by Gamepad
            return;
        }
    if (o == "asset_folder_pick") {
        request_asset_folder_pick(config_, v != 0);
        save_config_soon();
        return;
    }
    if (o == "texture_pack") {
        // From the next start (or the character's next zone-in, with its own settings): textures already loaded
        // stay as they are, so the pack changes where the folder is indexed (apply_settings).
        auto value = assets::texture_pack_value(v, assets::texture_pack_names(platform::textures_dir()));
        if (!value) return;
        config_.set("display.texture_folder", *value);
        save_config_soon();
        log::info("texture pack: {} (from the next start)", value->empty() ? "default" : *value);
        return;
    }
    if (o == "animation_pack") {
        // At once: the models already built read the packs again on the file thread (as /debug_anipack reload),
        // and each animation changes as it next starts; models built later take the new pack as they load.
        auto value = assets::animation_pack_value(v, animation_pack_choices());
        if (!value) return;
        config_.set("display.animation_packs", *value);
        save_config_soon();
        apply_animation_packs();
        anipack_reload_wanted_ = true;
        log::info("animation pack: {}", *value);
        return;
    }
    if (o == "select_scene") {
        auto value = assets::select_scene_value(v, select_scene_choices());
        if (!value) return;
        config_.set("display.select_scene", *value);
        save_config_soon();
        select_scene_changed_ = true;
        log::info("character select scene: {}", *value);
        return;
    }
    if (o == "texture_studio") {
        if (v == 0) return;
        std::string error;
        if (!start_texture_studio(&error)) log::warn("{}", error);
        return;
    }
    if (o == "clip_plane") {
        // ClipPlane and CDisplay::SetYon: the view distance follows at once.
        opts_.clip_plane = std::clamp(v, 0, 20);
        view_ = game::compute_view_distance(zone_fog_, opts_.clip_plane);
        config_.set("display.clip_plane", std::to_string(opts_.clip_plane));
        save_config_soon();
        return;
    }
    if (o == "max_camera_distance") {
        // Hailstone: how far the mouse wheel zooms out; a camera already farther comes in to it.
        int units = std::clamp(v, kMinCameraZoomSetting, kMaxCameraZoomSetting);
        max_camera_distance_ = static_cast<float>(units);
        camera_selection_.set_zoom(std::min(camera_distance_, max_camera_distance_));
        config_.set_int("display.max_camera_distance", units);
        save_config_soon();
        return;
    }
    if (o == "shoulder_offset") {
        apply_shoulder_offset(v);
        config_.set_int("display.shoulder_offset", shoulder_offset_);
        save_config_soon();
        return;
    }
    audio::AudioSettings s = audio_ ? audio_->settings() : audio::load_audio_settings(config_);
    int percent = std::clamp(v, 0, 100);
    if (o == "master") s.master = percent;
    else if (o == "music") s.music = percent;
    else if (o == "effects") s.effects = percent;
    else if (o == "npc_hits") s.npc_hits = percent;
    else if (const audio::IndividualSound* sound = audio::find_individual_sound(o)) s.individual[sound->group] = percent;
    else if (o == "realism") s.realism = percent;
    else if (o == "environment") s.environment = v != 0;
    else if (o == "combat_music") s.combat_music = v != 0;
    else if (o == "mute") s.mute = v != 0;
    else if (o == "mute_in_background") s.mute_in_background = v != 0;
    else if (o == "reverb") s.reverb = v != 0;
    else if (o == "reverse_sound") s.reverse_sound = v != 0;
    else return;
    if (audio_) audio_->set_settings(s);
    audio::store_audio_settings(s, config_);
    save_config_soon();
}

render::GpuProfile ClientApp::graphics_profile() const {
    render::GpuProfile gpu = display_.gpu_profile();
    gpu.cpu_threads = std::thread::hardware_concurrency();
    return gpu;
}

void ClientApp::detect_graphics_at_first_start() {
    // Only the Vulkan module reports the device's memory and feature profile. Keep a first
    // portable launch from saving the lowest quality tier for a later Vulkan start.
    if (display_.portable() || config_.get(render::kGraphicsTierKey)) return;
    const render::GpuProfile gpu = graphics_profile();
    const std::optional<render::GraphicsTier> applied = render::first_start_graphics(config_, gpu);
    log::info("graphics: {} ({} MiB of its own memory, {} CPU threads) is {}{}", gpu.name, gpu.device_local_bytes >> 20,
              gpu.cpu_threads, render::graphics_tier_name(render::detect_graphics_tier(gpu)),
              applied ? ": its settings applied (a new install)" : "; the settings already there are kept");
    config_.save(config_path_);
}

void ClientApp::apply_shoulder_offset(int value) {
    shoulder_offset_ = std::clamp(value, 0, game::kMaxShoulderOffset);
    if (shoulder_offset_ == 0 && game::is_shoulder_camera(camera_type_)) set_view(true);
}

void ClientApp::apply_settings() {
    find_trail_style_ = game::normalize_find_trail_style(config_.get_int("display.find_trail_style", 0));
    // display.lighting = modern (docs/graphics.md) | smooth (the classic, per pixel) | classic (the original's look);
    // /lighting switches.
    lighting_mode_ = render::parse_lighting_mode(config_.get_string("display.lighting", "modern"))
                         .value_or(render::LightingMode::Modern);
    apply_scene_options();
    // display.view_distance: the modern mode draws this many times further than the original (render::modern_view).
    view_distance_ = std::strtof(config_.get_string("display.view_distance", "2.5").c_str(), nullptr);
    const auto asset_settings = login_asset_settings(config_, addon_switches_, opts_);
    // The early worker already has these settings. A change must wait for it before touching the asset globals,
    // even if a previous frame dropped the job (the drop itself does not wait).
    if (login_startup_.asset_settings != asset_settings) {
        login_scene_prep_.wait_ended();
        if (login_scene_preparing_) drop_login_scene();
        login_startup_.early_prepared = false;
        login_scene_early_job_ = false;
        apply_login_asset_settings(config_, asset_settings, settings_applied_ || login_startup_.asset_settings.has_value());
        login_startup_.asset_settings = asset_settings;
    }
    pc_names_ = config_.get_bool("display.pc_names", true);
    npc_names_ = config_.get_bool("display.npc_names", true);
    con_name_colour_ = config_.get_bool("display.con_name_colour", true);
    show_invis_undead_ = config_.get_bool("display.show_invis_undead", false);
    target_plate_highlight_ = config_.get_bool("display.target_plate_highlight", true);
    plate_overlap_fade_ = config_.get_bool("display.plate_overlap_fade", true);
    head_tracking_ = config_.get_bool("display.head_tracking", true);
    npc_looks_ = config_.get_bool("display.npc_looks", true);
    target_plate_through_walls_ = config_.get_bool("display.target_plate_through_walls", false);
    group_indicator_options_ = GroupIndicatorOptions::load(config_);
    own_name_ = config_.get_bool("display.own_name", true);
    player_menu_ = config_.get_bool("mouse.player_menu", true);
    right_click_consider_ = config_.get_bool("mouse.right_click_consider", true);
    right_click_corpse_consider_ = config_.get_bool("mouse.right_click_corpse_consider", true);
    // CEverQuest's constructor: ShowNamesLevel 0..6, anything else 4; ShowSpellEffects 0 / 1, else 1.
    show_names_ = config_.get_int("display.show_names", 4);
    if (show_names_ < 0 || show_names_ > 6) show_names_ = 4;
    spell_effects_ = config_.get_bool("display.spell_effects", true);
    grass_ = config_.get_bool("display.grass", true);
    night_life_amount_ = std::clamp(config_.get_int("display.night_life", 100), 0, render::kMaxNightLife);
    flora_reach_ = std::clamp(static_cast<float>(config_.get_int("display.flora_distance", static_cast<int>(render::kFloraReach))),
                              render::kFloraReach, render::kMaxFloraReach);
    // What is not saved is the Default preset's (app/grass_tweaks.h), but for a Low or Medium computer's own.
    const bool had_grass_end = config_.get("display.grass_far_end").has_value();
    render::complete_tier_grass(config_);
    // Only in a character's file: hailstone.ini's mark would be copied into the files of characters not yet looked at.
    if (!config_.character_path().empty()) keep_grass_reach(config_, had_grass_end);
    constexpr GrassTweaks grass;
    grass_density_ = render::grass_density_percent(config_.get_int("display.grass_density", grass.density));
    grass_density_far_ = render::grass_far_density_percent(config_.get_int("display.grass_density_far", grass.density_far));
    lawn_look_ = {.lean = static_cast<float>(grass.lean) / 100.0f,
                  .thicken = static_cast<float>(grass.slope_thickness) / 100.0f,
                  .face = static_cast<float>(grass.face) / 100.0f,
                  .fill = static_cast<float>(grass.fill) / 100.0f};
    for (const auto name : render::kLawnLookOptions) {
        const auto o = render::lawn_look_option(name, lawn_look_);
        const int percent = config_.get_int("display." + std::string(name), static_cast<int>(std::lround(*o.share * 100.0f)));
        *o.share = std::clamp(static_cast<float>(percent) / 100.0f, o.least, o.most);
    }
    grass_slope_limit_ = assets::flora_slope_limit(config_.get_int("display.grass_slope_limit", grass.slope_limit));
    grass_fade_amount_ = render::grass_fade_percent(config_.get_int("display.grass_fade_amount", grass.fade_amount));
    grass_fade_length_ = render::grass_fade_percent(config_.get_int("display.grass_fade_length", grass.fade_length));
    grass_slope_fade_ = render::slope_fade_distance(config_.get_int("display.grass_slope_fade", grass.slope_fade));
    grass_moss_height_ = render::moss_grass_height(config_.get_int("display.grass_moss_height", grass.moss_height));
    grass_length_ = render::grass_length_percent(config_.get_int("display.grass_length", grass.length));
    grass_length_far_ = render::grass_length_percent(config_.get_int("display.grass_length_far", grass.length_far));
    grass_fill_angle_ = render::fill_start_angle(config_.get_int("display.grass_fill_angle", grass.fill_angle));
    grass_full_distance_ = render::grass_full_distance(config_.get_int("display.grass_full_distance", grass.full_distance));
    grass_far_start_ = render::grass_far_start(config_.get_int("display.grass_far_start", grass.far_start));
    grass_far_end_ = render::grass_far_end(config_.get_int("display.grass_far_end", grass.far_end));
    for (const auto& field : kGrassFineFields)
        grass_fine_.*field.value =
            std::clamp(config_.get_int("display." + std::string(field.option), grass.*field.value), field.least, field.most);
    // Saved as numbers and all of them Default's: on Default, so the next one is followed too.
    if (any_grass_saved(config_) && grass_tweaks() == grass) follow_default_grass(config_);
    horizon_hills_ = config_.get_bool("display.horizon_hills", true);
    relief_ = config_.get_bool("display.relief", true);
    volumetric_clouds_ = config_.get_bool("display.volumetric_clouds", true);
    breath_ = config_.get_bool("display.breath", true);
    spell_crowd_limit_ = config_.get_bool("display.spell_crowd_limit", true);
    ambient_light_ = std::clamp(config_.get_int("display.ambient_light", 100), 0, 100);
    armor_min_brightness_ =
        std::clamp(config_.get_int("display.armor_min_brightness", 0), 0, render::kMaxArmorMinBrightness);
    dye_boost_ = std::clamp(config_.get_int("display.dye_boost", 0), 0, 100);
    baked_lamp_light_ = std::clamp(config_.get_int("display.baked_lamp_light", 100), 0,
                                   static_cast<int>(render::kMaxBakedLamps * 100.0f));
    carried_light_ = std::clamp(config_.get_int("display.carried_light", 100), 0,
                                static_cast<int>(game::kMaxCarriedLight * 100.0f));
    carried_light_reach_ = std::clamp(config_.get_int("display.carried_light_reach", 100),
                                      static_cast<int>(game::kMinCarriedReach * 100.0f),
                                      static_cast<int>(game::kMaxCarriedReach * 100.0f));
    carried_light_stacking_ = std::clamp(config_.get_int("display.carried_light_stacking",
                                                         LightTweaks{}.carried_light_stacking), 0, 100);
    character_effect_lights_ = std::clamp(config_.get_int("display.character_effect_lights",
                                                          game::kDefaultCharacterEffectLights),
                                          0, game::kMaxCharacterEffectLights);
    lamp_light_distance_ = std::clamp(config_.get_int("display.lamp_light_distance",
                                                      static_cast<int>(render::kLampLightDistance)),
                                      static_cast<int>(render::kMinLampLightDistance),
                                      static_cast<int>(render::kMaxLampLightDistance));
    infravision_strength_ = std::clamp(config_.get_int("display.infravision_strength", 100), 0, 100);
    ultravision_strength_ = std::clamp(config_.get_int("display.ultravision_strength", 100), 0, 100);
    constexpr int kMostSway = static_cast<int>(render::kMaxClothSway * 100.0f);
    constexpr int kMostSwaySpeed = static_cast<int>(render::kMaxClothSpeed * 100.0f);
    flag_sway_ = std::clamp(config_.get_int("display.flag_sway", 100), 0, kMostSway);
    flag_sway_speed_ = std::clamp(config_.get_int("display.flag_sway_speed", 100), 0, kMostSwaySpeed);
    banner_sway_ = std::clamp(config_.get_int("display.banner_sway", 100), 0, kMostSway);
    banner_sway_speed_ = std::clamp(config_.get_int("display.banner_sway_speed", 100), 0, kMostSwaySpeed);
    edge_fog_ = config_.get_bool("display.zone_fog", true);
    tree_detail_ = std::clamp(config_.get_int("display.tree_detail", 100), 50, 200);
    ring_cues_ = config_.get_bool("display.target_ring_cues", true);
    ring_xray_ = config_.get_bool("display.target_ring_xray", false);
    load_ring_colors();
    shadow_clip_plane_ = std::clamp(config_.get_int("display.shadow_clip_plane", game::kDefaultShadowClipPlane), 0, 100);
    viewport_.reset();
    if (auto text = config_.get("display.viewport")) viewport_ = game::parse_viewport(*text);
    apply_font_face();
    apply_font_size();
    plate_style_ = game::load_plate_style(config_);
    qol_ = game::load_qol_options(config_);
    apply_plate_font();
    accessibility_ = game::load_accessibility(config_);
    apply_accessibility();
    speech_output_.stop();
    chat_speech_.load(config_);
    if (chat_speech_.enabled) speech_output_.start();
    actor_clip_plane_ = std::max(config_.get_int("display.actor_clip_plane", game::kDefaultActorClipPlane), 0);
    mouse_invert_y_ = config_.get_bool("mouse.invert_y", false);
    mouse_wheel_zoom_ = config_.get_bool("mouse.wheel_zoom", true);
    max_camera_distance_ = static_cast<float>(
        std::clamp(config_.get_int("display.max_camera_distance", static_cast<int>(kMaxCameraDistance)),
                   kMinCameraZoomSetting, kMaxCameraZoomSetting));
    camera_selection_.set_zoom(std::min(camera_distance_, max_camera_distance_));
    apply_shoulder_offset(config_.get_int("display.shoulder_offset", game::kDefaultShoulderOffset));
    camera_fade_settings_ = load_camera_fade_settings(config_);
    load_iso_settings(); // the isometric camera's (game/iso_camera.h; /camera, Options)
    mouse_sensitivity_ = std::clamp(config_.get_int("mouse.sensitivity", 10), 0, 20);
    {
        // loadOptions: MousePointerSpeedMod 0..10, anything else 0.
        int speed = config_.get_int("mouse.pointer_speed", 0);
        set_pointer_speed(speed < 0 || speed > 10 ? 0 : speed);
    }
    apply_frame_options();
    opts_.clip_plane = clip_plane_arg_ ? *clip_plane_arg_ : std::clamp(config_.get_int("display.clip_plane", 15), 0, 20);
    settings_applied_ = true;
    // What the start makes later reads its settings as it is made (the renderers, sound, keys, gamepad, connection).
    if (!spell_particles_) return;
    view_ = game::compute_view_distance(zone_fog_, opts_.clip_plane);
    apply_particle_densities();
    if (audio_) audio_->set_settings(audio::load_audio_settings(config_));
    if (actions_ui_) actions_ui_->reload_keymap();
    if (gamepad_) gamepad_->reload();
    if (conn_) apply_connection_settings();
}

void ClientApp::apply_connection_settings() {
    app::apply_connection_settings(config_, *conn_); // (app/connection_settings.h: a headless box's too)
}

void ClientApp::use_character_settings(const std::filesystem::path& character_dir) {
    std::filesystem::path file = character_dir.empty() ? std::filesystem::path() : CharacterFiles{character_dir}.settings();
    if (file == config_.character_path()) return;
    ui_host_.group_indicator_pins.clear();
    flush_config(); // the Options window's last change belongs to the settings being left
    // A box window's size and place are its character's (set_display_per_character): kept for the character it leaves,
    // as a quit keeps them, before it goes.
    if (opts_.box_child && !config_.character_path().empty() && !opts_.window_size_given) {
        remember_window_geometry();
        config_.save(config_path_);
    }
    if (!config_.attach_character(file)) log::warn("settings: {} could not be read or written", file.string());
    // Dear ImGui's window places follow (the plugins' and scripts' windows): the character's own file, so a box
    // set's windows no longer write over one another's; the shared one outside the world.
    ui_.set_ini_path(file.empty() ? platform::imgui_ini() : CharacterFiles{character_dir}.imgui_ini());
    if (!file.empty()) log::info("settings: the character's, {}", file.string());
    else log::info("settings: hailstone.ini's");
    apply_settings();
    if (opts_.box_child && !file.empty()) apply_character_window();
    // The rendering quality (render::quality_keys) is the character's, while the renderer took hailstone.ini's (or
    // the last character's) when it was made: made again with these behind the loading screen of the world entry, as
    // an Apply (a plain restart counts toward the device-loss limits: switching boxes would end in safe graphics), so
    // Options' Apply is left for the player's own changes. What a lost device soon after puts back is these settings,
    // not the last ones: nothing of another's is written into this character's file (revert_recent_graphics_apply).
    if (graphics_at_start_ && !display_.device_lost() && graphics_apply_now() == GraphicsApply::Ready) {
        graphics_keys_at_start_ = snapshot_graphics(config_);
        if (request_graphics_apply())
            log::info("Graphics settings: the renderer is made again with {}", file.empty() ? "hailstone.ini's"
                                                                                            : "the character's");
    }
}

void ClientApp::remember_window_geometry() {
    const platform::WindowGeometry g = window_.geometry();
    config_.set_int("window.x", g.x);
    config_.set_int("window.y", g.y);
    config_.set_int("window.width", g.width);
    config_.set_int("window.height", g.height);
    config_.set_bool("window.maximized", g.maximized);
}

void ClientApp::apply_character_window() {
    const bool own_mode = config_.character_has("display.window_mode");
    const bool own_place = config_.character_has("window.width") && config_.character_has("window.height");
    if (!own_mode && !own_place) return; // (its first entry: the window stays as it is, and is kept as its own at quit)
    if (!opts_.screenshot.empty()) return; // screenshot runs keep the size asked for
    const int mode = index_of(kWindowModes, 3, config_.get_string("display.window_mode", "windowed"), 0);
    if (mode != 0) {
        window_.set_mode(static_cast<platform::WindowMode>(mode),
                         mode == 2 ? parse_resolution(config_.get_string("display.resolution", "")) : platform::DisplayMode{});
        return;
    }
    window_.set_mode(platform::WindowMode::Windowed);
    if (!own_place) return;
    platform::WindowGeometry g;
    g.width = std::max(320, config_.get_int("window.width", 1280));
    g.height = std::max(240, config_.get_int("window.height", 720));
    // (no place of its own: one on no display, which set_geometry leaves alone)
    g.x = config_.get_int("window.x", std::numeric_limits<int>::min());
    g.y = config_.get_int("window.y", std::numeric_limits<int>::min());
    g.maximized = config_.get_bool("window.maximized", false);
    window_.set_geometry(g);
    log::info("box: the window as {} keeps it ({}x{}{})", conn_ ? conn_->character_name() : std::string(), g.width,
              g.height, g.maximized ? ", maximized" : "");
}

bool ClientApp::play_sound_test(std::string_view option) {
    const audio::IndividualSound* sound = audio::find_individual_sound(option);
    if (!sound) return false;
    if (sound->group == audio::SoundGroup::Beep) { // the chosen Beep sound, as /beep plays it
        beep_command({});
        return true;
    }
    static std::uint32_t pick = 0; // a footstep test goes through the walk sounds in turn
    if (audio_) audio_->play_group_2d(test_wave(sound->group, pick++), sound->group);
    return true;
}

// The Beep sound's choices, worked out once per sound system (its game folder's soundassets.txt does not change while
// it runs): the tone; the short list (beep_featured_ of them): the folder's named sounds, then those of kBeepFeatured
// it has, in its spelling; then every other wave file it lists. kBeepFeatured is Hailstone's pick of game sounds that
// work as an alert, not a list of the game's.
const std::vector<std::string>& ClientApp::beep_choices() const {
    static constexpr std::string_view kBeepFeatured[] = {
        "LevelUp.WAV",  "EndQuest.WAV", "Achievement.wav", "BuyItem.WAV", "Button_1.WAV", "Teleport.WAV",
        "BoatBell.WAV", "Chest_Op.WAV", "Spell_1.wav",     "Spell_2.wav", "Spell_3.wav",  "Spell_4.wav",
        "Spell_5.wav",  "thunder1.wav"};
    if (beep_choices_for_ == audio_.get() && !beep_choices_.empty()) return beep_choices_;
    beep_choices_for_ = audio_.get();
    beep_choices_.assign(1, std::string(kBeepTone));
    beep_featured_ = 0;
    if (!audio_) return beep_choices_;
    const std::vector<std::string> files = audio_->sound_files();
    for (auto& n : audio_->named_sounds()) beep_choices_.push_back(std::move(n));
    for (std::string_view want : kBeepFeatured)
        for (const std::string& f : files)
            if (game::same_no_case(f, want)) {
                beep_choices_.push_back(f);
                break;
            }
    beep_featured_ = beep_choices_.size() - 1;
    for (const std::string& f : files) {
        const bool listed = std::any_of(beep_choices_.begin() + 1, beep_choices_.end(),
                                        [&](const std::string& c) { return game::same_no_case(c, f); });
        if (!listed) beep_choices_.push_back(f);
    }
    return beep_choices_;
}

// /beep [sound] (MQ's MacroBeep: Beep(0x500, 250) with nothing given, else PlaySound(file)). With nothing, the Beep
// sound chosen in the options (audio.beep_sound); with a word, the game folder's named sound of that name, or any wave
// file its soundassets.txt lists (a path is cut to its file name: MQ plays any file, Hailstone only the game's own
// sounds). A sound the game folder
// does not have, or the Tone, is MQ's 1280 Hz for 250 ms. All at the Beep volume (audio.beep).
void ClientApp::beep_command(std::string_view args) {
    if (!audio_) return;
    std::string sound = mq::get_arg(args, 1);
    if (const auto cut = sound.find_last_of("/\\"); cut != std::string::npos) sound.erase(0, cut + 1);
    if (sound.empty()) sound = config_.get_string("audio.beep_sound", "");
    if (!sound.empty() && audio_->play_named_group_2d(sound, audio::SoundGroup::Beep)) return;
    audio_->play_tone_2d(kBeepToneHz, kBeepToneMs, audio::SoundGroup::Beep);
}

} // namespace client_internal

} // namespace hailstone::app
