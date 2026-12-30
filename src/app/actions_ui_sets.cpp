// Hotbutton sets: CHotButtonWnd::WndNotification's text entry answer (Save hotbutton set) and
// HotButtons_LoadFromIniFile @0x68af20 (the Load / Delete / Clear confirmations' Yes); game/hot_button_sets.h.
#include "app/actions_ui.h"

#include "core/log.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

// The set's file beside the character's hotbuttons.ini (the original's userdata\HB_<n>_<name>_<server>.ini).
std::filesystem::path set_path(const std::filesystem::path& char_ini, std::int32_t file) {
    return char_ini.parent_path() / game::hot_button_set_file(file);
}

} // namespace

void ActionsUi::save_now() {
    ++hotbutton_revision_;
    if (char_ini_path_.empty()) return;
    store_.save(char_ini_);
    sets_.save(char_ini_);
    // Handed over, not waited for: the set commands are played, not edited (the file thread logs a failure).
    char_ini_.save_later(char_ini_path_);
    dirty_ = false;
}

void ActionsUi::save_hot_button_set(net::GameConnection& conn, int bar, const std::string& name) {
    if (bar < 0 || bar >= game::kHotBars) return;
    int n = sets_.begin_save(name);
    if (n < 0) {
        // BuildStringFromEQSTR(8006, itoa(100)), colour 0xd
        messages_.emplace_back(conn.strings().format(game::kStrHbSetLimit, std::vector<std::string>{"100"}), 0xd);
        return;
    }
    if (!char_ini_path_.empty()) {
        const auto path = set_path(char_ini_path_, sets_.at(n).file);
        IniFile file;
        file.load(path);
        game::write_hot_button_set(file, store_, bar);
        file.save_later(path);
    }
    // eqstr 8007 with the name as the entry has it, then 0x5199c0 (sorted, every entry written)
    messages_.emplace_back(conn.strings().format(game::kStrHbSetSaved, std::vector<std::string>{sets_.at(n).name}), 0xf);
    sets_.sort();
    save_now();
}

void ActionsUi::load_hot_button_set(net::GameConnection& conn, int bar, int n) {
    if (bar < 0 || bar >= game::kHotBars || n < 0 || n >= game::kHotButtonSets || !sets_.at(n).in_use) return;
    IniFile file;
    if (!char_ini_path_.empty()) file.load(set_path(char_ini_path_, sets_.at(n).file));
    game::read_hot_button_set(file, store_, bar);
    save_now(); // SaveHotButtonsToIni
    messages_.emplace_back(conn.strings().format(game::kStrHbSetLoaded, std::vector<std::string>{sets_.at(n).name}), 0xf);
}

void ActionsUi::delete_hot_button_set(net::GameConnection& conn, int n) {
    if (n < 0 || n >= game::kHotButtonSets || !sets_.at(n).in_use) return;
    std::string text = conn.strings().format(game::kStrHbSetDeleted, std::vector<std::string>{sets_.at(n).name});
    sets_.remove(n); // not in use, changed, sorted (0x5199c0); the file stays
    save_now();
    messages_.emplace_back(std::move(text), 0xf);
}

void ActionsUi::clear_hot_bar(net::GameConnection& conn, int bar) {
    if (bar < 0 || bar >= game::kHotBars) return;
    game::clear_hot_bar(store_, bar);
    save_now();
    messages_.emplace_back(conn.strings().format(game::kStrHbCleared, std::vector<std::string>{}), 0xf);
}

bool ActionsUi::swap_hot_button_actions(std::span<const ActionSwap> moves, bool validate_only, std::string& error) {
    if (moves.empty()) return true;
    if (char_ini_path_.empty()) {
        error = "No character's hotbuttons are loaded.";
        return false;
    }
    auto matches = [this](const ActionSlot& position, const std::string& spec) {
        return hot_button_spec(position.bar, position.page, position.slot) == spec;
    };
    for (const auto& move : moves) {
        if (move.from == move.to || !matches(move.from, move.from_spec) || !matches(move.to, move.to_spec)) {
            error = "A hotbutton changed while these moves were pending. Review the moves again.";
            return false;
        }
    }
    if (!hotbutton_file_current(error)) return false;
    if (validate_only) return true;

    auto staged = std::make_unique<game::HotButtonStore>(store_);
    auto slot = [&](const ActionSlot& position) -> game::HotButton& {
        return staged->at(position.bar, position.page, position.slot);
    };
    for (const auto& move : moves) std::swap(slot(move.from), slot(move.to));
    return save_hotbutton_edits(std::move(*staged), error);
}

bool ActionsUi::hotbutton_file_current(std::string& error) const {
    // A first save can still be in the writer's queue before the path exists. Check the queued text first.
    std::error_code ec;
    IniFile disk;
    const bool loaded = disk.load(char_ini_path_, kCharIniWhitespace);
    if ((!loaded && (std::filesystem::exists(char_ini_path_, ec) || ec)) || disk.to_string() != char_ini_.to_string()) {
        error = "The character's hotbutton file changed. Review the changes after reloading it.";
        return false;
    }
    return true;
}

bool ActionsUi::save_hotbutton_edits(game::HotButtonStore&& staged, std::string& error) {
    IniFile ini = char_ini_;
    staged.save(ini);
    sets_.save(ini);
    if (!ini.save(char_ini_path_)) {
        error = "Hailstone could not save the hotbutton changes.";
        return false;
    }
    // Do not clear dirty_: a pending Lua social edit still has its own file to save.
    char_ini_ = std::move(ini);
    store_ = std::move(staged);
    ++hotbutton_revision_;
    return true;
}

} // namespace hailstone::app
