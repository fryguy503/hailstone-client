#include "app/client_app_internal.h"

#include <algorithm>
#include <chrono>

#include "core/asset_folder_choice.h"
#include "core/file_writer.h"

namespace hailstone::app::client_internal {

bool ClientApp::profiles_available() const {
    return conn_ && player_ready_ && !showing_box() && !conn_->interface_locked() &&
           conn_->state() == net::ConnectionState::InZone && actions_ui_ && !ui_character_dir_.empty() &&
           !ui_name_.empty() && !character_import_ui_.visible();
}

void ClientApp::open_settings_profiles() {
    if (profiles_ui_.visible()) return;
    if (!profiles_available() || profile_apply_.valid()) {
        conn_->show_chat("Open Settings Profiles on your active character after any import has finished.", 15);
        return;
    }
    profile_queue_.clear();
    load_settings_profiles({});
}

void ClientApp::close_settings_profiles(bool leaving) {
    profiles_ui_.close();
    profile_session_.reset();
    profile_load_ = {};
    profile_apply_ = {};
    profile_queue_.clear();
    profile_before_.clear();
    if (leaving) profile_events_ = {};
    else profile_events_.leave_zone();
}

void ClientApp::load_settings_profiles(std::optional<ProfileEvent> event) {
    const CharacterFiles files{ui_character_dir_};
    if (config_.character_path() != files.settings() || actions_ui_->char_ini_path() != files.hot_buttons()) return;
    ProfileLocation location{platform::data_dir(), ui_character_dir_, ui_name_};
    std::string layout;
    if (!event) {
        flush_config();
        if (lua_ui_) lua_ui_->queue_settings_save();
        if (ui_api_) layout = ui_api_->character_layout_settings();
    }
    profile_load_ = core::file_writer().read(
        [location = std::move(location), root = game_.base_root(), event, layout = std::move(layout)]() mutable {
            SettingsProfileSession session(location);
            const bool nested = !data_folder_conflict(root, location.data, false).empty();
            const auto overlaps = [&](const std::filesystem::path& path) {
                return !data_folder_conflict(path, root, false).empty() ||
                       (!nested && !data_folder_conflict(root, path, false).empty());
            };
            if (!data_folder_conflict(root, location.data).empty() ||
                overlaps(location.character) || overlaps(location.library()))
                session.fail("Choose a separate Hailstone data folder before using profiles.");
            else
                session.start(event, std::move(layout));
            return session;
        });
}

void ClientApp::show_settings_profiles() {
    profiles_ui_.open(profile_session_->view());
    if (gamepad_ && gamepad_->active() && (ui_name_ == "gamepad" || gamepad_->mode() == PadMode::Menu))
        gamepad_->request_focus(SettingsProfilesUi::kWindowName);
}

void ClientApp::draw_settings_profiles() {
    using Action = SettingsProfilesUi::Action;
    using namespace std::chrono_literals;
    if (!profiles_available()) {
        if (profiles_ui_.visible() || profile_load_.valid() || profile_apply_.valid()) close_settings_profiles(false);
        return;
    }
    const auto active = [&](const SettingsProfileSession& session) {
        const auto& location = session.location();
        const CharacterFiles files{ui_character_dir_};
        return location.character == ui_character_dir_ && location.pack == ui_name_ &&
               config_.character_path() == files.settings() && actions_ui_->char_ini_path() == files.hot_buttons();
    };

    // No polling the filesystem on the frame thread. Consume membership changes even while editing:
    // an old event should not suddenly apply a profile when the player closes a window.
    for (const auto event : profile_events_.observe(conn_->group().active, conn_->raid().active, Clock::now())) {
        if (!profiles_ui_.visible() && profile_queue_.size() < 5) profile_queue_.push_back(event);
    }
    if (profile_apply_.valid()) {
        if (profile_apply_.wait_for(0s) != std::future_status::ready) return;
        const auto applied = profile_apply_.get();
        if (active(applied)) {
            if (applied.view().error) conn_->show_chat(applied.view().message, 15);
            else if (!applied.changed().empty()) {
                // Only approved, typed character config keys can get here. A newer edit in Options wins.
                std::size_t index = 0;
                for (const auto& field : applied.automatic()) {
                    if (config_.get(field.key) == profile_before_[index]) config_.set(field.key, field.value);
                    ++index;
                }
                apply_settings();
                conn_->show_chat("Applied a settings trigger. Use /settingsprofiles to undo.", 15);
            }
        }
        profile_before_.clear();
    }
    if (profile_load_.valid()) {
        if (profile_load_.wait_for(0s) != std::future_status::ready) return;
        auto loaded = profile_load_.get();
        if (!active(loaded)) {
            close_settings_profiles(false);
            return;
        }
        if (!loaded.automatic().empty()) {
            flush_config();
            profile_before_.clear();
            for (const auto& field : loaded.automatic()) profile_before_.push_back(config_.get(field.key));
            profile_apply_ = core::file_writer().run([session = std::move(loaded)]() mutable {
                session.commit_automatic();
                return std::move(session);
            });
            return;
        }
        if (!loaded.view().character.empty()) {
            profile_session_ = std::move(loaded);
            profile_queue_.clear();
            show_settings_profiles();
        } else if (loaded.view().error) conn_->show_chat(loaded.view().message, 15);
    }
    if (!profiles_ui_.visible()) {
        if (!profile_queue_.empty()) {
            const auto event = profile_queue_.front();
            profile_queue_.erase(profile_queue_.begin());
            load_settings_profiles(event);
        }
        return;
    }
    if (!profile_session_ || !active(*profile_session_)) {
        close_settings_profiles(false);
        return;
    }
    auto request = profiles_ui_.draw();
    if (!profiles_ui_.visible()) {
        profile_session_.reset();
        return;
    }
    if (!request) return;

    auto& session = *profile_session_;
    const auto action = request->action;
    const bool applying = action == Action::Apply || action == Action::Undo;
    const bool reading = action == Action::Current || action == Action::SelectProfile ||
                         action == Action::SelectCharacter || action == Action::TestRule || action == Action::PreviewCode;
    std::string layout;
    if (reading || applying) {
        flush_config();
        if (lua_ui_) lua_ui_->queue_settings_save();
        if (ui_api_) layout = ui_api_->character_layout_settings();
    }
    if (applying) {
        std::string error;
        if (session.involves_actions(*request)) {
            if (actions_ui_->current_social() >= 0) error = "Wait for the running social to finish.";
            else actions_ui_->ready_for_import(error);
        }
        if (error.empty() && ui_api_ && !ui_api_->save_layout()) error = "The current layout could not be saved.";
        if (!error.empty()) {
            session.fail(error);
            show_settings_profiles();
            return;
        }
    }
    if (reading) {
        profile_load_ = core::file_writer().read(
            [loading = std::move(session), req = std::move(*request), layout = std::move(layout)]() mutable {
                loading.handle(req, std::move(layout));
                return std::move(loading);
            });
        profile_session_.reset();
        return;
    }

    // Only an explicit editor save waits for a write and reports any failure before refreshing live state.
    if (action == Action::Share) session.handle(*request);
    else core::file_writer().run([&] { session.handle(*request, std::move(layout)); }).get();
    if (!session.changed().empty()) {
        refresh_imported_settings(session.changed());
        if (lua_ui_ && std::ranges::find(session.changed(), "ui-" + ui_name_ + ".txt") != session.changed().end()) {
            lua_ui_->set_character_settings({});
            lua_ui_->set_character_settings(CharacterFiles{ui_character_dir_}.ui_settings(ui_name_));
        }
    }
    show_settings_profiles();
}

} // namespace hailstone::app::client_internal
