// The layout windows: LoadskinWnd (CLoadskinWnd, the skins being this client's user interfaces, ui/<pack>) and
// LayoutCopyWindow (CLayoutCopyWnd, another character's or the default window layout copied over the current one).

#include <format>
#include <string>
#include <vector>

#include "app/actions_ui.h"
#include "app/lua_ui_windows.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

class KeyDiagnosticsWindow : public StockWindow {
public:
    KeyDiagnosticsWindow() : StockWindow("KeyDiagnosticsWindow", false) {}

    void set_shown(UiHost& host, bool show) override {
        // A key used in diagnostics must not complete an assignment left waiting in Options.
        if (show && host.actions) host.actions->cancel_key_capture();
        if (!show) host.key_diagnostics.close();
        open_ = show;
    }
};

class ClickCastingWindow : public StockWindow {
public:
    ClickCastingWindow() : StockWindow("ClickCastingWindow", false) {}

    void set_shown(UiHost& host, bool show) override {
        // The next mouse button belongs to the editor, even when opened while Options is waiting for a key.
        if (show && host.actions) host.actions->cancel_key_capture();
        if (!show && host.actions) host.actions->click_casting.recording = false;
        open_ = show;
    }
};

// CLoadskinWnd @0x6bc050: SkinList, LoadButton (disabled at first) and INIButton
// (a check box, checked at first). AboutToShow runs CLoadskinWnd_FillSkinList @0x6bc240: the folders of UIFiles\ as
// rows, the one the UI ini's [Main] UISkin names selected, Load enabled when it was found. WndNotification
// @0x6bc400: a click on the list enables Load; Load runs /loadskin "<the selected row> <1 / 0: INIButton checked>".
// Here the skins are the user interfaces (option_choices("ui_name"), ui_name_now the running one), as /loadskin
// takes them.
class LoadskinWindow : public StockWindow {
public:
    LoadskinWindow() : StockWindow("LoadskinWnd", false) {}

    void set_shown(UiHost& host, bool show) override {
        if (show && !open_) fill(host); // AboutToShow
        open_ = show;
    }
    void child(UiHost&, std::string_view id, Child& out) override {
        if (id == "LoadButton") out.enabled = load_enabled_;
        else if (id == "INIButton") out.checked = ini_;
    }
    const ListData* list(UiHost&, std::string_view id) override { return id == "SkinList" ? &list_ : nullptr; }
    bool list_click(UiHost&, std::string_view id, int row, bool, int) override {
        if (id != "SkinList" || row < 0 || row >= static_cast<int>(list_.rows.size())) return false;
        list_.selected = row;
        load_enabled_ = true;
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (button != "left") return false;
        if (id == "INIButton") {
            ini_ = !ini_;
        } else if (id == "LoadButton") {
            if (list_.selected < 0 || !host.submit_chat) return true;
            host.submit_chat(std::format("/loadskin \"{}\" {}", list_.rows[static_cast<std::size_t>(list_.selected)].texts[0],
                                         ini_ ? 1 : 0));
        } else {
            return false;
        }
        return true;
    }

private:
    void fill(UiHost& host) {
        list_ = {};
        list_.columns = 1;
        std::vector<std::string> skins = host.option_choices ? host.option_choices("ui_name") : std::vector<std::string>{};
        int current = -1;
        if (host.find_option)
            if (auto v = host.find_option("ui_name_now")) current = *v;
        for (const auto& name : skins) list_.rows.push_back(ListRow{{name}});
        list_.selected = current >= 0 && current < static_cast<int>(skins.size()) ? current : -1;
        load_enabled_ = list_.selected >= 0;
    }

    ListData list_;
    bool load_enabled_ = false, ini_ = true;
};

// The layout-copy window lists available layouts with File and Mode columns, a Copy button and options for
// hot buttons, hot-button loadouts and socials. UiHost::layout_sources supplies the choices. Copying a selected
// row asks for confirmation; on acceptance, UiHost::copy_layout applies the selected parts and reports any refusal.
//
// Hailstone additions, not in the original:
// - LC_CopyChatCheckBox and LC_CopyOptionsCheckBox copy the chat settings and the game options, which this client
//   keeps per character (UiHost::LayoutCopyParts); they are off for defaults.ini, which has neither.
// - LC_CopyKeysCheckBox and LC_CopyNameplatesCheckBox copy another character's saved keyboard bindings
//   and nameplate settings, respectively.
// - activate(0) is the offer at a character's first entry into the world (ClientApp's zone-in, when it has no UI.ini
//   and the game folder no UI_<name>_<server>.ini): shown only when the option offer_layout_copy is on (hailstone.ini
//   ui.offer_layout_copy, on by default) and another character of this server has a layout. The original only opens
//   the window from the Options window and /copylayout (pinstCLayoutCopyWnd's only Activate callers are
//   COptionsWnd's OGP_LayoutCopyButton and Cmd_copylayout). The offer selects the character played last and checks
//   every available box. LC_FirstVisitText says why the window came up and LC_OfferCheckBox turns the offer off.
class LayoutCopyWindow : public StockWindow {
public:
    LayoutCopyWindow() : StockWindow("LayoutCopyWindow", false) {}

    void set_shown(UiHost& host, bool show) override {
        if (show && !open_) {
            fill(host);
            if (offered_) hot_ = loadouts_ = socials_ = chat_ = options_ = keys_ = nameplates_ = false;
            offered_ = false;
        }
        open_ = show;
    }
    bool activate(UiHost& host, int) override {
        if (open_ || !offer_on(host)) return false;
        fill(host);
        int row = -1;
        for (std::size_t i = 0; i < sources_.size() && row < 0; ++i)
            if (!sources_[i].character_dir.empty()) row = static_cast<int>(i);
        if (row < 0) return false; // only defaults.ini: nothing better than what the character has
        list_.selected = row;
        hot_ = loadouts_ = socials_ = chat_ = options_ = keys_ = nameplates_ = true;
        offered_ = open_ = true;
        return true;
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        const auto* source = selected_source();
        bool character = source && !source->character_dir.empty();
        if (id == "LC_CopyHotButtonCheckBox") out.checked = hot_;
        else if (id == "LC_CopyHotButtonLoadoutsCheckBox") out.checked = loadouts_;
        else if (id == "LC_CopySocialsCheckBox") out.checked = socials_;
        else if (id == "LC_CopyChatCheckBox") out.checked = chat_, out.enabled = character;
        else if (id == "LC_CopyOptionsCheckBox") out.checked = options_, out.enabled = character;
        else if (id == "LC_CopyKeysCheckBox") {
            out.enabled = source && source->has_key_bindings;
            out.checked = keys_ && out.enabled;
        } else if (id == "LC_CopyNameplatesCheckBox") {
            out.enabled = source && source->has_nameplates;
            out.checked = nameplates_ && out.enabled;
        } else if (id == "LC_OfferCheckBox") out.checked = offer_on(host), out.shown = offered_;
        else if (id == "LC_FirstVisitText") {
            out.shown = offered_;
            out.text = "This character has no window layout yet. Start from one of your other characters on this "
                       "server, or close this window to keep the default layout.";
        }
    }
    const ListData* list(UiHost&, std::string_view id) override { return id == "LC_LayoutsList" ? &list_ : nullptr; }
    bool list_click(UiHost&, std::string_view id, int row, bool, int) override {
        if (id != "LC_LayoutsList" || row < 0 || row >= static_cast<int>(list_.rows.size())) return false;
        list_.selected = row;
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (button != "left") return false;
        const auto* source = selected_source();
        if (id == "LC_CopyHotButtonCheckBox") hot_ = !hot_;
        else if (id == "LC_CopyHotButtonLoadoutsCheckBox") loadouts_ = !loadouts_;
        else if (id == "LC_CopySocialsCheckBox") socials_ = !socials_;
        else if (id == "LC_CopyChatCheckBox") chat_ = !chat_;
        else if (id == "LC_CopyOptionsCheckBox") options_ = !options_;
        else if (id == "LC_CopyKeysCheckBox") {
            if (source && source->has_key_bindings) keys_ = !keys_;
        } else if (id == "LC_CopyNameplatesCheckBox") {
            if (source && source->has_nameplates) nameplates_ = !nameplates_;
        } else if (id == "LC_OfferCheckBox") {
            if (host.set_option) host.set_option("offer_layout_copy", offer_on(host) ? 0 : 1);
        } else if (id == "LC_CopyButton") {
            if (!source || !host.conn) return true;
            const bool character = !source->character_dir.empty();
            UiHost::LayoutCopyParts parts{hot_, loadouts_, socials_, chat_ && character,
                                          options_ && character, keys_ && source->has_key_bindings,
                                          nameplates_ && source->has_nameplates};
            UiHost::Confirm c;
            c.text = host.conn->strings().format(6332, {});
            c.timeout_ms = 60000;
            c.done = [&host, from = *source, parts](bool yes) {
                if (!yes || !host.copy_layout) return;
                if (auto refused = host.copy_layout(from, parts); refused && host.conn)
                    host.conn->show_eqstr(refused->first, refused->second);
            };
            host.confirm = std::move(c);
        } else {
            return false;
        }
        return true;
    }

private:
    static bool offer_on(UiHost& host) { return !host.find_option || host.find_option("offer_layout_copy").value_or(1) != 0; }
    const UiHost::LayoutSource* selected_source() const {
        if (list_.selected < 0 || static_cast<std::size_t>(list_.selected) >= sources_.size()) return nullptr;
        return &sources_[static_cast<std::size_t>(list_.selected)];
    }
    void fill(UiHost& host) {
        sources_ = host.layout_sources ? host.layout_sources() : std::vector<UiHost::LayoutSource>{};
        list_ = {};
        list_.columns = 2;
        list_.labels = {"File", "Mode"};
        list_.widths = {180, 140};
        for (const auto& s : sources_)
            list_.rows.push_back(ListRow{{s.world.empty() ? s.label : std::format("{} ({})", s.label, s.world), s.mode}});
    }

    std::vector<UiHost::LayoutSource> sources_;
    ListData list_;
    bool hot_ = false, loadouts_ = false, socials_ = false, chat_ = false, options_ = false, keys_ = false;
    bool nameplates_ = false, offered_ = false;
};

} // namespace

void add_layout_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<LoadskinWindow>());
    out.push_back(std::make_unique<LayoutCopyWindow>());
    out.push_back(std::make_unique<StockWindow>("LayoutProfilesWindow", false));
    out.push_back(std::make_unique<StockWindow>("HotbarManagerWindow", false));
    out.push_back(std::make_unique<StockWindow>("BuffSongBarManagerWindow", false));
    out.push_back(std::make_unique<StockWindow>("UnitFrameManagerWindow", false));
    out.push_back(std::make_unique<StockWindow>("ChatWindowManagerWindow", false));
    out.push_back(std::make_unique<StockWindow>("NameplateManagerWindow", false));
    out.push_back(std::make_unique<KeyDiagnosticsWindow>());
    out.push_back(std::make_unique<ClickCastingWindow>());
}

} // namespace hailstone::app
