#include "app/client_app_internal.h"

#include <algorithm>
#include <format>
#include <set>

#include "core/asset_folder_choice.h"
#include "core/character_import_transaction.h"
#include "core/path_utf8.h"

namespace hailstone::app::client_internal {
namespace {

std::string file_label(CharacterImportFileKind kind) {
    switch (kind) {
        case CharacterImportFileKind::Settings: return "Character settings";
        case CharacterImportFileKind::Layout: return "Layout";
        case CharacterImportFileKind::Trader: return "Trader settings";
        case CharacterImportFileKind::Barter: return "Barter settings";
        case CharacterImportFileKind::HotbarSet: return "Saved hotbar set";
        case CharacterImportFileKind::Shared: return "Legacy client preferences";
        case CharacterImportFileKind::Defaults: return "Legacy interface defaults";
    }
    return {};
}

bool import_destination_allowed(const std::filesystem::path& source, const std::filesystem::path& target) {
    std::error_code ec;
    const auto data = std::filesystem::weakly_canonical(platform::data_dir(), ec);
    if (ec || data.empty() || !data_folder_conflict(source, data).empty()) return false;
    const auto character = std::filesystem::weakly_canonical(target.parent_path(), ec);
    if (ec) return false;
    const auto source_dir = source.empty() ? source : std::filesystem::weakly_canonical(source, ec);
    if (ec) return false;
    for (auto dir = source_dir; !dir.empty(); dir = dir.parent_path()) {
        if (same_folder(dir, character)) return false;
        if (dir == dir.parent_path()) break;
    }
    for (auto dir = character; !dir.empty(); dir = dir.parent_path()) {
        if (same_folder(dir, source_dir)) return false;
        if (same_folder(dir, data)) return true;
        if (dir == dir.parent_path()) break;
    }
    return false;
}

CharacterImportDestination import_destinations(const std::filesystem::path& target) {
    return [directory = target.parent_path()](std::string_view id) -> std::optional<std::filesystem::path> {
        if (std::ranges::any_of(id, [](char c) { return c < ' ' || c > '~'; })) return std::nullopt;
        const std::filesystem::path relative(id);
        if (!game::valid_character_import_destination(relative) || generic_path_utf8(relative) != id)
            return std::nullopt;
        return directory / relative;
    };
}

CharacterImportUi::Outcome import_outcome(game::CharacterImportDisposition disposition) {
    using Outcome = CharacterImportUi::Outcome;
    switch (disposition) {
        case game::CharacterImportDisposition::Add: return Outcome::Add;
        case game::CharacterImportDisposition::Replace: return Outcome::Replace;
        case game::CharacterImportDisposition::Preserve: return Outcome::Preserve;
        case game::CharacterImportDisposition::Match: return Outcome::Match;
    }
    return Outcome::Add;
}

} // namespace

bool ClientApp::character_import_target_active() const {
    return conn_ && conn_->state() == net::ConnectionState::InZone && !conn_->interface_locked() && player_ready_ &&
           actions_ui_ && !character_import_target_.empty() && actions_ui_->char_ini_path() == character_import_target_ &&
           game_.base_root() == character_import_root_;
}

void ClientApp::open_character_import() {
    if (character_import_ui_.visible()) return;
    if (profiles_ui_.visible() || profile_apply_.valid()) {
        conn_->show_chat("Finish using Settings Profiles before importing.", 15);
        return;
    }
    if (!actions_ui_ || !player_ready_ || conn_->state() != net::ConnectionState::InZone ||
        actions_ui_->char_ini_path().empty()) {
        conn_->show_chat("Enter a character before using /import.", 15);
        return;
    }
    character_import_target_ = actions_ui_->char_ini_path();
    character_import_root_ = game_.base_root();
    if (!import_destination_allowed(character_import_root_, character_import_target_)) {
        conn_->show_chat("Choose a game data folder outside the active character's settings path before importing.", 15);
        close_character_import();
        return;
    }
    auto inventory = discover_character_import_sources(character_import_root_);
    character_import_sources_ = std::move(inventory.sources);
    std::vector<CharacterImportUi::Source> sources;
    sources.reserve(character_import_sources_.size());
    for (const auto& source : character_import_sources_) {
        CharacterImportUi::Source view;
        view.label = std::format("{}  /  {}", source.character, source.world);
        for (const auto& file : source.files)
            view.files.push_back({file.name, file_label(file.kind)});
        sources.push_back(std::move(view));
    }
    const auto character_dir = character_import_target_.parent_path();
    const auto* player = conn_->world().player();
    auto target = std::format("{}  /  {}", player ? game::display_name(player->name) : path_utf8(character_dir.filename()),
                              char_view_.server_name);
    character_import_ui_.open(std::move(target), std::move(sources), std::move(inventory.error),
                              has_character_import_restore());
    if (gamepad_ && gamepad_->active() && (ui_name_ == "gamepad" || gamepad_->mode() == PadMode::Menu))
        gamepad_->request_focus(CharacterImportUi::kWindowName);
}

void ClientApp::close_character_import() {
    character_import_ui_.close();
    character_import_sources_.clear();
    pending_character_import_.reset();
    character_import_root_.clear();
    character_import_target_.clear();
}

void ClientApp::draw_character_import() {
    if (!character_import_ui_.visible()) return;
    if (!character_import_target_active()) {
        close_character_import();
        return;
    }
    character_import_ui_.draw({
        [this](const CharacterImportUi::Choice& choice) { return preview_character_import(choice); },
        [this](const CharacterImportUi::Selection& selection) { return apply_character_import(selection); },
        [this] { return restore_character_import(); },
    });
    if (!character_import_ui_.visible()) close_character_import();
}

CharacterImportUi::Preview ClientApp::preview_character_import(const CharacterImportUi::Choice& choice) {
    pending_character_import_.reset();
    CharacterImportUi::Preview view;
    if (!character_import_target_active() || choice.source >= character_import_sources_.size()) {
        view.error = "The source or active character has changed. Reopen /import.";
        return view;
    }
    auto inputs = read_character_import_source(character_import_root_, character_import_sources_[choice.source], view.error);
    if (!inputs) return view;
    const auto resolve = import_destinations(character_import_target_);
    game::CharacterImportFiles current;
    const auto destinations = game::character_import_destinations(*inputs);
    // Capture the regular UI layout save, including window moves made just before /import.
    if (ui_api_ && std::ranges::find(destinations, std::filesystem::path("UI.ini")) != destinations.end() &&
        !ui_api_->save_layout()) {
        view.error = "The current window layout could not be saved for review.";
        return view;
    }
    for (const auto& relative : destinations) {
        const auto target = resolve(generic_path_utf8(relative));
        if (!target) {
            view.error = "The import has an unknown settings destination.";
            return view;
        }
        if (!read_character_import_target(*target, current[relative], view.error)) return view;
    }
    if (current.contains("hotbuttons.ini") && !actions_ui_->ready_for_import(view.error)) return view;
    const auto layout = current.find("UI.ini");
    const bool inherited_layout = layout != current.end() && !layout->second;
    if (inherited_layout && ui_api_ &&
        ui_api_->layout_file() == character_import_target_.parent_path() / "UI.ini") {
        // A first-time character may already be using its legacy UI layout without a Hailstone UI.ini.
        auto current_layout = ui_api_->character_layout_settings();
        if (!current_layout.empty()) layout->second = std::move(current_layout);
    }
    auto plan = game::plan_character_import(*inputs, current);
    if (!plan.error.empty()) {
        view.error = std::move(plan.error);
        return view;
    }
    view.rows.reserve(plan.rows.size());
    for (const auto& row : plan.rows)
        view.rows.push_back({row.group, row.label, row.incoming, row.current, import_outcome(row.disposition)});
    pending_character_import_ = PendingCharacterImport{std::move(plan), std::move(current), choice.source,
                                                       std::move(*inputs), inherited_layout};
    return view;
}

CharacterImportUi::Result ClientApp::apply_character_import(const CharacterImportUi::Selection& selection) {
    auto pending = std::exchange(pending_character_import_, std::nullopt);
    if (!pending || !character_import_target_active() ||
        !import_destination_allowed(character_import_root_, character_import_target_))
        return {false, "The preview has expired. Reopen /import.", false};
    CharacterImportUi::Result result;
    result.can_restore = has_character_import_restore();
    const auto inputs = read_character_import_source(character_import_root_, character_import_sources_[pending->source],
                                                     result.message);
    if (!inputs) return result;
    if (*inputs != pending->inputs) {
        result.message = "The source changed after preview. Preview the import again.";
        return result;
    }
    auto after = game::select_character_import(pending->plan, pending->current, selection.rows, selection.overwrite,
                                               result.message);
    if (!after) return result;
    const auto edits_social_scripts = [](const auto& change) { return change.first.parent_path() == "socials"; };
    if (after->contains("hotbuttons.ini") || std::ranges::any_of(*after, edits_social_scripts)) {
        if (actions_ui_->current_social() >= 0) {
            result.message = "Wait for the running social to finish before importing actions.";
            return result;
        }
        if (!actions_ui_->ready_for_import(result.message)) return result;
    }
    std::set<std::filesystem::path> reviewed;
    for (const auto index : selection.rows)
        for (const auto& edit : pending->plan.rows[index].edits)
            reviewed.insert(edit.destination);
    if (ui_api_ && reviewed.contains("UI.ini") && !ui_api_->save_layout()) {
        result.message = "The current window layout could not be saved.";
        return result;
    }
    const auto resolve = import_destinations(character_import_target_);
    std::vector<CharacterImportChange> changes;
    std::vector<std::string> ids;
    for (const auto& relative : reviewed) {
        const std::string id = generic_path_utf8(relative);
        const auto target = resolve(id);
        const auto before = pending->current.find(relative);
        if (!target || before == pending->current.end()) {
            result.message = "The import has an unknown settings destination.";
            return result;
        }
        auto previous = id == "UI.ini" && pending->inherited_layout
            ? std::nullopt : std::move(before->second);
        const auto incoming = after->find(relative);
        if (incoming == after->end()) {
            // A new script or a changed matching value also invalidates the reviewed setup.
            changes.push_back({id, *target, previous, std::move(previous)});
        } else {
            result.message = character_import_market_error(id);
            if (!result.message.empty()) return result;
            changes.push_back({id, *target, std::move(previous), std::move(incoming->second)});
            ids.push_back(id);
        }
    }
    result.ok = commit_character_import(character_import_target_.parent_path() / "import-backups", changes,
                                        result.message);
    if (result.ok) {
        refresh_imported_settings(ids);
        result.message = ids.empty() ? "The selected settings already match." :
            "Imported the selected settings. You can restore the previous setup from the backup.";
    }
    result.can_restore = has_character_import_restore();
    return result;
}

bool ClientApp::has_character_import_restore() const {
    const auto backup = character_import_target_.parent_path() / "import-backups";
    if (character_import_has_history(backup))
        return has_character_import_backup(backup, import_destinations(character_import_target_));
    return actions_ui_->has_legacy_import_backup();
}

CharacterImportUi::Result ClientApp::restore_character_import() {
    pending_character_import_.reset();
    if (!character_import_target_active() || !import_destination_allowed(character_import_root_, character_import_target_))
        return {false, "The active character has changed. Reopen /import.", false};
    CharacterImportUi::Result result;
    result.can_restore = has_character_import_restore();
    const auto backup = character_import_target_.parent_path() / "import-backups";
    if (character_import_has_history(backup)) {
        const auto resolve = import_destinations(character_import_target_);
        std::string unavailable;
        std::vector<std::string> restored_ids;
        result.ok = hailstone::restore_character_import(backup, [&](std::string_view id) {
            if (!unavailable.empty()) return std::optional<std::filesystem::path>();
            unavailable = character_import_market_error(id);
            if (unavailable.empty() && id == "UI.ini" && ui_api_ && !ui_api_->save_layout())
                unavailable = "The current window layout could not be saved.";
            if (unavailable.empty() && (id == "hotbuttons.ini" || id.starts_with("socials/"))) {
                if (actions_ui_->current_social() >= 0)
                    unavailable = "Wait for the running social to finish before restoring actions.";
                else
                    actions_ui_->ready_for_import(unavailable);
            }
            return unavailable.empty() ? resolve(id) : std::nullopt;
        }, result.message, &restored_ids);
        if (result.ok) refresh_imported_settings(restored_ids);
        else if (!unavailable.empty()) result.message = std::move(unavailable);
    } else {
        result.ok = actions_ui_->restore_legacy_import(result.message);
    }
    if (result.ok) result.message = "Restored the active character's previous settings.";
    result.can_restore = has_character_import_restore();
    return result;
}

std::string ClientApp::character_import_market_error(std::string_view id) const {
    if (id == "BZR.ini") {
        const auto& trader = conn_->trader_state();
        if (trader.trader) return "End trader mode before changing trader prices.";
        if (trader.start_pending) return "Wait for the trader start to finish before changing trader prices.";
        if (trader.end_pending) return "Wait for the server to confirm that trader mode ended before changing trader prices.";
    }
    if (id == "BART.ini" && conn_->barter_window().buyer_mode)
        return "End buyer mode before changing barter settings.";
    return {};
}

void ClientApp::refresh_imported_settings(std::span<const std::string> ids) {
    const auto includes = [&](std::string_view id) { return std::ranges::find(ids, id) != ids.end(); };
    const bool actions = includes("hotbuttons.ini");
    const bool layout = includes("UI.ini");
    const bool chat = includes("chat.ini");
    if (actions || std::ranges::any_of(ids, [](const auto& id) { return id.starts_with("socials/"); })) {
        actions_ui_->reload_imported_actions();
        if (actions) conn_->group_search().filters_loaded = false;
    }
    if (includes("hailstone.ini")) {
        flush_config();
        config_.attach_character(CharacterFiles{actions_ui_->char_ini_path().parent_path()}.settings());
        apply_settings();
    }
    conn_->reload_imported_options(chat, includes("options.ini"), includes("BZR.ini"), includes("BART.ini"));
    if (ui_api_) {
        if (layout && !ui_api_->layout_file().empty()) ui_api_->reload_imported_layout();
        if (chat || layout) ui_api_->reload_chat_colors();
    }
}

} // namespace hailstone::app::client_internal
