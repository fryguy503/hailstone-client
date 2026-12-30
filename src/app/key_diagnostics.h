#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/hotbutton_diagnostics.h"
#include "game/keymap.h"

namespace hailstone::app {

class ActionsUi;

// Rows and choices are indexed by the UI, but only native code supplies commands, key values and hotbutton links.
struct KeyDiagnosticChoice {
    std::string label, detail, primary, alternate, action, hint;
    int gem = 0;
    int command = -1;
    game::KeyCombo key;
    bool owns = false, primary_changed = false, alternate_changed = false;
};

struct KeyDiagnosticRow {
    std::string kind, id, title, reason, key;
    int key_code = 0, staged = -1;
    bool edited = false, resolved = false;
    std::vector<KeyDiagnosticChoice> choices;
    HotbuttonDiagnostic link{};
};

struct KeyDiagnosticView {
    std::string character;
    std::vector<KeyDiagnosticRow> rows;
    std::int64_t revision = 0;
    int pending = 0, remaining = 0, selected = 0;
    int capture_choice = 0, capture_bank = 0;
    std::string capture_key, capture_message;
    std::vector<std::string> conflicts;
};

class KeyDiagnostics {
public:
    const KeyDiagnosticView& view(UiHost& host);
    std::string action(UiHost& host, std::string_view op, int row = 0, int choice = 0, std::int64_t revision = 0);
    void close();

private:
    KeyDiagnosticView view_;
    ActionsUi* owner_ = nullptr;
    std::filesystem::path character_path_;
    std::set<std::string> kept_;
    game::KeyMap before_;
    // Direct edits follow the command across rows. Quick removals layer on top until undone or applied.
    std::map<std::pair<int, int>, game::KeyCombo> edits_;
    std::map<std::int32_t, std::string> shared_;
    game::KeyCombo proposed_;
    HotbuttonDiagnosticsRevision links_;
    bool valid_ = false;
    void scan(UiHost& host);
    game::KeyMap draft() const;
    void refresh();
    void cancel_capture();
    void poll_capture(UiHost& host);
    void assign(UiHost& host, int command, int bank, game::KeyCombo key, bool move);
    std::string apply(UiHost& host);
};

} // namespace hailstone::app
