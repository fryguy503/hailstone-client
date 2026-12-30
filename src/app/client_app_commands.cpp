// ClientApp: the original's slash commands that act on the client rather than the connection (the rules
// are game/option_commands.h): the windows (/filter, /note, /map, /loadskin), the
// chat windows (/chatfontsize, /clearchat, /clearallchat, /usercolor), hot buttons (/hotbutton), and the display,
// sound and mouse settings, which go to hailstone.ini as the Options window's do (the original's eqclient.ini
// [Defaults] / [Options]). GameConnection::run_slash_command hands them here (set_client_commands).
//

#include <format>
#include <sstream>

#include <imgui.h>

#include "app/chat_tabs_command.h"
#include "app/client_app_internal.h"
#include "app/window_commands.h"
#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "core/msvc_atoi.h"
#include "game/chat_windows.h"
#include "game/hotbuttons.h"
#include "game/option_commands.h"
#include "game/slash_commands.h"
#include "game/xtarget.h"
#include "mq/chat_text_filter.h"

namespace hailstone::app {

namespace client_internal {

bool ClientApp::client_command(std::string_view h, const std::string& args) {
    if (h == "Hailstone_petitionqueue") {
        staff_petition_open_ = true;
        return true;
    }
    if (!conn_) return false;
    net::GameConnection& c = *conn_;
    if (h == "Cmd_find" && args.find_first_not_of(" \t") == std::string::npos) {
        const bool enabled = c.server_ext().map_policy(c).actor_guides_enabled();
        if (conn_.get() != &c) return true;
        if (enabled) {
            if (!current_target_guide([this] { return conn_.get(); }, [this](auto id, auto eligible) {
                return start_actor_guide(id, std::move(eligible));
            }) && conn_.get() == &c) {
                guide_.stop();
                c.stop_find_path();
            }
            return true;
        }
    } else if (h == "Cmd_find" && guide_.active() && guide_.mode() == GuidePath::Mode::Actor) {
        guide_.stop();
    }
    auto eqstr = [&](std::uint32_t id) { return c.strings().format(id, {}); };
    auto save = [&] { config_.save(config_path_); };
    const std::string off = eqstr(12946), on = eqstr(12947);

    // ---- windows
    // The windows' own commands, the box's as well (app/window_commands.h).
    {
        WindowCommandContext ctx{c, ui_api_.get(), ui_host_, automation_ ? &automation_->chat_text_filters() : nullptr,
                                 char_view_.server_name, actions_ui_.get()};
        if (run_window_command(ctx, h, args)) return true;
    }
    if (h == "Hailstone_settingsprofiles") {
        if (args.empty()) open_settings_profiles();
        else c.show_chat("Usage: /settingsprofiles", 15);
        return true;
    }
    if (h == "Hailstone_import") {
        if (args.empty()) open_character_import();
        else c.show_chat("Usage: /import", 15);
        return true;
    }
    if (h == "Hailstone_camera") {
        camera_command(args);
        return true;
    }
    if (h == "Cmd_map") {
        if (ui_api_)
            for (std::uint32_t id : ui_api_->map_command(args)) c.show_eqstr(id);
        return true;
    }
    if (h == "Cmd_loadskin") {
        // Cmd_loadskin @0x4f31e0: the skin is this client's user interface (ui/<pack>). No argument: the load-skin
        // window (LoadskinWnd, app/lua_ui_layout.cpp: the user interfaces). Not while the give, trade or send-money window is
        // open (3192, colour 0xf). "<skin> [flag]" writes the skin (the server's UI choice, as the Options window
        // does), says 3125 and loads it before the next frame; the flag (reload the window settings) is not used: the
        // window places are the character's and stay. (Its zone check, zone type 0xbc: 6028, has no such zone here.)
        if (!ui_api_) return true;
        if (args.empty()) {
            ui_api_->show("LoadskinWnd", true);
            return true;
        }
        if (ui_api_->shown("GiveWnd") || ui_api_->shown("TradeWnd") || c.trade().has_value()) {
            c.show_eqstr(3192, {}, 0xf);
            return true;
        }
        std::string_view rest = args;
        std::string skin = game::next_cmd_arg(rest);
        if (skin.empty()) return c.show_eqstr(3124), true;
        c.show_eqstr(3125, {skin});
        for (std::size_t i = 0; i < ui_packs_.size(); ++i)
            if (game::same_no_case(ui_packs_[i].id, skin) || game::same_no_case(ui_packs_[i].name, skin)) {
                select_ui_pack(ui_packs_[i].id);
                return true;
            }
        log::warn("/loadskin: no user interface named {}", skin);
        return true;
    }


    // ---- chat windows
    if (h == "Cmd_chatfontsize") {
        // Cmd_chatfontsize @0x4e9a10: atoi 0..10 for the active chat window (a word that is not a number is 0);
        // otherwise 13270 (colour 0x111, to the active window in the original).
        if (!args.empty()) {
            auto size = static_cast<std::uint32_t>(game::eq_atoi(args));
            if (size <= 10) {
                set_active_chat_font(static_cast<int>(size));
                return true;
            }
        }
        c.show_eqstr(13270, {}, 0x111);
        return true;
    }
    if (h == "Cmd_clearchat" || h == "Cmd_clearallchat") {
        clear_chat_windows(h == "Cmd_clearallchat");
        return true;
    }
    if (h == "Cmd_usercolor") {
        // Cmd_usercolor @0x4e9b60 (game::usercolor_command): a help page, or the colour set (SetUserDefinedColor with
        // index - 1, which ignores anything outside 0..98) and kept (User_<n>_Red / _Green / _Blue in chat.ini).
        game::UserColor u = game::usercolor_command(args);
        if (u.page) {
            for (const char* line : game::usercolor_help_lines(*u.page)) c.show_chat(line, 0x111);
            return true;
        }
        // Hailstone's extended colours (indices 99..152) are not /usercolor's: the original's 100 is a no-op still.
        if (u.index - 1 >= game::kChatUserColorCountRoF2) return true;
        std::uint32_t rgb = u.reset ? default_user_color_rgb(u.index - 1)
                                    : static_cast<std::uint32_t>(u.red << 16 | u.green << 8 | u.blue);
        set_user_color(ui_host_, u.index - 1, rgb);
        return true;
    }

    // ---- display
    if (h == "Cmd_shownames") {
        // Cmd_shownames @0x4eb0f0: the line first, then the names (CDisplay::ToggleCharacterNameSprites) and the
        // level (__ShowNames, the name sprite's parts: draw_nameplates); ShowNamesLevel and PCNames kept.
        game::ShowNames n = game::shownames_command(args, off);
        c.show_eqstr(n.eqstr, {}, 0x111);
        if (n.usage) return true;
        pc_names_ = !n.off;
        if (!n.off) show_names_ = n.level;
        config_.set_int("display.show_names", n.off ? 0 : n.level);
        config_.set_bool("display.pc_names", pc_names_);
        save();
        return true;
    }
    if (h == "Cmd_showspelleffects") {
        // Cmd_showspelleffects @0x4e5780: "off" turns the spell particles off, any other word on; no word the usage
        // (13168, 13169); then the state (13170 / 13171). ShowSpellEffects kept.
        if (!args.empty()) {
            spell_effects_ = !game::same_no_case(args, off);
            config_.set_bool("display.spell_effects", spell_effects_);
            save();
        } else {
            c.show_eqstr(13168);
            c.show_eqstr(13169);
        }
        c.show_eqstr(spell_effects_ ? 13170 : 13171);
        return true;
    }
    if (h == "Cmd_dynamiclights") {
        // Cmd_dynamiclights @0x4e98f0: off / on (3 / 2 characters) / toggle; ShowDynamicLights kept; 13268 / 13269
        // (colour 0x111) say it takes effect at the next zone.
        bool lights = config_.get_bool("display.dynamic_lights", true);
        switch (game::off_on_toggle(args, off, on)) {
        case game::Switch::Off: lights = false; break;
        case game::Switch::On: lights = true; break;
        case game::Switch::Toggle: lights = !lights; break;
        }
        config_.set_bool("display.dynamic_lights", lights);
        save();
        c.show_eqstr(lights ? 13268 : 13269, {}, 0x111);
        return true;
    }
    if (h == "Cmd_showgrass") {
        // Cmd_showgrass @0x4e6da0: on / off when it is not so already (13179 / 13182; 13181 / 13183 when it is);
        // anything else the usage (13184) and the state. ShowGrass kept.
        bool grass = grass_;
        if (!args.empty() && (game::same_no_case(args, on) || game::same_no_case(args, off))) {
            bool want = game::same_no_case(args, on);
            if (grass == want) {
                c.show_eqstr(want ? 13181 : 13183);
            } else {
                grass_ = want; // the scene's virtual +0xb8: the flora drawn or not
                config_.set_bool("display.grass", want);
                save();
                c.show_eqstr(want ? 13179 : 13182);
            }
            return true;
        }
        c.show_eqstr(13184);
        c.show_eqstr(grass ? 13179 : 13182);
        return true;
    }
    if (h == "Cmd_shadows") {
        // Cmd_shadows @0x4de880: "on" turns shadows on (7002; here the Options window's shadows at Medium when they
        // were off) and a number after it is the shadow clip distance (0..100, ShadowClipPlane); "off" (7003);
        // anything else 7001.
        std::string_view rest = args;
        std::string first = game::next_cmd_arg(rest).substr(0, 0x27), second = game::next_cmd_arg(rest).substr(0, 0x27);
        if (game::same_no_case(first, on)) {
            if (display_option("shadows").value_or(0) == 0) set_display_option("shadows", 2);
            c.show_eqstr(7002);
            if (game::is_numeric_string(second)) {
                shadow_clip_plane_ = std::clamp(game::eq_atoi(second), 0, 100);
                config_.set_int("display.shadow_clip_plane", shadow_clip_plane_);
                save();
            }
        } else if (game::same_no_case(first, off)) {
            set_display_option("shadows", 0);
            c.show_eqstr(7003);
        } else {
            c.show_eqstr(7001);
        }
        return true;
    }
    if (h == "Cmd_particledensity") {
        // Cmd_particledensity @0x4ea740: 0..3 or OFF / LOW / MED / HIG(H); the line repeats the argument.
        // Cmd_particledensity_Set: the zone's particle clouds' density (EnvironmentParticleDensity).
        auto level = game::particle_density(args);
        if (!level) return c.show_chat(game::kParticleDensityUsage), true;
        set_particle_density("environment", game::particle_density_value(*level));
        save();
        c.show_chat(game::particle_density_line(args));
        return true;
    }
    if (h == "Cmd_viewport") {
        // Cmd_viewport @0x4eb380 (game::viewport_command): set, reset, or else the current one and the usage
        // (colour 0x111). The 3D view is drawn in it from the next frame (CDisplay::UpdateCameraFov; update_view_area),
        // kept as display.viewport (the original: the UI ini's ViewPort section per resolution). The screen is the
        // window, in its own coordinates (the UI's).
        ImVec2 screen = ImGui::GetIO().DisplaySize;
        auto sw = static_cast<std::int32_t>(screen.x), sh = static_cast<std::int32_t>(screen.y);
        if (auto v = game::viewport_command(args, sw, sh)) {
            viewport_ = *v;
            config_.set("display.viewport", game::viewport_text(*v));
            save();
            return true;
        }
        // The current one: the globals as the frame drew them (the whole screen without one).
        game::Viewport now;
        now.v = {static_cast<std::int32_t>(view_area_.x), static_cast<std::int32_t>(view_area_.y),
                 static_cast<std::int32_t>(view_area_.x + view_area_.w), static_cast<std::int32_t>(view_area_.y + view_area_.h),
                 0, 0, 100, 100};
        if (viewport_) {
            for (int k = 4; k < 8; ++k) now.v[k] = viewport_->v[k];
            if (!viewport_->scaled()) now.v[6] = now.v[7] = 0;
        }
        c.show_chat(game::viewport_line(now), 0x111);
        c.show_eqstr(game::kStrViewportUsage, {}, 0x111);
        return true;
    }
    if (h == "Cmd_indicator") {
        // Cmd_indicator @0x5c5530: the target indicator off / on (__stricmp) for this session (its flag, which
        // Show3dTargetIndicator sets at the start); "on" reads TargetIndicator.ini again.
        if (args.empty()) return true;
        if (game::same_no_case(args, off)) {
            c.set_client_option_for_session(game::ClientOption::ShowTargetRing, 0);
        } else if (game::same_no_case(args, on)) {
            c.set_client_option_for_session(game::ClientOption::ShowTargetRing, 1);
            target_indicator_.reset();
        }
        return true;
    }
    if (h == "Cmd_fullscreen") {
        // Cmd_fullscreen @0x478140: "on" when windowed, "off" when full screen, "toggle" either way.
        bool full = video_option("window_mode").value_or(0) != 0;
        bool want = full;
        if (game::same_no_case(args, "on")) want = true;
        else if (game::same_no_case(args, "off")) want = false;
        else if (game::same_no_case(args, "toggle")) want = !full;
        if (want != full) set_video_option("window_mode", want ? 2 : 0);
        return true;
    }
    if (h == "Cmd_fontface") {
        // Cmd_fontface @0x4de560: no face 3378 (colour 0xf); else Fonts / Font.<language>.0 (kept as ui.font_face).
        if (args.empty()) return c.show_eqstr(3378, {}, 0xf), true;
        config_.set("ui.font_face", args);
        save();
        apply_font_face(); // the font manager's +0x90: every UI font in the face from the next frame
        return true;
    }

    // ---- sound and mouse
    if (h == "Cmd_combatmusic") {
        // Cmd_combatmusic @0x4e5880: "off" off, any other word on (CombatMusic); no word 7523; then 7524 / 7525.
        if (!args.empty()) set_option_value("combat_music", game::same_no_case(args, off) ? 0 : 1);
        else c.show_eqstr(7523);
        c.show_eqstr(option_value("combat_music").value_or(1) ? 7524 : 7525);
        return true;
    }
    if (h == "Cmd_reversesound") {
        // Cmd_reversesound @0x4e81e0: "normal" (4 characters) / "reverse" (3) swap the stereo channels back or over;
        // no word 13214 and 13215; then the state (13217 / 13218); ReverseSound kept either way.
        bool reverse = option_value("reverse_sound").value_or(0) != 0;
        if (args.empty()) {
            c.show_eqstr(13214);
            c.show_eqstr(13215);
        } else if (game::starts_no_case(args, eqstr(13120), 4)) {
            reverse = false;
        } else if (game::starts_no_case(args, eqstr(13216), 3)) {
            reverse = true;
        }
        c.show_eqstr(reverse ? 13217 : 13218);
        set_option_value("reverse_sound", reverse ? 1 : 0);
        return true;
    }
    if (h == "Cmd_mixahead") {
        // Cmd_mixahead @0x4f5230: 1..100 kept (SoundMixAhead); else 7528; then 7529 with the value.
        // EqSoundManager::SetMixAhead: the output's buffer (audio::mix_ahead_ms).
        audio::AudioSettings settings = audio_ ? audio_->settings() : audio::load_audio_settings(config_);
        int value = settings.mix_ahead;
        if (auto v = game::mixahead_value(args)) {
            value = settings.mix_ahead = *v;
            if (audio_) audio_->set_settings(settings);
            audio::store_audio_settings(settings, config_);
            save();
        } else {
            c.show_eqstr(game::kStrMixAheadUsage);
        }
        c.show_eqstr(game::kStrMixAhead, {std::to_string(value)});
        return true;
    }
    if (h == "Cmd_mousespeed") {
        // Cmd_mousespeed @0x4f5130: a number kept as the pointer speed (MousePointerSpeedMod, the argument as typed);
        // else 13165, 13166; then 13167 with the value. A deliberate change: the number is held to 0..10, the range
        // eqclient.ini's is read in (game::held_pointer_speed), and that is what is applied, saved and shown.
        int value = window_.pointer_speed();
        if (game::is_numeric_string(args)) {
            value = game::held_pointer_speed(game::eq_atoi(args));
            set_pointer_speed(value);
            config_.set_int("mouse.pointer_speed", value);
            save();
        } else {
            c.show_eqstr(game::kStrMouseSpeedUsage);
            c.show_eqstr(game::kStrMouseSpeedUsage + 1);
        }
        c.show_eqstr(game::kStrMouseSpeed, {std::to_string(value)});
        return true;
    }
    return client_info_command(h, args);
}

} // namespace client_internal

} // namespace hailstone::app
