// The Hotbar Manager's key bindings (docs/dev-ui.md): a draft of the key map the manager's overlay
// edits slot by slot, its key capture, conflict questions and the per-bank write to the character's settings.
#include "app/actions_ui.h"

#include <algorithm>

#include "core/config.h"
#include "platform/window.h"

namespace hailstone::app {

namespace {

using Bank = ActionsUi::BindingBank;

int hotbar_command(int bar, int slot) {
    if (bar < 0 || bar >= game::kHotBars || slot < 0 || slot >= game::kHotButtons) return -1;
    return static_cast<int>(game::KeyCommand::HOT1_1) + bar * game::kHotButtons + slot;
}

std::vector<Bank> matching_banks(const game::KeyMap& map, const game::KeyCombo& key, int except_command) {
    std::vector<Bank> matches;
    if (!key.bound()) return matches;
    for (int command = 0; command < game::kKeySlots; ++command) {
        if (command == except_command || !game::named_key_command(command)) continue;
        for (int bank = 0; bank < 2; ++bank)
            if (map.binding(command, bank) == key) matches.push_back({command, bank});
    }
    return matches;
}

std::vector<Bank> changed_banks(const game::KeyMap& before, const game::KeyMap& after) {
    std::vector<Bank> changes;
    for (int command = 0; command < game::kKeySlots; ++command) {
        if (!game::named_key_command(command)) continue;
        for (int bank = 0; bank < 2; ++bank)
            if (before.binding(command, bank) != after.binding(command, bank)) changes.push_back({command, bank});
    }
    return changes;
}

bool rebinding_still_valid(const game::KeyMap& before, const game::KeyMap& current, const game::KeyMap& draft,
                           const std::vector<Bank>& changes) {
    for (auto [command, bank] : changes) {
        const auto& key = draft.binding(command, bank);
        const auto& now = current.binding(command, bank);
        if (now != before.binding(command, bank) && now != key) return false;
        for (auto owner : matching_banks(current, key, command))
            if (before.binding(owner.command, owner.bank) != key &&
                std::ranges::find(changes, owner) == changes.end()) return false;
    }
    return true;
}

void assign_key(game::KeyMap& draft, Bank target, const game::KeyCombo& key) {
    if (key.bound() && draft.binding(target.command, 1 - target.bank) == key)
        draft.bind(target.command, 1 - target.bank, {});
    draft.bind(target.command, target.bank, key);
}

bool capture_modifier(std::uint8_t code) {
    return code == 0x2a || code == 0x36 || code == 0x1d || code == 0x9d || code == 0x38 || code == 0xb8;
}

} // namespace

void ActionsUi::capture_key(int command, int bank, bool escape_clears) {
    // The Options page owns its existing capture and persistence semantics.
    cancel_diagnostic_capture();
    finish_hotbar_bindings(false);
    capture_ = {command, bank, escape_clears};
}

void ActionsUi::open_hotbar_bindings() {
    cancel_key_capture();
    cancel_diagnostic_capture();
    if (!hotbar_bindings_) {
        // Assigned, not emplace(): Clang takes HotbarBindings (a nested struct with default member initializers) for
        // one with no default constructor there.
        hotbar_bindings_ = HotbarBindings{};
        auto& edit = *hotbar_bindings_;
        edit.baseline = keymap_;
        edit.draft = keymap_;
    }
    auto& edit = *hotbar_bindings_;
    if (edit.checkpoint) return;
    edit.checkpoint = edit.draft;
    edit.renewed = true;
    edit.accepts_keys = true;
}

void ActionsUi::finish_hotbar_bindings(bool keep) {
    if (!hotbar_bindings_ || !hotbar_bindings_->checkpoint) return;
    auto& edit = *hotbar_bindings_;
    if (!keep) edit.draft = std::move(*edit.checkpoint);
    edit.checkpoint.reset();
    edit.target = {};
    edit.capture = {};
    edit.renewed = false;
    edit.accepts_keys = false;
}

void ActionsUi::cancel_hotbar_bindings() { hotbar_bindings_.reset(); }

void ActionsUi::discard_hotbar_bindings() {
    if (hotbar_bindings_dirty()) messages_.push_back({"Your unapplied hotbar key bindings were discarded.", 0xd});
    hotbar_bindings_.reset();
}

bool ActionsUi::refresh_hotbar_binding_capture(bool accepts_keys) {
    if (!hotbar_bindings_ || !hotbar_bindings_->checkpoint) return false;
    hotbar_bindings_->renewed = true;
    hotbar_bindings_->accepts_keys = accepts_keys;
    return true;
}

bool ActionsUi::target_hotbar_binding(int bar, int slot, int bank) {
    const int command = hotbar_command(bar, slot);
    if (command < 0 || bank < 0 || bank > 1 || !hotbar_bindings_ || !hotbar_bindings_->checkpoint) return false;
    auto& edit = *hotbar_bindings_;
    if (!edit.capture.conflicts.empty() || edit.capture.escape) return false;
    const Bank target{command, bank};
    if (edit.target == target) return true;
    edit.target = target;
    edit.capture = {};
    return true;
}

const ActionsUi::BindingCapture* ActionsUi::hotbar_binding_capture() const {
    return hotbar_bindings_ && hotbar_bindings_->checkpoint ? &hotbar_bindings_->capture : nullptr;
}

const game::KeyCombo& ActionsUi::hotbar_binding(int bar, int slot, int bank) const {
    const auto& map = hotbar_bindings_ ? hotbar_bindings_->draft : keymap_;
    return map.binding(hotbar_command(bar, slot), bank);
}

void ActionsUi::clear_hotbar_binding() {
    if (!hotbar_bindings_ || !hotbar_bindings_->checkpoint) return;
    auto& edit = *hotbar_bindings_;
    if (edit.target.command < 0 || !edit.capture.conflicts.empty()) return;
    assign_key(edit.draft, edit.target, {});
    edit.capture = {};
    edit.capture.message = "Assignment cleared.";
}

void ActionsUi::resolve_hotbar_binding(BindingDecision decision) {
    if (!hotbar_bindings_ || !hotbar_bindings_->checkpoint) return;
    auto& edit = *hotbar_bindings_;
    if (edit.capture.conflicts.empty()) return;
    if (decision == BindingDecision::Move)
        for (auto [command, bank] : edit.capture.conflicts) edit.draft.bind(command, bank, {});
    if (decision != BindingDecision::Cancel) assign_key(edit.draft, edit.target, edit.capture.key);
    edit.capture = {};
    edit.capture.message = decision == BindingDecision::Cancel ? "Assignment cancelled." : "Assignment updated.";
}

bool ActionsUi::hotbar_bindings_dirty() const {
    return hotbar_bindings_ && !changed_banks(hotbar_bindings_->baseline, hotbar_bindings_->draft).empty();
}

bool ActionsUi::apply_hotbar_bindings(std::string& error) {
    error.clear();
    if (!hotbar_bindings_) return true;
    const auto& edit = *hotbar_bindings_;
    if (edit.checkpoint) {
        error = "Finish binding mode before applying your changes.";
        return false;
    }
    if (!save_key_edits(edit.baseline, edit.draft, error)) return false;
    cancel_hotbar_bindings();
    return true;
}

bool ActionsUi::begin_diagnostic_capture() {
    if (!physical_keyboard_ || read_only_ || capture_.command >= 0 || hotbar_binding_capture() || diagnostic_capture_)
        return false;
    diagnostic_capture_ = game::KeyCombo{};
    diagnostic_renewed_ = true;
    return true;
}

std::optional<game::KeyCombo> ActionsUi::take_diagnostic_capture() {
    if (!diagnostic_capture_) return std::nullopt;
    diagnostic_renewed_ = true;
    if (!diagnostic_capture_->bound()) return std::nullopt;
    return std::exchange(*diagnostic_capture_, game::KeyCombo{});
}

bool ActionsUi::apply_diagnostic_bindings(const game::KeyMap& before, const game::KeyMap& draft, std::string& error) {
    if (read_only_) {
        error = "This character's bindings are read-only.";
        return false;
    }
    if (hotbar_bindings_ && (hotbar_bindings_->checkpoint || hotbar_bindings_dirty())) {
        error = "Finish editing keys in Hotbar Manager first.";
        return false;
    }
    if (!save_key_edits(before, draft, error)) return false;
    cancel_hotbar_bindings();
    cancel_key_capture();
    return true;
}

bool ActionsUi::save_key_edits(const game::KeyMap& before, const game::KeyMap& draft, std::string& error) {
    auto changes = changed_banks(before, draft);
    if (changes.empty()) return true;
    // Sharing a ping's default makes it explicit on disk. Otherwise loading an old profile
    // would give the other action priority and undo a deliberate Share after a restart.
    for (int command = game::kPingKeyFirst; command < game::kKeySlots; ++command) {
        const auto& key = draft.binding(command, 0);
        if (key.bound() && key == draft.default_binding(command, 0) && key == before.binding(command, 0) &&
            matching_banks(before, key, command).empty() != matching_banks(draft, key, command).empty())
            changes.push_back({command, 0});
    }
    auto conflict = [&] {
        error = "Bindings changed elsewhere. Revert and review the affected chords again.";
        return false;
    };
    if (!rebinding_still_valid(before, keymap_, draft, changes)) return conflict();

    // Persist only edited banks in the file that owns them, with the existing atomic config writer.
    const auto& path = config_.character_path().empty() ? config_path_ : config_.character_path();
    Config saved;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    auto save_error = [&] {
        error = "Could not save keyboard bindings. Your draft is still open.";
        return false;
    };
    if (ec || (exists && !saved.load(path))) return save_error();
    if (exists) {
        game::KeyMap disk;
        disk.reset_defaults(saved.get_bool("UseWASDDefault", true));
        disk.load(saved);
        if (!rebinding_still_valid(before, disk, draft, changes)) return conflict();
    } else if (!config_.get_bool("UseWASDDefault", true)) {
        saved.set_bool("UseWASDDefault", false);
    }

    auto merged = keymap_;
    for (auto [command, bank] : changes) merged.bind(command, bank, draft.binding(command, bank));
    for (auto [command, bank] : changes) merged.save_binding(saved, command, bank);
    if (!saved.save_now(path)) return save_error(); // (waits for the file thread: a failure keeps the draft open)
    for (auto [command, bank] : changes) merged.save_binding(config_, command, bank);
    keymap_ = std::move(merged);
    keymap_.release_all(pending_key_releases_);
    return true;
}

bool ActionsUi::process_binding_keys(const platform::InputState& in, std::vector<game::KeyMap::Event>& out) {
    auto* edit = hotbar_binding_capture() ? &*hotbar_bindings_ : nullptr;
    if (!edit && !diagnostic_capture_) return false;
    keymap_.release_all(out);
    // Losing the window's focus (an alt-tab) ends the capture but keeps what this visit assigned; a frame the overlay
    // did not renew (it closed) undoes the visit's assignments.
    if (edit) {
        if (!in.focused || !std::exchange(edit->renewed, false)) {
            finish_hotbar_bindings(!in.focused);
            return true;
        }
        if (!edit->accepts_keys) return true;
    } else {
        if (!in.focused || !std::exchange(diagnostic_renewed_, false)) {
            cancel_diagnostic_capture();
            return true;
        }
        if (diagnostic_capture_->bound()) return true;
    }

    // InputState reports modifiers as of the end of the frame. Replay transitions so a quick chord still binds
    // with the modifiers held when its physical key went down, even if all keys went up before the next frame.
    auto down = in.key_down;
    for (auto event = in.key_events.rbegin(); event != in.key_events.rend(); ++event)
        if (!event->repeat && capture_modifier(event->code)) down[event->code] = !event->down;
    for (auto event : in.key_events) {
        if (event.repeat) continue;
        if (capture_modifier(event.code)) {
            down[event.code] = event.down;
            continue;
        }
        if (!event.down || !event.code) continue;
        const game::KeyCombo key{event.code, down[0x2a] || down[0x36], down[0x1d] || down[0x9d], down[0x38] || down[0xb8]};
        if (!edit) {
            diagnostic_capture_ = event.code == 0x01 ? game::KeyCombo{0x01} : key;
            break;
        }
        if (event.code == 0x01) { // Escape cancels the question first, or asks the overlay to cancel this visit.
            if (edit->capture.conflicts.empty()) edit->capture.escape = true;
            else resolve_hotbar_binding(BindingDecision::Cancel);
            break;
        }
        if (edit->target.command < 0 || !edit->capture.conflicts.empty()) continue;
        if (key.code == 0x0f && !key.ctrl && !key.alt) continue; // Tab and Shift+Tab navigate the overlay.
        if (game::is_reserved_key(key)) {
            edit->capture.message = "That key is reserved.";
            break;
        }
        edit->capture = {key, matching_banks(edit->draft, key, edit->target.command), {}, false};
        if (edit->capture.conflicts.empty()) {
            assign_key(edit->draft, edit->target, key);
            edit->capture.message = "Assignment updated.";
        }
        break;
    }
    return true;
}

} // namespace hailstone::app
