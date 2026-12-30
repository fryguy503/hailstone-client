#include "app/key_diagnostics.h"

#include <algorithm>
#include <format>
#include <utility>

#include "app/actions_ui.h"
#include "app/lua_ui.h"
#include "game/chat_input.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

// ClientApp's key dispatch ignores both cycle-reply commands during gameplay. The chat edit box
// handles Tab and Shift+Tab itself. In particular, Tab is also Target nearest NPC by default.
bool chat_only(int cmd) {
    return cmd == static_cast<int>(game::KeyCommand::CYCLEREPLY) ||
           cmd == static_cast<int>(game::KeyCommand::CYCLEREPLY_BACK);
}

// Capture and Move must agree about which gameplay actions can own a saved shortcut.
bool editable(int cmd) {
    return game::named_key_command(cmd) && !chat_only(cmd) && !game::key_command_dropped(cmd);
}

std::string label(const UiHost& host, int command) {
    if (auto id = game::command_label_eqstr(command); id && host.conn) {
        auto text = host.conn->strings().format(id, {});
        if (!text.empty()) return text;
    }
    if (command == static_cast<int>(game::KeyCommand::TOGGLE_MAILCOMPWIN)) return "Compose mail";
    return game::command_label_fallback(command);
}

std::string short_label(const KeyDiagnosticChoice& choice) {
    if (choice.command == static_cast<int>(game::KeyCommand::INVENTORY)) return "Inventory";
    return choice.label;
}

std::string shortcut(game::KeyCombo key) {
    return key.bound() ? game::key_text(key) : std::string{};
}

void show_key(KeyDiagnosticRow& row, game::KeyCombo key) {
    row.key = shortcut(key);
    row.key_code = key.code;
}

bool owns(const game::KeyMap& map, int command, game::KeyCombo key) {
    return map.binding(command, 0) == key || map.binding(command, 1) == key;
}

void describe_conflict(KeyDiagnosticRow& row) {
    const auto count = std::ranges::count_if(row.choices, &KeyDiagnosticChoice::owns);
    if (count < 2 || row.resolved) {
        row.reason = "Review your changes before applying.";
        return;
    }
    row.reason = count == 2 ? "This shortcut runs both actions." : std::format("This shortcut runs {} actions.", count);
    for (auto& choice : row.choices) {
        if (!choice.owns) continue;
        if (count > 2) {
            choice.action = "Keep " + row.key + " here";
            choice.hint = std::format("Remove {} from the other {} actions.", row.key, count - 1);
            continue;
        }
        const auto& other = *std::ranges::find_if(row.choices, [&](const auto& c) {
            return c.owns && c.command != choice.command;
        });
        const auto& retained = other.primary == row.key ? other.alternate : other.primary;
        choice.action = "Remove " + row.key + " from " + short_label(other);
        choice.hint = short_label(other) + (retained.empty() || retained == row.key ? " will be unbound." : " stays on " + retained + ".");
    }
}

KeyDiagnosticRow conflict(const UiHost& host, const game::KeyMap& map, game::KeyCombo key) {
    KeyDiagnosticRow row;
    row.kind = "conflict";
    row.id = std::format("c{}", key.to_int());
    show_key(row, key);
    for (int cmd : game::listed_commands()) {
        if (chat_only(cmd)) continue;
        const auto primary = map.binding(cmd, 0), alternate = map.binding(cmd, 1);
        if (primary != key && alternate != key) continue;
        row.id += std::format("/{}", cmd);
        auto& option = row.choices.emplace_back();
        option.owns = true;
        option.command = cmd;
        option.key = key;
        option.label = label(host, cmd);
        option.primary = shortcut(primary);
        option.alternate = shortcut(alternate);
    }
    const auto count = row.choices.size();
    if (count < 2) return row;
    row.title = short_label(row.choices[0]) + " + " + short_label(row.choices[1]);
    if (count > 2) row.title += std::format(" + {}", count - 2);
    describe_conflict(row);
    return row;
}

KeyDiagnosticRow broken(const game::KeyMap& map, HotbuttonDiagnostic link) {
    KeyDiagnosticRow row;
    row.kind = "broken";
    row.id = std::format("b{}/{}/{}", link.bar, link.page, link.slot);
    row.title = std::move(link.title);
    row.reason = std::move(link.reason);
    int cmd = static_cast<int>(game::KeyCommand::HOT1_1) + link.bar * game::kHotButtons + link.slot;
    auto key = map.binding(cmd, 0);
    show_key(row, key.bound() ? key : map.binding(cmd, 1));
    for (const auto& replacement : link.choices) {
        auto& option = row.choices.emplace_back();
        option.label = replacement.label;
        option.detail = replacement.detail;
        if (replacement.button.type == game::HotButtonType::SpellGem) option.gem = replacement.button.slot + 1;
        option.action = replacement.button.empty() ? "Clear hotbutton" : "Link to " + option.label;
        option.hint = option.detail;
    }
    row.link = std::move(link);
    return row;
}

const std::string& identity(const KeyDiagnosticRow& row) {
    return row.kind == "broken" ? row.link.identity : row.id;
}

} // namespace

void KeyDiagnostics::close() {
    cancel_capture();
    edits_.clear();
    shared_.clear();
    valid_ = false;
    view_.rows.clear();
    view_.selected = view_.pending = view_.remaining = 0;
    ++view_.revision;
}

const KeyDiagnosticView& KeyDiagnostics::view(UiHost& host) {
    const std::string_view character = host.conn ? std::string_view(host.conn->character_name()) : std::string_view{};
    if (owner_ != host.actions || character != view_.character ||
        (host.actions && character_path_ != host.actions->char_ini_path())) {
        owner_ = host.actions;
        close();
        character_path_ = owner_ ? owner_->char_ini_path() : std::filesystem::path{};
        view_.character = character;
        kept_.clear();
    }
    // Keep indices stable while reviewing. Apply revalidates against both the live state and the saved files.
    if (view_.capture_choice) poll_capture(host);
    if (!valid_ || (owner_ && !view_.pending && !view_.capture_choice &&
                    (!before_.same_bindings(owner_->keymap()) || links_ != hotbutton_diagnostics_revision(host))))
        scan(host);
    return view_;
}

void KeyDiagnostics::scan(UiHost& host) {
    std::string selected;
    if (view_.selected) selected = view_.rows[static_cast<std::size_t>(view_.selected - 1)].id;
    close();
    valid_ = true;
    if (!owner_) return;
    before_ = owner_->keymap();
    links_ = hotbutton_diagnostics_revision(host);
    auto add = [&](KeyDiagnosticRow row) {
        if (kept_.contains(identity(row))) return;
        if (row.id == selected) view_.selected = static_cast<int>(view_.rows.size()) + 1;
        view_.rows.push_back(std::move(row));
    };
    for (auto code : before_.shared_combos()) {
        auto row = conflict(host, before_, game::KeyCombo::from_int(code));
        if (row.choices.size() >= 2) add(std::move(row));
    }
    for (auto& link : scan_hotbuttons(host)) add(broken(before_, std::move(link)));
    if (!view_.selected && !view_.rows.empty()) view_.selected = 1;
    view_.remaining = static_cast<int>(view_.rows.size());
}

game::KeyMap KeyDiagnostics::draft() const {
    auto map = before_;
    for (const auto& [slot, key] : edits_) map.bind(slot.first, slot.second, key);
    for (const auto& row : view_.rows) {
        if (row.kind != "conflict" || row.staged <= 0) continue;
        const auto& keep = row.choices[static_cast<std::size_t>(row.staged - 1)];
        for (const auto& other : row.choices)
            if (other.command != keep.command)
                for (int bank = 0; bank < 2; ++bank)
                    if (map.binding(other.command, bank) == keep.key) map.bind(other.command, bank, {});
    }
    return map;
}

void KeyDiagnostics::refresh() {
    const auto map = draft();
    view_.pending = static_cast<int>(edits_.size());
    view_.remaining = 0;
    for (auto& row : view_.rows) {
        if (row.staged >= 0) ++view_.pending;
        if (row.kind == "conflict") {
            row.edited = false;
            int owners = 0;
            for (auto& choice : row.choices) {
                const int cmd = choice.command;
                choice.primary = shortcut(map.binding(cmd, 0));
                choice.alternate = shortcut(map.binding(cmd, 1));
                choice.primary_changed = map.binding(cmd, 0) != before_.binding(cmd, 0);
                choice.alternate_changed = map.binding(cmd, 1) != before_.binding(cmd, 1);
                if (edits_.contains({cmd, 0}) || edits_.contains({cmd, 1})) row.edited = true;
                choice.owns = owns(map, cmd, choice.key);
                if (choice.owns) ++owners;
            }
            row.resolved = owners < 2 || shared_.contains(row.choices.front().key.to_int());
            describe_conflict(row);
        } else {
            const int cmd = static_cast<int>(game::KeyCommand::HOT1_1) + row.link.bar * game::kHotButtons + row.link.slot;
            auto key = map.binding(cmd, 0);
            show_key(row, key.bound() ? key : map.binding(cmd, 1));
        }
        if (row.staged < 0 && !row.resolved) ++view_.remaining;
    }
    ++view_.revision;
}

void KeyDiagnostics::cancel_capture() {
    if (!view_.capture_choice) return;
    if (owner_) owner_->cancel_diagnostic_capture();
    view_.capture_choice = view_.capture_bank = 0;
    view_.capture_message.clear();
    view_.capture_key.clear();
    view_.conflicts.clear();
    proposed_ = {};
    ++view_.revision;
}

void KeyDiagnostics::poll_capture(UiHost& host) {
    if (!owner_->diagnostic_capture_active() || !host.in_game || !host.trusted_ui) {
        cancel_capture();
        return;
    }
    const auto key = owner_->take_diagnostic_capture();
    if (!key) return;
    if (key->code == 0x01) {
        cancel_capture();
        return;
    }
    if (proposed_.bound()) return; // The collision question owns the keyboard until a decision or Escape.
    ++view_.revision;
    if (game::is_reserved_key(*key)) {
        view_.capture_message = "That key is reserved. Try another.";
        return;
    }
    const auto& row = view_.rows[static_cast<std::size_t>(view_.selected - 1)];
    const int command = row.choices[static_cast<std::size_t>(view_.capture_choice - 1)].command;
    const int bank = view_.capture_bank - 1;
    const auto map = draft();
    if (map.binding(command, bank) == *key) {
        cancel_capture();
        return;
    }
    // Only the original unnamed slots hold chat starters and character select keys.
    for (int slot = game::kKeyCommands; slot < game::kPingKeyFirst; ++slot) {
        if (game::chat_key(slot).action == game::ChatKeyAction::InsertCharacter && owns(map, slot, *key)) {
            view_.capture_message = shortcut(*key) + " opens chat. Try another key.";
            return;
        }
    }
    // Some live commands (e.g. Compose mail) have a saved bank but no row in Options.
    for (int cmd = 0; cmd < game::kKeySlots; ++cmd)
        if (cmd != command && editable(cmd) && owns(map, cmd, *key))
            view_.conflicts.push_back(label(host, cmd));
    if (view_.conflicts.empty()) {
        assign(host, command, bank, *key, false);
        return;
    }
    proposed_ = *key;
    view_.capture_key = shortcut(*key);
    view_.capture_message.clear();
}

void KeyDiagnostics::assign(UiHost& host, int command, int bank, game::KeyCombo key, bool move) {
    auto map = draft();
    const auto old = map.binding(command, bank);
    cancel_capture();
    if (old == key) return;
    auto edit = [&](int cmd, int slot, game::KeyCombo value) {
        map.bind(cmd, slot, value);
        if (before_.binding(cmd, slot) == value) edits_.erase({cmd, slot});
        else edits_[{cmd, slot}] = value;
    };
    // A command may occur in multiple rows. Preserve a previous quick fix as bank edits if this
    // assignment changes its owners, so a later undo cannot resurrect a key we just moved.
    bool kept_old = shared_.contains(old.to_int());
    for (auto& row : view_.rows) {
        if (row.kind != "conflict" || row.staged < 0) continue;
        const auto chord = row.choices.front().key;
        if (chord != old && chord != key) continue;
        if (chord == old && row.staged == 0) kept_old = true;
        row.staged = -1;
        const auto without = draft();
        for (const auto& choice : row.choices)
            for (int slot = 0; slot < 2; ++slot)
                if (without.binding(choice.command, slot) == chord && map.binding(choice.command, slot) != chord)
                    edit(choice.command, slot, {});
    }
    if (key.bound()) {
        for (int cmd = 0; cmd < game::kKeySlots; ++cmd) {
            if (!editable(cmd) || (cmd != command && !move)) continue;
            for (int slot = 0; slot < 2; ++slot)
                if (map.binding(cmd, slot) == key) edit(cmd, slot, {});
        }
    }
    edit(command, bank, key);
    // Keep an intentional share when an owner leaves it. Never approve an added owner implicitly.
    auto remember = [&](game::KeyCombo chord, bool approved) {
        shared_.erase(chord.to_int());
        if (!approved || !chord.bound()) return;
        auto group = conflict(host, map, chord);
        if (group.choices.size() < 2) return;
        const auto original = std::ranges::find(view_.rows, group.id, &KeyDiagnosticRow::id);
        if (original != view_.rows.end()) original->staged = 0;
        else shared_[chord.to_int()] = std::move(group.id);
    };
    remember(old, kept_old);
    remember(key, !move);
    refresh();
}

std::string KeyDiagnostics::action(UiHost& host, std::string_view op, int row, int choice, std::int64_t revision) {
    if (!host.trusted_ui || !host.in_game || !host.actions) return "Keybinding diagnostics are unavailable.";
    view(host);
    if (op == "revert" || op == "rescan") {
        if (op == "rescan") {
            if (view_.pending) return "Apply or revert pending changes before rescanning.";
            kept_.clear();
        }
        scan(host);
        return {};
    }
    if (op == "apply") {
        if (view_.capture_choice) return "Finish assigning a key first.";
        return view_.pending ? apply(host) : std::string{};
    }
    if (revision != view_.revision || row <= 0 || row > static_cast<int>(view_.rows.size()))
        return "The list changed. Select the issue again.";
    auto& item = view_.rows[static_cast<std::size_t>(row - 1)];
    if (view_.capture_choice) {
        if (op == "cancelCapture") {
            cancel_capture();
            return {};
        }
        if (row != view_.selected || choice != view_.capture_choice || !proposed_.bound() ||
            (op != "move" && op != "share")) return "Finish assigning a key first.";
        assign(host, item.choices[static_cast<std::size_t>(choice - 1)].command, view_.capture_bank - 1, proposed_, op == "move");
        return {};
    }
    if (op == "capturePrimary" || op == "captureAlternate" || op == "clearPrimary" || op == "clearAlternate") {
        if (item.kind != "conflict" || item.staged >= 0 || choice < 1 || choice > static_cast<int>(item.choices.size()))
            return "Select an editable binding.";
        const int bank = op.ends_with("Primary") ? 0 : 1;
        if (op.starts_with("capture")) {
            if (host.display_presents || host.box_call) return "Use the character's local client to capture a key.";
            if (!owner_->begin_diagnostic_capture()) return "Finish editing keys in the other window first.";
            view_.capture_choice = choice;
            view_.capture_bank = bank + 1;
        } else {
            assign(host, item.choices[static_cast<std::size_t>(choice - 1)].command, bank, {}, false);
        }
    } else if (op == "stage") {
        if (choice < -1 || choice > static_cast<int>(item.choices.size())) return "Invalid repair.";
        if (item.kind == "conflict" && choice >= 0 &&
            (item.resolved || (choice && !item.choices[static_cast<std::size_t>(choice - 1)].owns)))
            return "Select an action that still uses this shortcut.";
        item.staged = choice;
        refresh();
    } else if (op != "select") return "Unknown diagnostic action.";
    view_.selected = row;
    ++view_.revision;
    return {};
}

std::string KeyDiagnostics::apply(UiHost& host) {
    const auto bindings = draft();
    std::vector<HotbuttonRepair> repairs;
    for (const auto& row : view_.rows) {
        if (row.staged <= 0 || row.kind != "broken") continue;
        auto i = static_cast<std::size_t>(row.staged - 1);
        const auto& link = row.link;
        const auto& replacement = link.choices[i];
        repairs.push_back({link.bar, link.page, link.slot, link.identity, replacement.button, replacement.target});
    }
    const bool keys = !before_.same_bindings(bindings);
    if (keys && !before_.same_bindings(owner_->keymap())) return "Bindings changed. Revert and review them again.";
    std::string error;
    if (keys && !apply_hotbutton_repairs(host, repairs, true, error)) return error;
    if (keys && !owner_->apply_diagnostic_bindings(before_, bindings, error)) return error;
    if (!apply_hotbutton_repairs(host, repairs, false, error)) {
        // Keys and hotbuttons live in separate files. Restore the edited banks if the second write fails.
        std::string rollback;
        if (keys && !owner_->apply_diagnostic_bindings(bindings, before_, rollback)) {
            scan(host);
            return "Keyboard bindings were saved, but hotbuttons were not. " + error;
        }
        return error;
    }
    for (const auto& [code, id] : shared_) kept_.insert(id);
    for (const auto& row : view_.rows) {
        if (row.staged != 0) continue;
        if (row.kind == "conflict") kept_.insert(conflict(host, bindings, row.choices.front().key).id);
        else kept_.insert(identity(row));
    }
    scan(host);
    return {};
}

} // namespace hailstone::app
