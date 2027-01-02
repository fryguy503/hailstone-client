#include "app/window_commands.h"

#include <cctype>
#include <format>
#include <vector>

#include <imgui.h>

#include "app/actions_ui.h"
#include "app/chat_tabs_command.h"
#include "app/lua_ui.h"
#include "app/lua_ui_augment_manager.h"
#include "core/msvc_atoi.h"
#include "game/hotbuttons.h"
#include "game/option_commands.h"
#include "game/slash_commands.h"
#include "game/xtarget.h"
#include "mq/chat_text_filter.h"
#include "connection/game_connection.h"

namespace hailstone::app {

namespace {

// Cmd_xtarget @0x4e4780 (the usage: Cmd_xtarget_PrintUsage @0x4e3530). Up to three
// words (GetNextCmdArg). A first word starting with a digit targets that slot (1-based); "show" (any prefix of it)
// shows the window with "on", hides it with "off", else toggles it; "target <n>" targets slot n; "add" puts the
// target (a player 2, an NPC 3, by name) in the first auto hater slot; "remove" turns the last specific slot back
// into an auto hater, "remove target" every specific slot holding the target; "set <n> <type or name>" sets slot n
// to a type (XTarget_ParseTargetType; CurrentTarget takes the target) or to an existing player or NPC by that
// name; "auto" (any prefix) sets the auto add flag ("on", "off", else toggled), which the window stores.
void xtarget_command(net::GameConnection& c, UiApi* ui, const std::string& args) {
    const std::uint32_t expansions = c.profile() ? c.profile()->expansions : 0;
    if (!(expansions & 0x8000)) {
        c.show_chat("In order to gain access to this feature, you must purchase the EverQuest expansion: Underfoot.");
        return;
    }
    auto usage = [&] {
        static constexpr std::pair<const char*, int> kUsage[] = {
            {"/xtarget USAGE:", 15},
            {"/xtarget show <on/off>", 15},
            {" /xtarget show is used to toggle the visiblity of the window", 15},
            {"\t---example: /xtarget show on", 15},
            {"", -1},
            {"/xtarget set <slot> <role>", 15},
            {"OR: /xtarget set <slot> <player_name>", 15},
            {" /xtarget set is used to assign a role, player, or NPC to a specific slot", 15},
            {"\t---example: /xtarget set 3 grouptank ", 15},
            {"\t---example: /xtarget set 3 Lorudan ", 15},
            {"", -1},
            {"/xtarget target <slot>", 15},
            {" /xtarget target is used to select a target at a specific slot", 15},
            {"\t---example: /xtarget target 7", 15},
            {"\t---shortcut example: /xtarget 7", 15},
            {"", -1},
            {"/xtarget auto <on/off>", 15},
            {" /xtarget auto is used to toggle auto-hater-targeting", 15},
            {"\t---example: /xtarget auto on", 15},
            {"", -1},
            {"/xtarget add", 15},
            {" /xtarget add will add current target to your next available slot", 15},
            {"", -1},
            {"/xtarget remove", 15},
            {" /xtarget remove will remove the last added target", 15},
            {"\t---example: /xtarget remove", 15},
            {" /xtarget remove target will remove targeted player from slots not using rolls (specific PC/NPC slots)", 15},
            {"\t---example: /xtarget remove target", 15},
        };
        for (auto [text, color] : kUsage) c.show_chat(text, color < 0 ? 0u : static_cast<std::uint32_t>(color));
    };
    if (args.empty()) {
        c.show_chat("You must enter a valid Extended Target command.", 0xd);
        usage();
        return;
    }
    std::string word[3];
    std::string_view rest = args;
    for (auto& w : word) {
        w = game::next_cmd_arg(rest).substr(0, 0x7f);
        if (w.empty()) break;
    }
    auto prefix = [](const std::string& w, std::string_view of, std::size_t n) { // strnicmp(w, of, n) == 0
        for (std::size_t i = 0; i < n; ++i) {
            char a = i < w.size() ? w[i] : 0, b = i < of.size() ? of[i] : 0;
            if (std::tolower(static_cast<unsigned char>(a)) != std::tolower(static_cast<unsigned char>(b))) return false;
            if (!a) break;
        }
        return true;
    };
    auto digit = [](const std::string& w) { return !w.empty() && w[0] >= '0' && w[0] <= '9'; }; // Utf8IsDigit
    const game::XTargetState& list = c.xtargets();
    const int count = static_cast<int>(list.slots.size());
    auto range = [&] {
        c.show_chat(std::format("Slot_number must be between 1 and {} (your current maximum number of slots).", count));
    };
    auto target_slot = [&](const std::string& w) {
        // In 64 bits: "2147483648" is INT_MIN, and INT_MIN - 1 overflowed.
        const std::int64_t n = std::int64_t{core::msvc_atoi(w)} - 1;
        if (n < 0 || n >= count) return range();
        c.target_xtarget(static_cast<int>(n));
    };
    auto incorrect = [&] { c.show_chat("Incorrect Usage. Type /xtarget for correct usage.", 0xd); };
    const game::Spawn* target = nullptr;
    if (auto it = c.world().spawns.find(c.world().target_id); it != c.world().spawns.end()) target = &it->second;
    // A player 2, an NPC 3; corpses none.
    auto specific = [](const game::Spawn& s) -> std::optional<std::uint32_t> {
        if (s.is_corpse) return std::nullopt;
        return s.is_npc ? game::kXTargetSpecificNpc : game::kXTargetSpecificPc;
    };
    if (digit(word[0])) return target_slot(word[0]);
    if (prefix(word[0], "show", word[0].size())) {
        if (!ui) return;
        if (prefix(word[1], "off", 3)) ui->show("ExtendedTargetWnd", false);
        else if (prefix(word[1], "on", 2)) ui->show("ExtendedTargetWnd", true);
        else ui->toggle("ExtendedTargetWnd");
        return;
    }
    if (prefix(word[0], "target", 6)) {
        if (!digit(word[1])) return incorrect();
        return target_slot(word[1]);
    }
    if (prefix(word[0], "add", 3)) {
        if (!target || target->name.empty()) return;
        int slot = game::xtarget_first_auto_hater_slot(list, [&c](int i) { return c.xtarget_slot_hidden(i); });
        auto type = specific(*target);
        if (slot < 0 || !type) return;
        c.xtarget_request(slot, *type, target->name);
        return;
    }
    if (prefix(word[0], "remove", 6)) {
        if (prefix(word[1], "target", 6)) c.remove_target_xtargets();
        else c.remove_last_xtarget();
        return;
    }
    if (prefix(word[0], "set", 3)) {
        if (!digit(word[1])) return incorrect();
        const std::int64_t wide = std::int64_t{core::msvc_atoi(word[1])} - 1;
        if (wide < 0) return incorrect();
        const int slot = static_cast<int>(wide);
        std::uint32_t type = 0;
        std::string name;
        if (auto parsed = game::parse_xtarget_type(word[2])) {
            type = *parsed;
            if (type == game::kXTargetSpecificPc) { // CurrentTarget
                if (!target || target->name.empty()) return;
                auto t = specific(*target);
                if (!t) return;
                type = *t;
                name = target->name;
            }
        } else {
            // PlayerManagerClient::GetSpawnByName: the name as typed is sent.
            const game::Spawn* who = nullptr;
            for (const auto& [id, s] : c.world().spawns)
                if (game::same_no_case(s.name, word[2])) {
                    who = &s;
                    break;
                }
            if (!who) {
                c.show_chat("That is neither a valid slot type nor an existing player or NPC name.", 0xd);
                return incorrect();
            }
            auto t = specific(*who);
            if (!t) return;
            type = *t;
            name = word[2];
        }
        if (slot >= count) return range();
        c.xtarget_request(slot, type, name);
        return;
    }
    if (prefix(word[0], "auto", word[0].size())) {
        bool on = prefix(word[1], "off", 3) ? false : prefix(word[1], "on", 2) ? true : !list.auto_haters;
        c.set_xtarget_auto_haters(on); // the window stores its settings (StoreIniInfo) when it sees the change
        return;
    }
    incorrect();
}

} // namespace

bool run_window_command(WindowCommandContext& ctx, std::string_view h, const std::string& args) {
    net::GameConnection& c = ctx.conn;
    UiApi* ui = ctx.ui;
    UiHost& host = ctx.host;
    ActionsUi* actions = ctx.actions;
    if (h == "Hailstone_layoutprofiles") {
        if (args.empty() && ui) ui->show("LayoutProfilesWindow", true);
        else if (!args.empty()) c.show_chat("Usage: /layoutprofiles", 15);
        return true;
    }
    if (h == "Hailstone_recent") {
        if (!args.empty()) c.show_chat("Usage: /recent", 15);
        else if (ui && ui->replaces("FriendsWindow")) {
            ui->set_tab_page("FriendsWindow", "Subwindows", 2);
            ui->show("FriendsWindow", true);
        } else c.show_chat("The current interface does not draw Recent Teammates.", 15);
        return true;
    }
    if (h == "Hailstone_chatmanager") {
        if (!args.empty()) c.show_chat("Usage: /chatmanager", 15);
        else if (ui && ui->replaces("ChatWindowManagerWindow")) ui->show("ChatWindowManagerWindow", true);
        else c.show_chat("The current interface does not draw the Chat Window Manager.", 15);
        return true;
    }
    if (h == "Hailstone_clickcast") {
        if (!args.empty()) c.show_chat("Usage: /clickcast", 15);
        else if (ui && ui->replaces("ClickCastingWindow")) ui->toggle("ClickCastingWindow");
        else c.show_chat("The current interface does not draw Click Casting.", 15);
        return true;
    }
    if (h == "Hailstone_keydiagnostics") {
        if (!args.empty()) c.show_chat("Usage: /keydiagnostics", 15);
        else if (ui && ui->replaces("KeyDiagnosticsWindow")) ui->toggle("KeyDiagnosticsWindow");
        else c.show_chat("The current interface does not draw Keybinding Diagnostics.", 15);
        return true;
    }
    if (h == "Hailstone_abilitybook") {
        // The Ability Book (game/ability_book.h): no argument shows or hides it; "auto" toggles autoskill, "auto on"
        // / "auto off" set it.
        if (!ui) return true;
        std::string_view rest = args;
        std::string word = game::next_cmd_arg(rest);
        for (char& ch : word) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (word.empty()) {
            ui->show("AbilityBookWnd", !ui->shown("AbilityBookWnd"));
        } else if (word == "auto") {
            std::string to = game::next_cmd_arg(rest);
            for (char& ch : to) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            ui->click_child("AbilityBookWnd", to == "on" ? "AutoskillOn" : to == "off" ? "AutoskillOff" : "AutoskillToggle");
        } else {
            c.show_chat("Usage: /abilitybook [auto [on|off]]", 15);
        }
        return true;
    }
    if (h == "Hailstone_augments") {
        if (!ui) return true;
        if (args.empty()) ui->toggle("AugmentManagerWnd");
        else open_augments(host, args);
        return true;
    }
    if (h == "Hailstone_finditem") {
        // The Advanced Inventory (/finditem, /advi): no argument shows or hides it; text opens it searching for that
        // (its filters cleared, so the search covers everything the character has).
        if (!ui) return true;
        std::string text = args;
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
        if (text.empty()) {
            ui->toggle("InventoryManagerWnd");
        } else {
            host.item_search = text;
            ui->show("InventoryManagerWnd", true);
        }
        return true;
    }
    if (h == "Cmd_filter") {
        // Hailstone: MacroQuest's /filter name (mq/chat_text_filter.h), the chat lines hidden by their text. MQ
        // replaces /filter with its own, which takes other words too (skills, target, money ...); only name is here.
        {
            std::string_view rest = args;
            std::string word = game::next_cmd_arg(rest);
            for (char& ch : word) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (ctx.text_filters && word == "name") {
                for (const std::string& line : mq::filter_name_command(*ctx.text_filters, rest))
                    c.show_chat_unfiltered(line, 15);
                return true;
            }
        }
        // Cmd_filter @0x4e83a0: the options window shown on its chat filter page (4).
        if (ui) {
            ui->show("OptionsWindow", true);
            ui->set_tab_page("OptionsWindow", "OPTW_OptionsSubwindows", 4);
        }
        return true;
    }
    if (h == "Cmd_note") {
        // Cmd_note @0x4f5e50: no text opens the notes window; text is added to it (13224 when that fails).
        if (!ui) return true;
        if (args.empty()) ui->show("PlayerNotesWindow", true);
        else if (!ui->add_player_note(args)) c.show_eqstr(13224);
        return true;
    }
    if (h == "Cmd_copylayout") {
        // Cmd_copylayout @0x4f33d0: no argument opens the layout copy window
        // (LayoutCopyWindow, app/lua_ui_layout.cpp); not while the give, trade or send-money window is open (3192,
        // colour 0xf); "usage" / "help" print 6335; "restore" is the screen's size as "%dx%d", else the first two
        // words are the size and the ini file (none: the current one; neither: 6335). It prints 6336 and copies
        // (UiHost::copy_layout, the boxes off). The ini file is UI_<name>_<server>.ini, default(s).ini or a
        // character's name here; the posted message's own reading of it (WndProc 0x4646) is not decoded
        // (docs/unknowns.md).
        if (!ui) return true;
        if (args.empty()) {
            ui->show("LayoutCopyWindow", true);
            return true;
        }
        if (ui->shown("GiveWnd") || ui->shown("TradeWnd") || c.trade().has_value()) {
            c.show_eqstr(3192, {}, 0xf);
            return true;
        }
        if (game::same_no_case(args, "usage") || game::same_no_case(args, "help")) {
            c.show_eqstr(6335);
            c.show_chat_unfiltered("To include saved nameplates, use /copylayout <mode> <character> nameplates.");
            return true;
        }
        std::string resolution, ini;
        UiHost::LayoutCopyParts parts;
        if (game::same_no_case(args, "restore")) {
            resolution = std::format("{}x{}", static_cast<int>(ImGui::GetIO().DisplaySize.x), static_cast<int>(ImGui::GetIO().DisplaySize.y));
        } else {
            std::string_view rest = args;
            resolution = game::next_cmd_arg(rest);
            ini = game::next_cmd_arg(rest);
            parts.nameplates = game::same_no_case(game::next_cmd_arg(rest), "nameplates");
        }
        if (resolution.empty()) return c.show_eqstr(6335), true;
        std::vector<UiHost::LayoutSource> sources = host.layout_sources ? host.layout_sources() : std::vector<UiHost::LayoutSource>{};
        auto names = [&](const UiHost::LayoutSource& s) {
            if (ini.empty()) return s.file == ui->layout_file();
            if (s.label == "Defaults.ini") return game::same_no_case(ini, "defaults.ini") || game::same_no_case(ini, "default.ini");
            return game::same_no_case(ini, s.label) || game::same_no_case(ini, "UI_" + s.label + "_" + ctx.server_name + ".ini");
        };
        UiHost::LayoutSource from;
        from.mode = game::same_no_case(resolution, "windowed") ? "Windowed" : resolution;
        from.label = ini.empty() ? "UI.ini" : ini;
        for (const auto& source : sources) {
            if (!names(source)) continue;
            if (!from.file.empty()) {
                if (from.character_dir != source.character_dir) {
                    c.show_chat_unfiltered("More than one character matches. Open /copylayout to select the source's world.");
                    return true;
                }
                continue;
            }
            from.file = source.file;
            from.label = source.label;
            if (!parts.nameplates) break;
            from.character_dir = source.character_dir;
        }
        // An ini no source names is looked for beside the current layout file, by its bare name only: a path (a
        // folder, "..", a drive) is no layout, and copy_layout gives 6338 for the empty file as for a missing one.
        if (from.file.empty()) {
            if (ini.empty()) from.file = ui->layout_file();
            else if (game::bare_file_name(ini) && !ui->layout_file().empty())
                from.file = ui->layout_file().parent_path() / ini;
        }
        c.show_eqstr(6336, {from.label, resolution});
        if (host.copy_layout)
            if (auto refused = host.copy_layout(from, parts)) c.show_eqstr(refused->first, refused->second);
        return true;
    }
    if (h == "Hailstone_chattabs") {
        run_chat_tabs_command(c, args);
        return true;
    }
    if (h == "Cmd_xtarget") {
        xtarget_command(c, ui, args);
        return true;
    }
    if (h == "Cmd_hotbutton") {
        // Cmd_hotbutton @0x4f79b0: a social made from the line (game::hotbutton_command), put on the cursor (the
        // original's 0x4ea9f0 with start -1); 13282 made, 13283 not; no name the usage.
        game::HotButtonCommand hb = game::hotbutton_command(args);
        if (hb.usage) {
            for (std::uint32_t id = game::kStrHotButtonUsage; id <= game::kStrHotButtonUsage + 3; ++id) c.show_eqstr(id);
            return true;
        }
        int index = actions ? actions->store_social(hb.name, hb.line, hb.color) : -1;
        if (index >= 0) {
            game::HotButton b;
            b.type = game::HotButtonType::Social;
            b.slot = index;
            host.cursor_button = b;
            ++host.cursor_serial;
        }
        c.show_eqstr(index >= 0 ? game::kStrHotButtonMade : game::kStrHotButtonFailed);
        return true;
    }
    return false;
}

} // namespace hailstone::app
