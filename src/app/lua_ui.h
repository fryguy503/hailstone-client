#pragma once

#include "app/box_ui_call.h"
#include "app/key_diagnostics.h"
#include "app/group_indicator_pins.h"
#include "app/nameplate_manager_settings.h"

// The `hs` table of the Lua UI packs (ui/<pack>): the scripts are written against the original client's
// CXWnd tree; here the same functions, with the same arguments and returns,
// answer from this client's own state. A stock window is a model (app/lua_ui_windows.h) keyed by its XML screen
// name, and each of its children by its XML ScreenID: what the original window's code would have set on that
// child (text, shown, enabled, art, gauge) is computed from GameConnection, the spell, item and group state, and a
// click on a child runs the client action the original's handler does.
//
// Labels and gauges with an EQType read app/lua_ui_values.h, the original's __GetLabelFromEQ and
// __GetGaugeValueFromEQ.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <filesystem>
#include <memory>
#include <optional>
#include <array>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "app/bug_report.h"
#include "app/chat_bubbles_settings.h"
#include "app/class_colors.h"
#include "app/server_management_view.h"
#include "game/ability_book.h"
#include "game/appearance.h"
#include "game/char_select_camera.h"
#include "game/hotbuttons.h"
#include "game/pet_buttons.h"
#include "game/spell_slot_colors.h"
#include "mq/tlo.h"
#include "net/box_stream.h"
#include "net/market_packets.h"
#include "plugin/consent.h"
#include "ui/ui_packs.h"

struct lua_State;

namespace hailstone::net { class GameConnection; struct Item; struct ItemSlot; struct CharCreate; struct SlotClickKeys; }
namespace hailstone::game { class HotButtonStore; struct HotButton; namespace mechanics { class Character; } }
namespace hailstone { class GameDir; }
namespace hailstone::assets { class CharacterLibrary; struct CharacterModel; }
namespace hailstone::mq { class ScriptHost; class Registry; class MapFilters; class ChatTextFilters; struct Context; }
namespace hailstone::ui {
class UiTextures; class UiIni; struct ChatView; struct ServerSelectView; struct LoginView; struct BoxLaunchView; struct BoxPickView; struct CharacterSelectView;
struct CharacterCreateView;
struct AddonPolicyView;
namespace lua { class LuaUi; }
}
namespace hailstone::game { struct ItemLink; struct QuantityOpen; struct Spawn; class CharCreateLook; class NameplateCanvasRegistry; }

namespace hailstone::plugin { class UiBridge; class WebAccess; }
namespace hailstone::app {

class ActionsUi;
struct AugmentView;
class Gamepad;

// What the hs.* functions read and drive; the client fills it in every frame.
struct UiHost {
    game::NameplateCanvasRegistry* nameplates = nullptr;
    nameplates::Store nameplate_settings;
    GroupIndicatorPins group_indicator_pins;
    std::uint32_t nameplate_indicators = 0; // supported flags while the built-in manager is open
    std::function<std::vector<ui::UiPack>()> interface_list;
    std::function<ui::InterfaceStatus()> interface_status;
    net::GameConnection* conn = nullptr;   // the world / zone connection, null before login
    float real_fps = 0.0f, real_frame_ms = 0.0f; // successful real presents; zero before measured
    // Wall-clock seconds for display timers; empty uses the system clock.
    std::function<std::int64_t()> unix_time;
    bool in_game = false;                  // a character is in the world
    bool ui_ready = false;                 // in game or at character select
    // The interface loaded is one Hailstone ships (ui::trusted_ui_pack). Only then may its code read the login
    // password, act in the add-on manager or answer the compiled-plugin consent question, and the client's own
    // questions (PluginConsent, confirmations, trades ...) give way to its windows. An add-on or hand-placed
    // interface gets the rest of the UI: it draws the game and acts in it as the player does.
    bool trusted_ui = true;
    // The encounter authorizes management reads and writes. Only the bundled pack can drive these actions.
    std::function<bool()> server_management_available;
    std::function<bool()> open_server_management;
    std::function<std::optional<ServerManagementView>(std::uint32_t known_serial, std::uint32_t known_catalog_serial)>
        server_management;
    std::function<bool(std::string_view expected_revision, const std::vector<ServerManagementEdit>&)> save_server_management;
    std::function<std::optional<ServerManagementAddonTlos>(std::string_view source, bool request)>
        server_management_addon_tlos;
    std::function<void()> close_server_management;
    int game_state = 0;                    // CEverQuest::GameState: 1 character select, 2 creation, 5 in game
    const game::mechanics::Character* character = nullptr; // the player as the original computes it
    ui::UiTextures* textures = nullptr;
    // The in-game browser (app/lua_ui_web.cpp over app/web_service.h, docs/browser.md), and a plugin's capabilities
    // by its owner tag ("plugin:<name>", "script:<name>": LuaUi::caller_tag), which its windows act with
    // (Automation::plugin_caps).
    plugin::WebAccess* web = nullptr;
    std::function<std::uint32_t(std::string_view plugin)> plugin_caps;
    game::HotButtonStore* hot_buttons = nullptr;
    // Whether hs.UI.hotbars.Info and PageInfo work out a spell gem's outOfRange: off at each frame's start
    // (UiApi::begin_frame), on for the rest of the frame once the pack asks (hs.UI.hotbars.CheckRange), so a pack
    // whose range cue is off pays nothing for it.
    bool hot_range_check = false;
    // The Lua UI's layout settings (ui.GetSetting/SetSetting, "hud." keys): read and set, so a client menu can change
    // one (the hot bar's Lock layout). Empty without a Lua UI.
    std::function<std::string(std::string_view key)> layout_setting;
    std::function<void(std::string_view key, std::string_view value)> set_layout_setting;
    // The native nameplate and personal renderers share the pack's per-character idle fade defaults.
    const nameplates::Settings& global_idle_fade() const;
    mutable std::optional<nameplates::Settings> idle_fade_cache;
    mutable std::uint64_t idle_fade_revision = 0;
    // The pet window's command buttons (CPetInfoWnd +0x234.., +0x26c; app/lua_ui_misc.cpp): what each holds, read by
    // the hot buttons it checks (SyncHotButtonStates).
    game::PetButtonLayout pet_buttons;
    // CHotButtonWnd::DoHotButton: bar 0..9, button 0..11 of the bar's current page; `mouse`: a click on the button (the
    // menu's Activate is not one).
    std::function<void(int bar, int button, bool mouse)> press_hot_button;
    // The text a hotbutton shows (its label, or the skill / spell / item name the original fills in).
    std::function<std::string(int bar, int button)> hot_button_label;
    // A quick right click on a hotbutton (0x54fc10: a social's stop or editor, an item's use, ...).
    std::function<void(int bar, int button)> hot_button_menu;
    // While a window shows a headless box (step 4c): a key command (game::KeyCommand) its windows' clicks stand for,
    // sent to the box instead of acting on the shown copy; true when a box is shown (sent, or refused with its
    // message; -1 refuses an action the box takes no key for yet). Empty or false: no box, act as usual.
    std::function<bool(int command)> box_key;
    // The hotbutton CCursorAttachment carries (dragged from the Actions or AA window or off a bar; a click on a
    // hotbutton puts it there), putting a button on bar 0..9, button 0..11 of the bar's current page (saved), and
    // the text a button shows wherever it is (its label, or the skill / spell / menu name).
    std::optional<game::HotButton> cursor_button;
    // A spell picked up in the spell book (CCursorAttachment type 1, its index the book slot): a click on a gem
    // memorizes it there. It goes when the memorize is sent or the book closes.
    std::optional<int> cursor_spell;
    // A shown headless box's cursor (net::box::UiFrame::cursor: a hot button or book spell picked up in its windows),
    // which the display draws at its mouse (hs.CursorAttachment); set while a box is shown, else none.
    std::optional<net::box::UiCursor> box_cursor;
    int cursor_serial = 0; // counts what is put on the cursor
    std::function<void(int bar, int button, const game::HotButton& b)> set_hot_button;
    std::function<std::string(const game::HotButton& b)> button_label;
    // The item information window for an item (a right click on it).
    std::function<void(const net::Item& item)> inspect_item;
    // CObjectPreviewWnd: Send_OP_ItemPreviewRequest_006ffc20(item id) and the preview window shown (the guild bank's
    // Alt right click, CGuildBankWnd::sub_0067cb80): GameConnection::preview_item_id.
    std::function<void(std::uint32_t item_id)> preview_item;
    // The items the item display windows show (oldest first; ItemDisplayWindow is the first), and closing one.
    std::vector<net::Item>* item_displays = nullptr;
    // Each display's own number (it stays with the window while older ones close): the window's ItemWndIndex.
    std::vector<std::uint64_t>* item_display_ids = nullptr;
    // Runs a key command as its key does (the EQ menu's commands; game/keymap.h numbers).
    std::function<void(int command)> run_command;
    // The options the options window changes, by name ("music", "effects", "realism": 0..100; "environment",
    // "combat_music": 0 / 1): hailstone.ini's audio.* keys.
    std::function<int(std::string_view option)> get_option;
    // Spell Slot Details' colours as the player set them (Options > QoL; the client's QolOptions::slot_colors), read
    // in place of the eight qol_color_* options (app/spell_ui.h spell_slot_colors). nullptr: read the options.
    const game::SpellSlotColors* slot_colors = nullptr;
    std::function<void(std::string_view option, int value)> set_option;
    // The option by name, nullopt for one the client does not have (hs.Option), and the choices of one the client
    // lists (hs.OptionChoices: "resolution").
    std::function<std::optional<int>(std::string_view option)> find_option;
    // Only the shipped packs can read or change the player's speech filters and saved presets.
    std::function<std::optional<std::string_view>(std::string_view)> speech_text;
    std::function<void(std::string_view, std::string_view)> set_speech_text;
    std::function<std::vector<std::string>(std::string_view option)> option_choices;
    // The player's own light tweaks (app/light_tweak_book.h): the light sliders as they are kept under a name (why
    // not, or empty when kept), and one taken away (false: not one of the player's).
    std::function<std::string(std::string_view name)> save_light_tweak;
    std::function<bool(std::string_view name)> remove_light_tweak;
    // Hailstone: the font faces the chat tabs use (hs.ChatSetFontFace), each once, for the client to load
    // (ui::ImGuiLayer::set_chat_faces); told when they change and when a character's chat settings load.
    std::function<void(const std::vector<std::string>& families)> chat_font_faces;
    // The Test button of the Individual Sounds (hs.PlaySoundTest): plays the sound of that option name at its
    // volume; false for a name that is not one of them.
    std::function<bool(std::string_view option)> play_sound_test;
    // Whether a book spell dropped or clicked onto gem `gem` (0-based) starts memorizing there: an empty usable gem,
    // or (Hailstone, option replace_gem_spell, on by default) one that holds another spell, which the server forgets
    // as it memorizes the new one (Client::MemSpell). The original refuses a gem that holds a spell
    // (StartSpellMemorization bReplace 0). Defined in lua_ui_spellbook.cpp.
    bool gem_takes_book_spell(int gem) const;
    // The spell display windows (SpellDisplayWindow, #2 ..): spell id, shown only while a right button is held.
    std::vector<std::pair<std::int32_t, bool>> spell_displays;
    void show_spell(std::int32_t spell, bool temporary) {
        for (auto& s : spell_displays)
            if (s.first == spell) return;
        spell_displays.emplace_back(spell, temporary);
        if (spell_displays.size() > 6) spell_displays.erase(spell_displays.begin());
    }
    std::function<void(int index)> close_item_display;
    // The spell book's toggle (CCastSpellWnd's book button, the SPELLBOOK key).
    std::function<void()> toggle_spell_book;
    const GameDir* game = nullptr;          // eqclient.ini (the chat colours)
    ui::ChatView* chat = nullptr;           // the client's chat lines (one main chat window)
    ChatBubbleSettings chat_bubble_settings;
    ClassColors class_colors;
    bool pick_class_color(std::uint32_t class_id);
    std::function<void(const std::string& line)> submit_chat;    // a typed line (CEverQuest::InterpretCmd)
    std::function<void(const game::ItemLink& link)> click_link;  // an item link clicked in chat
    // A box shown (the remote windows, docs/research/headless-boxes.md): it owns the chat settings, so a chat tab's
    // menu opens in the box, and a chat link that asks the server (an item's 27, an achievement's) goes through it.
    // True when sent there (nothing opens here). Unset: the window's own.
    std::function<bool(int tab, bool modern, float x, float y)> box_chat_menu;
    std::function<bool(int kind, const std::string& data)> box_chat_link;
    // A box shown: a call of the display's own windows that acts on the character goes to the box (app/box_ui_call.h,
    // forward_ui_call), and a target the map or the find window picked is the box's. True when sent there.
    std::function<bool(const UiCall& call)> box_call;
    // A box shown, its windows drawn here: whether `screen` is one the box draws (any but the display's own,
    // app/box_windows.h kDisplayScreens), counted as presented so the display's C++ fallback of it is not drawn.
    std::function<bool(std::string_view screen)> box_presents;
    std::function<bool(std::uint32_t spawn)> box_target;
    // A box drawing for a display: whether `screen` is one of the display's windows (app/box_windows.h
    // kDisplayScreens), counted as drawn so the box's menus offer it; showing one there; and running a key of the
    // display's (a display window's toggle, the EQ menu's Map row). Asked of the display (net::box::DisplayRequest).
    // Unset: the window's own.
    std::function<bool(std::string_view screen)> display_presents;
    std::function<void(std::string_view screen)> display_show;
    std::function<void(int command)> display_key;
    float heading = 0.0f;                   // the player's heading, 0..512 (the compass and the map)
    // The map (app/lua_ui_map.cpp): the zone the player is in, the player's feet in world coordinates
    // (game/coords.h) and the zone's box, the terrain's min / max (pinstSceneGraph +0x50, game/collision.h
    // CollisionMesh::bounds).
    std::string zone_short_name;
    std::string zone_long_name;             // the zone's name for the windows (OP_NewZone)
    std::uint32_t zone_entry = 0;           // advances on every successful entry, including the same zone again
    mq::MapFilters* map_filters = nullptr;  // /mapfilter state read by the shared C++ map presenter
    mq::ChatTextFilters* chat_text_filters = nullptr; // /filter name texts (hs.ChatTextFilters)
    float game_hour = -1.0f;                // the game clock (game/sky_clock.h hour: 1.0 .. 24.99), -1 unknown
    // Where the map edits made on this server go and are read first (servers/<profile>/maps, core/server_profile.h);
    // empty: maps/ in the character's folder (the user_dir of StockWindow::ini_loaded).
    std::filesystem::path maps_dir;
    // The player's maps for every server (platform::maps_dir()), after the server's assets (game/map_files.h).
    std::filesystem::path global_maps_dir;
    // The server's own folder (servers/<profile>, core/server_profile.h): the map's zone links are kept there
    // (game/zone_routes.h).
    std::filesystem::path server_dir;
    // The current zone's exits, from its zone-line regions and zone points (game::collect_zone_exits), worked
    // out by the app once the zone points are in: each zone a line leads to, and where (world coordinates). For the
    // map's exits and the zone finder's "lead me there" (docs/navigation.md "Zone atlas").
    struct ZoneExit {
        std::uint32_t zone_id = 0;
        float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}; // round the lines to that zone
        std::vector<std::array<float, 6>> cells;     // each line piece: lo xyz, hi xyz
    };
    std::vector<ZoneExit> zone_exits;
    std::uint32_t zone_exits_zone = 0; // the zone they were worked out for; 0 not yet
    bool feet_valid = false;
    float feet[3] = {0, 0, 0};
    bool zone_box_valid = false;
    float zone_box_lo[3] = {0, 0, 0}, zone_box_hi[3] = {0, 0, 0};
    // Runs a button through CHotButtonWnd::DoHotButton (the Actions window: abilities, socials, menu buttons).
    std::function<void(const game::HotButton& b)> run_button;
    // The target is within melee range (ActionsUi::target_in_melee_range; the Ability Book's autoskill).
    std::function<bool()> target_in_melee_range;
    // A script holds autoskill off (Automation::autoskill_held): it uses nothing meanwhile.
    std::function<bool()> autoskill_held;
    // The social editor (SocialEditWnd) on social 0..119; UiApi sets it.
    std::function<void(std::int32_t social)> open_social_editor;
    int social_editing = -1; // the social SocialEditWnd is open on (0..119), -1 while it is closed
    // Lua socials (app/lua_ui_luasocial.cpp): the script host they run in, MQ's TLOs for the editor's completion, and
    // a request to open the Lua social editor on social 0..119 (-1 none; the editor window takes it).
    mq::ScriptHost* scripts = nullptr;
    const mq::Registry* registry = nullptr;
    // What the plugins give the UI (plugin/ui_bridge.h; app/lua_ui_plugins.h): null without plugins.
    plugin::UiBridge* plugin_ui = nullptr;
    // Copy the currently active render provider's UI data into the pack's contribution snapshot.
    std::function<void(plugin::UiBridge&)> collect_upscaler_ui_contributions;
    // The server's compiled plugins waiting for the player's word (Automation::plugin_consent; hs.PluginConsent), and
    // the answer (true allow, false refuse, nullopt put away). Empty: none.
    std::function<std::optional<plugin::ConsentPrompt>()> plugin_consent;
    std::function<void(std::optional<bool> allow)> answer_plugin_consent;
    // A required add-on that failed in the world (hs.AddonPolicy) and the player's Retry (hs.AddonPolicyAction).
    // Null / empty: none. Only the client's own interfaces see or act on them (trusted_ui).
    const ui::AddonPolicyView* addon_policy = nullptr;
    std::function<void()> retry_required_addons;
    std::function<const mq::Context&()> tlo_context;
    int lua_social_edit = -1;
    std::function<std::string(std::uint32_t skill)> skill_name;
    std::function<bool()> spell_book_open;
    // The preview views (app/item_preview_view.h): this frame's image at a size and its orbit camera.
    // View 0 is the object preview, 1 the marketplace, and 2 the armor dye window.
    static constexpr int kArmorDyePreviewView = 2;
    std::function<void*(int width, int height, int view)> item_preview_image;
    std::function<void(std::string_view what, float x, float y, int view)> item_preview_control;
    // The Actions window's open state and page (ActionsUi keeps them for the keys).
    // The keep-C++-windows switch (config ui.cpp_windows): with it on, the C++ windows stay on next to the Lua ones.
    bool keep_cpp_windows = false;
    // The Find window (app/lua_ui_find.cpp, a Hailstone addition that replaces the original's FindLocationWnd): open
    // or not. The find key (CMD_TOGGLE_FIND_WINDOW) and the Actions window's Find toggle it; each pack draws it (the
    // modern pack as a page of the map, the gamepad pack as a window of its own).
    bool find_open = false;
    // The Find window's guide path (app/guide_path.h): starts it to an NPC (false: no such NPC), ends it, and while
    // it is shown its line (the player first) for the maps. Unset (tests): hs.FindNpcPath asks the server's find path.
    std::function<bool(std::uint32_t spawn)> guide_to;
    std::function<void()> end_guide;
    // The Find window's Walk there: the navigator walks the player to the NPC (/nav id), the guide path showing;
    // "" when the walk started, else why not.
    std::function<std::string(std::uint32_t spawn)> walk_to;
    // The QoL tab's Shift + click on a map's open ground (hs.MapWalkTo): the navigator walks the player to that world
    // point, its height ignored on arrival; "" when the walk started, else why not.
    std::function<std::string(const glm::vec3& world)> walk_to_point;
    const std::vector<glm::vec3>* guide_line = nullptr;

    // A quantity dialog a window opened (CQuantityWnd::Open with that window as the owner; the stack split's
    // dialog is the connection's quantity_request()): the slider's range and start, where it shows (none:
    // centred), and the owner's handler for the accepted quantity (open_quantity() in app/lua_ui_dialogs.cpp).
    struct UiQuantity {
        std::int32_t min = 0, max = 0, slider = 0;
        std::optional<std::pair<int, int>> position;
        std::function<void(std::int32_t quantity)> done;
        std::function<bool()> owner_valid;
        int serial = 0;
    };
    std::optional<UiQuantity> quantity;
    // Shared by BazaarSearchWnd and BazaarConfirmationWnd on this UI only.
    struct BazaarPurchase {
        std::uint64_t generation;
        std::size_t index;
        net::BazaarResult listing;
        std::uint32_t quantity;
    };
    std::optional<BazaarPurchase> bazaar_purchase;
    std::int32_t air = -1, max_air = 0; // the air supply (PlayerMovement; -1 not yet counted) and its maximum
    // A search for the Advanced Inventory (/finditem <text>), until its window takes it (hs.TakeItemSearch).
    std::optional<std::string> item_search;
    std::shared_ptr<AugmentView> augment_view;
    // BodyTintWnd's local draft. Edits are bound to the character and the item worn when a slot was painted.
    struct ArmorDyeDraft {
        struct Edit {
            std::uint32_t rgb, item_id;
            std::string item_serial;
        };
        const net::GameConnection* connection;
        std::uint32_t zone_entry, player_id;
        std::uint64_t player_incarnation;
        std::array<std::optional<Edit>, game::kSlotFeet + 1> edits{};
    };
    std::optional<ArmorDyeDraft> armor_dye_draft;
    bool armor_dye_shown();
    // The local player's appearance with valid draft colors, while Armor Dye is open.
    std::optional<game::Appearance> armor_dye_preview();
    // The player customization window (PlayerCustomizationWnd, app/lua_ui_customization.cpp): the character library
    // and the model the player is drawn with (the window tries features on it), and the window's camera: -1 while
    // it is closed, else CharSelect_PositionCameraForModel's zoom (100 the face, 0 the whole body).
    const assets::CharacterLibrary* char_library = nullptr;
    std::shared_ptr<const assets::CharacterModel> player_model;
    int customization_zoom = -1;
    int customization_feature = 0; // its +0x2b4 (1 face .. 10 facial attachment; creation's camera turns on 2 / 3)
    bool customization_shown = false;
    // Its camera calls (FaceCamera, CharSelect_PositionCameraForModel) not yet replayed on Cameras[7], in order: the
    // pre-game scene's camera at creation, the client's customization camera in game.
    std::vector<game::CustomizationCameraCall> customization_camera;
    int quantity_serial = 0;
    // The open quantity dialog's slider and box (quantity_sync in app/lua_ui_dialogs.cpp): kept here, not in its
    // window, so a script's /notify QuantityWnd sets and accepts the same dialog with or without a UI. `key`: the
    // owner (UiQuantity::serial, -1 the connection's request, 0 none); `request`: the connection request's slot
    // (type, slot, sub, aug) and maximum the slider was started for.
    struct QuantityEntry {
        int key = 0;
        std::int32_t min = 0, max = 0, value = 0; // value: the slider, min-relative
        std::string text;                        // QTYW_SliderInput
        bool request_open = false;
        std::optional<std::array<std::int32_t, 4>> request_slot;
        std::uint32_t request_max = 0;
    };
    QuantityEntry quantity_entry;
    // Shift and Ctrl as a script's line forced them (/nomodkey, /shiftkey, /ctrlkey), for the dialogs its clicks
    // open; none: the keyboard's.
    std::optional<std::array<bool, 2>> forced_mods;
    // The screen rectangle {x0, y0, x1, y1} of the child the last click went to (the stock callers place the quantity
    // dialog at their button or slot).
    std::array<float, 4> click_rect{-1, -1, -1, -1};
    // The ground drop's confirmation (CEverQuest::LMouseUp's ConfirmationDialog 0x6e, eqstr 9057): the client's
    // flag, set when GameConnection::request_drop_cursor() asked.
    bool* drop_confirm = nullptr;
    // Counts the confirmation box's answers (answer_confirmation_question), from its window or a script's /notify:
    // the next question starts its own time limit.
    std::uint32_t confirm_answers = 0;
    // A text entry question (CTextEntryWnd::Activate): the prompt, the longest answer and the owner's handler.
    struct TextEntry {
        std::string prompt, text;
        int min_chars = 0; // CTextEntryWnd::UpdateButtons: OK only with at least this many
        int max_chars = 0;
        std::function<void(const std::string& text)> done;
        std::function<bool()> owner_valid;
    };
    std::optional<TextEntry> text_entry;
    // A window's own ConfirmationDialog question (the options window's Default Keys, ...): Yes / No, answered
    // with the handler; `timeout_ms` (from when it shows; 0 none) answers no.
    struct Confirm {
        std::string text;
        int timeout_ms = 0;
        std::function<void(bool yes)> done;
        std::string action_label; // named permanent action, with Cancel first
        bool focus_cancel = true;
    };
    std::optional<Confirm> confirm;
    // A permanent action's question (a character's delete, a bulk destroy) asked by code other than a shipped pack's
    // own (a script, a plugin window, an interface Hailstone does not ship), which the client draws itself
    // (draw_client_confirm): an interface Hailstone does not ship may never draw ConfirmationDialogBox, so the player
    // would get no question, and script code could press that box's Yes itself (hs.ClickChild). No Lua code sees or
    // answers this one. A Hailstone addition (the original ran no interfaces or scripts of other authors' code).
    std::optional<Confirm> client_confirm;
    // CColorPickerWnd::Open(caller, colour): the colour to start from (0xRRGGBB) and the caller's notification 0x25
    // with the accepted colour (0xffRRGGBB). `serial` tells a new request from the shown one; `caller` lets a
    // closing caller take its request back.
    enum class ColorPickMode { Rgb, DyeWheel };
    struct ColorPick {
        std::uint32_t rgb = 0;
        std::function<void(std::uint32_t argb)> done;
        int serial = 0;
        const void* caller = nullptr;
        ColorPickMode mode = ColorPickMode::Rgb;
    };
    std::optional<ColorPick> color_pick;
    int color_pick_serial = 0;
    void pick_color(std::uint32_t rgb, std::function<void(std::uint32_t argb)> done, const void* caller = nullptr,
                    ColorPickMode mode = ColorPickMode::Rgb) {
        color_pick = ColorPick{rgb & 0xffffffu, std::move(done), ++color_pick_serial, caller, mode};
    }
    // The key map and its capture (the options window's Keys page).
    ActionsUi* actions = nullptr;
    KeyDiagnostics key_diagnostics;
    // The gamepad's state, mode and bindings (app/gamepad.h; hs.gamepad, app/lua_ui_gamepad.cpp).
    Gamepad* gamepad = nullptr;

    // The game's context menus (CContextMenuManager) a window opened: menus.lua draws them (hs.GameMenus). A row runs
    // `act` when chosen and closes the menus; a row with `submenu` opens it beside the row when hovered.
    // A disabled row keeps its colour, as CContextMenu::AddMenuItem's (enabled 0) does; EnableMenuItem(row, false)
    // @0085bae0 also sets kMenuDisabledRgb.
    static constexpr std::uint32_t kMenuDisabledRgb = 0x808080;
    struct MenuRow {
        std::string text;
        std::uint32_t rgb = 0xffffff;
        bool check = false, enabled = true, separator = false;
        std::function<void()> act;
        std::function<std::vector<MenuRow>()> submenu;
    };
    struct GameMenu {
        float x = 0, y = 0; // the root menu's opening point
        std::size_t parent_row = 0; // the row that opened this submenu
        std::vector<MenuRow> rows;
    };
    std::vector<GameMenu> menus;
    // 0x761f10, CContextMenuManager::PopupMenu @0x862220's test: context menus open only with the ContextMenus
    // option (0xde0d51) and, in game, the player not down (game::context_menus_open).
    bool context_menus() const;
    void open_menu(float x, float y, std::vector<MenuRow> rows) {
        if (!context_menus()) return;
        menus.clear();
        GameMenu m;
        m.x = x, m.y = y, m.rows = std::move(rows);
        menus.push_back(std::move(m));
    }
    // The connection is gone (a camp, a logout, a link death): the open menus and dialogs go with it, so no handler
    // of theirs runs against the next session.
    void drop_session_dialogs() {
        menus.clear();
        quantity.reset();
        text_entry.reset();
        confirm.reset();
        color_pick.reset();
        armor_dye_draft.reset();
    }
    // A menu row that opens the window's own menu (the stock "Window" submenu: CContextMenuManager's default menu,
    // which this client's window menu stands for): sidl.lua opens it for `window_menu` (hs.TakeWindowMenu).
    std::string window_menu;
    // CLOSE_TOP_WINDOW (Escape) went down and no window of the client's own took it: the UI pack may close one of
    // its windows (hs.TakeCloseTopWindow, once). Cleared after each UI frame, so a press nothing took is not kept.
    bool close_top_window = false;
    // CHelpWnd::SetFile(page) and Activate: the help window on help\\<page> (a tip page's WndNotify 1000 link).
    std::function<void(const std::string& page)> open_help;
    // The help window's Tips button: CTipWnd::Activate(pinstCTipWnd_1, -1, 1) (UiApi::activate_tip_of_day).
    std::function<void()> show_tip_of_day;
    // CTipWnd::Activate(tip, 0) on the context tip window (UiApi::activate_tip), for the windows that show one.
    std::function<void(int tip)> activate_tip;
    // A window's Activate on another stock window (the inventory's Face button: CPlayerCustomizationWnd).
    std::function<void(std::string_view screen)> show_window;
    // Whether the active interface asked to present this screen in a recent UI frame.
    std::function<bool(std::string_view screen)> window_presented;
    // The layout copy window (app/lua_ui_layout.cpp, UiApi's __CopyLayout): the layouts there are to copy
    // (a UI ini and the resolution its keys are stored for: "1280x1024", "Windowed"), and the copy, which answers
    // the eqstr of a refusal and its arguments (none: copied).
    struct LayoutSource {
        std::filesystem::path file;
        std::string label, mode;
        std::filesystem::path character_dir; // the character's folder (core/character_files.h); empty: defaults.ini
        std::string world;                   // its world's folder, when this server has characters on several
        bool has_key_bindings = false;       // another character with a saved hailstone.ini
        bool has_nameplates = false;         // another character with saved native or Crest nameplates
    };
    // What is copied with the window places: the original's three boxes and Hailstone's per-character settings.
    struct LayoutCopyParts {
        bool hot_buttons = false, loadouts = false, socials = false;
        bool chat = false, options = false, key_bindings = false, nameplates = false;
    };
    std::function<std::vector<LayoutSource>()> layout_sources;
    // Hailstone: the copy also brings the UI's window layout (the character's ui-<pack>.txt keys, LuaUi::
    // copy_character_layout) from that character's folder; an empty folder (defaults.ini) the shared layout.
    std::function<void(const std::filesystem::path& character_dir)> copy_ui_layout;
    std::function<std::pair<ui::lua::LuaUi*, std::string_view>()> layout_profile_pack;
    std::function<std::optional<std::pair<std::uint32_t, std::vector<std::string>>>(
        const LayoutSource& from, const LayoutCopyParts& parts)> copy_layout;
    // The server select screen (eqmain's serverselect, app/lua_ui_login.cpp) while the client shows it: the client's
    // view of the world list, the world played last on this login server (empty: none), and what the window asked
    // for (ui::ServerSelectAction as an int; the client takes it).
    ui::ServerSelectView* server_select = nullptr;
    std::string last_server;
    std::optional<int> server_select_action;
    // Hailstone: the client's own login and character select screens drawn by a UI pack (app/lua_ui_pregame.cpp):
    // their views while the client shows them, and what the pack's window asked for (ui::LoginAction and
    // ui::CharacterSelectAction as ints; the client takes them). login_server: the saved server's name after the
    // login (server and character select).
    ui::LoginView* login = nullptr;
    std::optional<int> login_action;
    // Hailstone: the box set launched from this window (app/box_launcher.h; null: none), on every screen, and what
    // its panel asked (ui::BoxLaunchAction as an int, and the row; the client takes it).
    ui::BoxLaunchView* box_launch = nullptr;
    std::optional<std::pair<int, int>> box_launch_action;
    // Hailstone: the in-game Box Set window's sets (ui::BoxPickView; null outside the world), what it asked
    // (ui::BoxPickAction as an int, and the index), and whether hs.BoxSets was read since the client last looked
    // (the online states are read again only while the window reads them).
    ui::BoxPickView* box_pick = nullptr;
    std::optional<std::pair<int, int>> box_pick_action;
    bool box_pick_asked = false;
    ui::CharacterSelectView* char_select = nullptr;
    std::optional<int> char_select_action;
    // Hailstone: the client's own character creation (ui::character_create_screen) drawn by a UI pack, the same way:
    // its view while the client shows it, and what the pack's window asked for (ui::CharacterCreateAction as an int).
    ui::CharacterCreateView* char_create_view = nullptr;
    std::optional<int> char_create_action;
    std::string login_server;
    // The character creation (CCharacterCreation, app/lua_ui_login.cpp) while the client shows it, and its two ends:
    // the name and character sent for approval (Send_OP_ApproveName), and Cancel (back to the character list).
    bool char_create_open = false;
    std::function<void(const std::string& name, const net::CharCreate& request)> char_create_submit;
    std::function<void()> char_create_cancel;
    // Character select and creation (GameState 1 / 2): the model player the scene shows (null: none; app/
    // pre_game_scene.h), the model a spawn is drawn with, and what creation keeps of the model's look (the window
    // character's copy, game/char_create_look.h). The customization window works on the model player there.
    game::Spawn* model_player = nullptr;
    std::function<std::shared_ptr<const assets::CharacterModel>(const game::Spawn&)> model_for;
    game::CharCreateLook* char_create_look = nullptr;
    // Bug reports (app/bug_report.h). The screenshot for one, taken this frame (the bug report window hides for it);
    // a report saved with the client's own facts, logs and screenshots added (nullopt: it could not be written). The
    // report is written on a thread of its own (its logs run to tens of MB): the future is ready once it is.
    // `bug_report_now` fills a report at its Send (the facts: zone, place, target; the screenshot's bytes), so a
    // Send that waits its turn to be written still says what was so when it was made (null: save_bug_report does).
    std::function<void()> bug_report_capture;
    std::function<void(BugReport& report)> bug_report_now;
    std::function<std::future<std::optional<SavedBugReport>>(BugReport report)> save_bug_report;
    // The report made at this start from the last run's crash (null: none, or the player closed its window), a note
    // added to it (the report is written again), and the window closed.
    const SavedBugReport* crash_report = nullptr;
    std::function<void(const std::string& note)> crash_report_note;
    std::function<void()> crash_report_close;
};

// A permanent action's question asked by code other than a shipped pack's own: the client's own window
// (UiHost::client_confirm), shown whatever the interface draws and answered only by the player.
void ask_client_confirm(UiHost& host, UiHost::Confirm c);
// Whether either question is up (a second permanent action waits for the first's answer).
bool confirm_open(const UiHost& host);
// The player's answer to UiHost::client_confirm: closes it, then calls its handler.
void answer_client_confirm(UiHost& host, bool yes);
// Draws UiHost::client_confirm (ImGui), above every other window: the client, each frame after the interface's
// windows (ClientApp::run_frame).
void draw_client_confirm(UiHost& host);
// Whether ConfirmationDialogBox asks to destroy an item or augment or disband a guild.
// Only the pack's own code can press Yes (hs.ClickChild, WindowButton, ClickChildAt).
bool destructive_confirmation_up(const UiHost& host);
// Whether a Yes on ConfirmationDialogBox from code (`by_code`: a script, a plugin, code other than the pack's own)
// is refused because destructive_confirmation_up: logged when it is. Every way code can press that Yes asks it
// (hs.ClickChild, WindowButton, ClickChildAt, a script's /notify and Window[...].Child[...].LeftMouseUp).
bool refuse_code_destroy_yes(const UiHost& host, bool by_code);

// CQuantityWnd::Open (game/quantity_dialog.h) for a window: accepted at once calls `done`, else shows the dialog.
void open_quantity(UiHost& host, const game::QuantityOpen& in, std::function<void(std::int32_t)> done,
                   std::function<bool()> owner_valid = {});

class UiApi {
public:
    explicit UiApi(UiHost& host);
    ~UiApi();
    UiApi(const UiApi&) = delete;
    UiApi& operator=(const UiApi&) = delete;

    // Adds the functions to the `hs` table on the top of the stack.
    void register_functions(lua_State* L);
    // Once per frame before the scripts run (frame count, per-frame caches).
    void begin_frame(bool has_ui_frame = true);

    // CTipWnd::Activate(tip, 0) on the context tip window (help\\tips\\ctx*.html; the table at 0xb503ac): false when
    // its options keep it hidden.
    bool activate_tip(int tip);
    // CTipWnd::Activate(-1, force) on the tip of the day window (help\\tips\\totd.txt; at each zone-in, and the help
    // window's Tips button with `force`).
    bool activate_tip_of_day(bool force);
    // StockWindow::activate on a window (the story window's ShowAuto: CDisplay::InitGameUI).
    bool activate_window(std::string_view screen, int arg);
    // A click on spell gem `gem` (0-based) of the spell bar (CCastSpellWnd::HandleSpellLeftClick / RightClick).
    bool click_gem(int gem, bool right);
    // Whether a Lua window stands in for the stock window `screen` (its script asked for it with hs.ReplaceWindow
    // during the last frames), so the matching temporary C++ window stays off.
    bool replaces(std::string_view screen) const;
    // Lua window `window` is painted (ui::lua::LuaUi::set_paint_listener). Kept by a cached HUD instead of drawn: the
    // screens its last draw replaced stay replaced. About to draw live: they are forgotten, and what this draw asks
    // for (hs.ReplaceWindow) is its list, an empty one included.
    void window_painted(std::string_view window, bool kept);
    // The stock window's open state, as the game's show / hide calls change it (keys, buttons).
    bool shown(std::string_view screen) const;
    void show(std::string_view screen, bool show);
    void toggle(std::string_view screen);
    // A right click on an inventory item: a bag opens or closes its container window, anything else is inspected.
    void right_click_item(const net::ItemSlot& slot);
    void right_click_item(const net::ItemSlot& slot, net::SlotClickKeys keys); // with these modifier keys
    // Hailstone's menu on another player at x, y (app::open_player_menu); false when it did not open.
    bool open_player_menu(std::uint32_t spawn_id, float x, float y);
    // The OPEN_INV_BAGS / CLOSE_INV_BAGS / TOGGLE_INV_BAGS keys: every bag in the general slots opens or closes.
    void open_all_bags();
    void close_all_bags();
    void toggle_all_bags();
    // A new interface (a /loadskin): no bag open and both bag keys set to open, as on a new UiApi. The original's
    // CDisplay::ReloadUI @0x49d6b0 runs CleanGameUI @0x4936e0, which deletes CContainerMgr and CInvSlotMgr, and
    // InitGameUI @0x4973f0 builds them again (the CInvSlotMgr constructor @0x697d00 sets both keys).
    void reset_bags();
    // The CMD_TOGGLE_BANK_BAGS key: the bank's and the shared bank's bags open (the bank window showing) or close.
    void toggle_all_bank_bags();
    // The MAIN / ABILITIES / COMBAT / SOCIALS keys: the Actions window on that page, closed when already showing it.
    void actions_key(int page);
    // A left click on a child of a stock window, as the Lua window's click would make it (testing aids).
    // `button` as StockWindow::click takes it ("left", "rightup", "rightheld", ...).
    bool click_child(std::string_view screen, std::string_view child, std::string_view button = "left");
    // A hot bar button's click (CHotButtonWnd: the cursor's hot button goes there, else it is pressed; "right" and
    // "rightheld" as StockWindow::click_hot_button takes them; testing).
    bool click_hot_button(std::string_view screen, std::string_view child, std::string_view button = "left");
    // A left click on row `row` (column `column`) of a stock window's list (testing aids).
    bool click_list(std::string_view screen, std::string_view child, int row, int column);
    // The same with the keys held (1 shift, 2 ctrl) on a list that selects several rows (testing aids).
    bool select_list(std::string_view screen, std::string_view child, int row, int mods);
    bool double_click_list(std::string_view screen, std::string_view child, int row);
    bool header_click_list(std::string_view screen, std::string_view child, int column);
    // A combo box's choice picked, and a list's rows (all their texts) (testing aids).
    bool select_combo(std::string_view screen, std::string_view child, int index);
    std::vector<std::vector<std::string>> list_rows(std::string_view screen, std::string_view child);
    // Typing `text` into an edit box of a stock window, and the text / checked state the window gives a child
    // (testing aids).
    bool set_child_text(std::string_view screen, std::string_view child, const std::string& text);
    std::optional<std::string> child_text(std::string_view screen, std::string_view child);
    std::optional<bool> child_checked(std::string_view screen, std::string_view child);
    std::optional<bool> child_shown(std::string_view screen, std::string_view child);
    // The enabled state the window gives a child (nullopt: the XML's), and a link clicked in an STML child (testing
    // aids).
    std::optional<bool> child_state(std::string_view screen, std::string_view child);
    // Window[w].Child[c] for the MQ TLOs (mq::Context::window_child): what the stock window gives the child (its
    // text, enabled and shown state, a gauge's value, with `rows` a list's rows), from its own state, so it answers
    // without anything drawn. MQ's names are taken (window_name / game::canonical_child, then the name as
    // given); nullopt for a window this client does not have.
    std::optional<mq::WindowChild> window_child(std::string_view window, std::string_view child, bool rows);
    // The stock window a script's or /notify's name means: MQ's names (game::canonical_window), then a window's own
    // name in any case, as MQ's FindMQ2Window matches it. The canonical name for a window this client does not have.
    std::string window_name(std::string_view window) const;
    // Window[w].Open's UI answer and DoOpen / DoClose, by window_name.
    bool window_shown(std::string_view window) const;
    bool show_window(std::string_view window, bool show);
    bool stml_link(std::string_view screen, std::string_view child, int message, std::string_view data);
    // The rows' first texts of a stock window's list (testing aids).
    std::vector<std::string> list_texts(std::string_view screen, std::string_view child);
    // A right click on a stock window at x, y (its context menu), and a click on row `row` of open context menu
    // `menu` (0-based; a submenu row opens its submenu) (testing aids).
    bool context_menu(std::string_view screen, float x, float y);
    bool menu_click(int menu, int row);
    // A setting a stock window keeps (StockWindow::setting: the pet window's "popup"), nullopt when the window has
    // no such setting; and setting it (false when it has none).
    std::optional<int> window_setting(std::string_view screen, std::string_view name);
    bool set_window_setting(std::string_view screen, std::string_view name, int value);
    // A tab box's page on a stock window (COptionsWnd_SetTabPage: /filter's chat page 4).
    void set_tab_page(std::string_view screen, std::string_view child, int page);
    // /map (Cmd_map) on the map window: the eqstr lines it says (none while the window is closed).
    std::vector<std::uint32_t> map_command(std::string_view args);
    // /note <text> (Cmd_note_AddNote): false when it failed (13224).
    bool add_player_note(std::string_view text);
    // Hovers row `item` of open EQ menu `menu` (0-based; testing aids).
    void cascade_hover(int menu, int item);
    // What was read from the game files once (the EQ menu's CascadeMenu.txt) is read again when next needed: the
    // layers changed (another server's assets folder).
    void reload_game_files();

    // The window places of a character (ui/ui_ini.h): the game's defaults.ini under the character's UI.ini (`file`,
    // in the character's folder, core/character_files.h; `seed`, the game's UI_<name>_<server>.ini, is read while
    // `file` does not exist). The windows are placed again and take their stored shown states; the windows' own
    // files (chat.ini, AddressBook.txt) are read from the folder of `file`.
    void load_layout(const std::filesystem::path& defaults, const std::filesystem::path& file,
                     const std::filesystem::path& seed);
    // Writes the character's file when a window moved or was shown or hidden.
    bool save_layout();
    // The character's UI.ini not written (ui::UiIni::set_read_only): a window showing a box, whose file it is.
    void set_layout_read_only(bool on);
    std::string character_layout_settings() const;
    void reload_imported_layout();
    void reload_chat_colors();
    // The chat windows' layout as the character's UI ini keeps it ([ChatManager] keys and values), and a revision that
    // moves with every change: what a box sends its display. On the display, a box's layout taken in place of its own
    // (kept apart, never saved: the box saves the character's).
    std::uint64_t chat_layout_revision() const;
    std::vector<std::pair<std::string, std::string>> chat_layout() const;
    void take_chat_layout(const std::vector<std::pair<std::string, std::string>>& entries);
    // In a box: a chat tab's menu opened at x, y, and a chat link acted on, as the display asked (net::box::CommandKind
    // ChatMenu, ChatLink).
    void open_chat_menu(int tab, bool modern, float x, float y);
    void chat_link(int kind, const std::string& data);
    void clear_layout_profile_undo();
    // The character's UI ini load_layout read (empty before one).
    const std::filesystem::path& layout_file() const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

// /notify <window> <child> <notification> [value] (MQ's WindowNotify, app/window_notify_run.cpp): the client's
// state for what E3 presses (game/window_notify.h), else the stock window through `api` (null: no UI). A script's
// (plugin::caller_name() not empty) Yes on a destroy's question is refused (refuse_code_destroy_yes). False when the
// line was refused (no connection, a bad line, that Yes); true when it went to the client or the window.
bool run_notify_command(UiHost& host, UiApi* api, std::string_view args);
// MQ's window methods read in a line (mq::Context::window_act): LeftMouseUp / RightMouseUp go as /notify sends
// them, DoOpen / DoClose show or hide the stock window. Held to the caller's 'actions' capability.
bool run_window_act(UiHost& host, UiApi* api, std::string_view window, std::string_view child, std::string_view action);
// What the mouse carries (MQ's Cursor reads), in hs.CursorAttachment's order (app/lua_ui.cpp): a held item, a hot
// button, a spell from the book, then money. nullopt out of the world or with nothing held. UiHost's state alone: the
// window and a box answer it the same way.
std::optional<mq::CursorHold> cursor_hold(const UiHost& host);

// The chat keys (game/chat_input.h; app/lua_ui_chat.cpp): the active chat window's input takes the keyboard with
// `text` added (hs.ChatTakeFocus), and the chat buffer is cleared (slots 479 / 480).
void request_chat_focus(const std::string& text);
// A buff countdown's next redraw (hs.BuffSlot): the steady clock's next whole second, or its next quarter second under
// a minute. On the clock's seconds, not each buff's own: every buff in a tray is drawn on the same refreshes. A buff's
// own second shows up to that much later, a steady offset.
std::chrono::milliseconds buff_redraw_in(std::int64_t ms_left, std::chrono::steady_clock::time_point now);
// Hailstone: the chat's lines to the character's chat_history.txt (what the windows keep, each its last 1000; on
// camping, quitting, going back to the login and every few minutes). `ending`: the session's lines go now, so the next entry into the world puts them
// back (chat_layout_loaded) instead of keeping them.
void save_chat_history(bool ending);
// The chat was emptied with nothing of it to save (a shown box let go of: its character's files are the box's): the
// next layout reads its chat_history.txt again, the same character's too, and no later save writes to that file.
void forget_chat_history();
// The loot window's Link All (CLootWnd_LinkItemToChat): these item tags into the active chat window's input, which
// sends each line that fills up (hs.ChatTakeFocus).
void request_chat_link_all(std::vector<std::string> tags);
// The REPLY key: the active chat window's input holds "/tell <the last tell's player> " and takes the keyboard.
void reply_to_last_tell();
// The active chat window's input holds `text` instead of what was typed and takes the keyboard (the TELL,
// CMDMODE_SAY and CMDMODE_EMOTE keys).
void put_chat_input(const std::string& text);
// The chat keys of ClientApp::key_command (app/lua_ui_chat.cpp): TELL ("/tell "), RTARGET ("/rtarget <the player at
// the reply index>"), HISTORY_UP / HISTORY_DOWN (a line sent before into the input) and PAGEUP / PAGEDOWN (the
// active window's output scrolls a page; dir -1 up, 1 down).
void tell_key();
void reply_target_key();
void chat_history_key(bool older);
void chat_page_key(int dir);
// Drops the chat keys' requests no chat window has taken yet (a focus or text request, a page); chat_host_gone does
// when its host goes, so they do not reach the next session's chat.
void forget_chat_requests();
void clear_chat_buffer();
// /chatfontsize: the active chat window's font (0..10; false without one). /clearchat, /clearallchat: the active
// window's lines, or every window's, are not shown again.
bool set_active_chat_font(int font);
// /channel: the active chat window's channel for plain typed text (CChatWindow +0x22c: 8 say, 7 a tell to `name`,
// 0x14 chat channel `name`, `index` in the joined list, -1 when not joined, ...).
bool set_active_chat_default(int channel, const std::string& name = {}, int index = -1);
// /report: the chat windows' visible text (CChatWindowManager::GetAllVisibleText).
std::string chat_visible_text();
// The character's UI ini the chat windows keep [ChatManager] in (null before one is loaded).
ui::UiIni* chat_ui_ini();
void clear_chat_windows(bool all);
// One of the player's abilities as the Ability Book sees it, for MQ's Me.AbilityReady and the rest
// (app/lua_ui_abilitybook.cpp): by its name (a discipline's also without its " Rk. II"), an AA's group or a skill's
// number. nullopt when the player has no such ability (a passive AA counts as none).
std::optional<mq::AbilityState> ability_state(UiHost& h, mq::AbilityKind kind, std::string_view name);
// The character's autoskill list in order, with each ability's name ("" for one the player no longer has), for
// scripts (hailstone.autoskill_list).
std::vector<std::pair<game::AutoskillRule, std::string>> autoskill_list(UiHost& h);
// Uses one of the player's abilities as its hot button does (the Ability Book's path; hailstone.use_ability): false
// when the player has no such ability or is not in the world. Readiness is the server's and the game's to refuse.
bool use_ability(UiHost& h, mq::AbilityKind kind, std::string_view name);
// /doability <name> (Hailstone's extension): the player's ability of that name, as use_ability finds it, trying a
// skill first, then a discipline, then an activated AA. nullopt when none matches, else whether it was used.
std::optional<bool> use_ability_named(UiHost& h, std::string_view name);

// At the top of a call that may act on the character (app/box_ui_call.h): with the host's box_call set and the call
// one box_forwarded_call names, its arguments (nil, booleans, numbers, strings) go to the box and it returns true,
// with true on the Lua stack as its one result; otherwise false and the call runs here.
bool forward_ui_call(lua_State* L, UiHost& h, std::string_view name);
// In a box: the display's call run as its own windows would (hs.<name> with the arguments). False when it is not one.
bool run_ui_call(lua_State* L, const UiCall& call);

} // namespace hailstone::app
