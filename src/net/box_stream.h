#pragma once

// The messages between a headless box and the display (Hailstone's own; docs/research/headless-boxes.md,
// "Messages"). Every one starts with the same header; written with ByteWriter and read with ByteReader. A message
// that is short, past its limits, of another format version or with bytes left over is refused (nullopt), which
// the display treats as a gap in the stream.
//
// Built so far: the box's forwarded packets, one batch a tick, and its own state (step 1d); the catch-up log in
// parts and the display's resync request (1e); the display's watch (2b); the attach request (3a); the box's chat
// lines (3c). The lockstep frames, remote windows and the display's commands come with the steps that use them.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

#include "net/chat_event.h"
#include "net/packet.h"

namespace hailstone::net::box {

inline constexpr std::uint16_t kFormatVersion = 1;
// From the previous work until measured: a message at most 8 MiB.
inline constexpr std::size_t kMaxMessage = std::size_t{8} << 20;
inline constexpr std::size_t kMaxCharacterName = 64;
// A catch-up part, at most (the design's 1 MiB): a zone-in's burst goes in several.
inline constexpr std::size_t kMaxCatchupPart = std::size_t{1} << 20;
inline constexpr std::uint32_t kMaxCatchupParts = 4096;

enum class Kind : std::uint16_t {
    Packets = 1,  // a batch of one tick's forwarded packets
    OwnState = 2, // the box's own state, the whole record each time it changes
    // The catch-up log (box to display): begin (how many parts), the parts (packets, numbered by the header's
    // sequence from 0), end (the parts again, and the live stream's sequence it goes on from). The live stream's
    // messages around it keep their own numbering.
    CatchupBegin = 3,
    CatchupPart = 4,
    CatchupEnd = 5,
    OwnPossessions = 6, // the box's items and coin, the whole record each time they change
    // Box to display, outside the stream (the header's sequence unused): attach to me (/foreground in the box, step
    // 3a). The display keeps the latest and carries it out.
    AttachRequest = 7,
    // Box to display, while attached (3c): chat lines the box made, numbered by the box (ChatLine), in the stream's
    // order with its packets. Its ring of recent lines goes the same way, ahead of the live ones.
    ChatLines = 8,
    // Box to display, while attached, in the stream (the remote windows, docs/research/headless-boxes.md "Which windows
    // are the box's"): a frame of the box's windows (UiFrame below), one of ImGui's own textures made, changed or let
    // go (UiTexture), and the names of the pictures its windows draw (UiNames), each before the frame that uses it.
    UiFrame = 9,
    UiTexture = 10,
    UiNames = 11,
    // Box to display, while attached, in the stream: the box's chat windows' layout (ChatLayout below), whole, when it
    // changes and to a display that holds none. The box owns the character's chat settings; the display's chat windows
    // take their tabs and routing from it.
    ChatLayout = 12,
    // Box to display, while attached, in the stream: the character's UI settings (its window layout and the like,
    // ui::lua::LuaUi::character_setting keys), which the box keeps (UiSettings below): all of them to a display that
    // holds none, then what changed.
    UiSettings = 13,
    // Box to display, while attached, in the stream: something of the display's the box's windows asked for
    // (DisplayRequest below): one of the display's windows opened (the box's EQ menu's Map or Options row), a key of
    // the display's run. The box owns every window but the display's few (app/box_windows.h); these are how its
    // windows reach those.
    DisplayRequest = 14,
    // Display to box: build my copy again (the header's epoch is the copy's, its sequence the last good one).
    Resync = 16,
    // Display to box: what the display wants of this box (Watch below). The header's epoch and sequence are unused.
    Watch = 17,
    // Display to box (step 4): a command (Command below). The header's sequence is the display's own count for this
    // box (a repeat or an older one is dropped), its zone generation the copy's when it was given (a gameplay command
    // of another zone is dropped).
    Command = 18,
    // Display to box (step 4d): the body's motion while the display moves it (Motion below), once a display frame
    // that ran a step. The header's sequence is the display's own count of motions (an older one is dropped), its
    // zone generation the copy's.
    Motion = 19,
    // Display to box: the display's UI (UiSetup below), at an attach and when it changes; the header's sequence and
    // zone generation unused.
    UiSetup = 20,
    // Display to box: draw me a frame of your windows (UiFrameRequest); one at a time, the next asked once it came.
    UiFrameRequest = 21,
    // Display to box: the display's mouse and keys for the box's windows (UiInput below), in the order they came; the
    // header's sequence and zone generation unused.
    UiInput = 22,
    // Display to box: the display's options the box's windows read (DisplayOptions below: values and choices of the
    // names the box asked to watch, DisplayRequest WatchOption), each when it changes; the header's sequence and zone
    // generation unused. The machine's options are the display's (it applies and saves them); the box's Options
    // window shows and changes them (DisplayRequest SetOption).
    DisplayOptions = 23,
};

// What the display wants of a box (docs/research/headless-boxes.md, "The stream").
enum class Watch : std::uint8_t {
    None = 0,     // its own state alone (the default): the display keeps no copy of it
    Copy = 1,     // a copy kept live but not drawn: the filtered stream (presentation left out, positions coalesced)
    Attached = 2, // the copy drawn: everything forwarded
};
// Display-to-box kinds, which the display's receiver never takes as part of a stream.
inline bool from_display(Kind k) {
    return k == Kind::Resync || k == Kind::Watch || k == Kind::Command || k == Kind::Motion || k == Kind::UiSetup ||
           k == Kind::UiFrameRequest || k == Kind::UiInput || k == Kind::DisplayOptions;
}
// Box-to-display requests, which are not part of the stream either: a receiver leaves them alone (no gap).
inline bool box_request(Kind k) { return k == Kind::AttachRequest; }

// What a Kind::Command asks of a box.
enum class CommandKind : std::uint8_t {
    Line = 1, // a line typed on the display while the box is attached: run as typed in a window (4a)
    // Management commands (4b): to any box, attached or not, in any zone (the header's zone generation unused).
    Quit = 2,           // in the world /exit, anywhere else at once (BoxLogin::quit)
    Camp = 3,           // camp to character select, and stay there
    EnterCharacter = 4, // the text names the character: entered from character select, or camped to it first
    // Keys (4c), gameplay commands as a line is: attached, in the zone they were pressed in. The values:
    Key = 5,       // {key command}: one the box runs as a window (app/character_keys.h)
    Target = 6,    // {spawn id}: the target a target cycle key picked on the display
    HotButton = 7, // {bar, page, button}: that button pressed; the text is the button as the display shows it
                   // (ActionsUi::hot_button_spec, "" empty), which the box keeps there first
    // The chat windows' (the box owns the chat settings, docs/research/headless-boxes.md "Which windows are the box's"):
    ChatMenu = 8, // {tab slot, x, y}: a chat tab's right-click menu, opened in the box there; text "modern" for the
                  // Modern pack's menu (hs.ChatMenu's second argument), else ""
    ChatLink = 9, // {link kind}: a link clicked in a chat line that asks the server (an item's, an achievement's); the
                  // text is the link's data as the line holds it
    // {mouse x, mouse y}: a call of the display's own windows that acts on the character (app/box_ui_call.h), run in
    // the box's; the text is the call (encode_ui_call), the mouse where the display's was (a menu it opens opens there)
    UiCall = 10,
    // {what, id, has point}: a left click in the display's world, picked from its view (4e): what 1 the ground (the
    // cursor's item dropped, CEverQuest::LMouseUp: the box asks first, as the window does), 2 a spawn (targeted, or
    // the cursor's item or coin given to it: app/world_click.h), 3 a door (used, with the cursor's key or the lock's
    // skill; the text is where the pick met it, "x y z", when has point is 1: its reach is measured from there), 4 a
    // ground object (picked up, or the tradeskill container opened); 5 a right click on a spawn (CEverQuest::RMouseUp:
    // a merchant or banker opened, a corpse looted, a consider, a player's menu), the third value the display's mouse
    // options (kRightClick*) and the text where the mouse was, "x y" (the player's menu opens there)
    WorldClick = 11,
};
inline constexpr std::int32_t kWorldClickGround = 1, kWorldClickSpawn = 2, kWorldClickDoor = 3, kWorldClickObject = 4,
                               kWorldClickSpawnRight = 5;
// A right click's options, the display's (mouse.right_click_consider, mouse.right_click_corpse_consider,
// mouse.player_menu): WorldClick's third value.
inline constexpr std::int32_t kRightClickConsiderNpc = 1, kRightClickConsiderCorpse = 2, kRightClickPlayerMenu = 4;
inline bool management_command(CommandKind k) {
    return k == CommandKind::Quit || k == CommandKind::Camp || k == CommandKind::EnterCharacter;
}
inline constexpr std::size_t kMaxCommandText = 2048; // a command's text at most (the previous work's limit)
struct Command {
    CommandKind kind = CommandKind::Line;
    std::string text;
    std::array<std::int32_t, 3> values{}; // Key, Target, HotButton (above)
    bool operator==(const Command&) const = default;
};

// A box run's presence uuid as 16 bytes: a new epoch is a new copy.
using Epoch = std::array<std::uint8_t, 16>;
// 32 hexadecimal digits (net::actors::new_uuid's), with or without the usual dashes; nullopt for anything else.
std::optional<Epoch> epoch_from_uuid(std::string_view uuid);

struct Header {
    std::uint16_t version = kFormatVersion;
    Kind kind = Kind::Packets;
    Epoch epoch{};
    std::uint64_t sequence = 0;        // per box and epoch
    std::uint32_t zone_generation = 0; // GameConnection::xtargets().zone: anything of an older one is dropped
    bool operator==(const Header&) const = default;
};
inline constexpr std::size_t kHeaderSize = 2 + 2 + 16 + 8 + 4;

// The session a forwarded packet came in on.
enum class Stream : std::uint8_t { World = 0, Zone = 1 };

struct StreamPacket {
    Stream stream = Stream::Zone;
    AppPacket packet; // the opcode as received, and its body
};
// Each packet's share of a batch: stream, opcode and the body's length.
inline constexpr std::size_t kPacketOverhead = 1 + 2 + 4;

// The box's own state: what the server does not echo back to it (the previous work's field list, "Prior work").
// Not yet: the position report's sequence counters, the extended target slots, the inventory's revision and open
// dialogs, which the attached box's control needs (steps 3 and 4).
inline constexpr std::size_t kOwnGems = 12; // the spell gems (game::kSpellGems; net does not include game)
// The clock the own state's times are on: GameConnection::now_ms's (the steady clock in ms).
std::int64_t clock_ms();
struct OwnState {
    std::string character;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float heading = 0.0f; // 0..512
    float velocity_x = 0.0f, velocity_y = 0.0f, velocity_z = 0.0f;
    bool moving = false;
    std::uint32_t target = 0; // the spawn targeted, 0 none
    std::uint8_t stand_state = 100;
    std::int8_t owner_status = 0;
    bool dead = false, auto_attack = false, auto_fire = false, running = true;
    std::int64_t hp = 0, max_hp = 0;
    // What the box's worn items add to them, which the client works out from its character sheet and the server's
    // points leave out (GameConnection::set_own_hp_items): the player's own spawn shows the sum.
    std::int64_t hp_items = 0, max_hp_items = 0;
    std::uint32_t mana = 0, max_mana = 0, endurance = 0, max_endurance = 0;
    // The cast in progress and the spell timers (4c), which the client keeps itself (CastSpell sets them; no packet
    // carries them): the copy's cast bar and gems show them. Times are on the sender's clock
    // (GameConnection::now_ms, eq_time for the gems' and the recovery's); the wire carries what is left of each, so
    // the receiver's clock need not match, and parse_box_message puts them on the receiver's.
    std::uint32_t cast_spell = 0xffffffffu; // none
    std::uint8_t cast_slot = 0xff;
    std::uint32_t cast_target = 0, cast_time = 0;
    std::int64_t cast_eta_ms = 0;                     // 0: no bar running
    std::array<std::uint32_t, kOwnGems> gem_ready{}; // ready at (eq_time), 0 ready
    std::uint32_t recovery_ready = 0;
    // Who moves the body (4d, docs/research/headless-boxes.md "Who moves the body"): the box's own movers are on
    // (/nav, /stick, /moveto, /follow: the display leaves the body to them) or it is changing zones (the server
    // places it in the next zone: the display takes it again from there), and how many times the box took the
    // body back or the server placed it (a summon, a #goto, a respawn): the display, on a change, gives the body up
    // and takes the box's place.
    bool box_moves = false;
    std::uint32_t body_resets = 0;
    // What the walk animation reads of the body's last step (PlayerStep's): the display animates the box's character
    // from them while the box moves it (/nav, /follow), as from its own steps while it does.
    float speed_run = 0.0f, speed_heading = 0.0f;
    std::uint8_t feet_wet = 0, body_wet = 0, colliding_type = 0;
    bool operator==(const OwnState&) const = default;
};

// The display's moving of the body (4d): each step's result goes to the box, which takes it as its own body's and
// reports it to the server (PlayerStep::report: the position updates, the zone lines, the underworld), with what the
// step did that the display's copy cannot tell the server (MotionEvent).
enum class MotionEventKind : std::uint8_t {
    Jump = 1,           // GameConnection::report_jump(a: the endurance cost)
    MountJump = 2,      // report_mount_jump
    EnvDamage = 3,      // report_env_damage(a: damage, b: type): a fall, drowning, a region's
    SafeFall = 4,       // report_safe_fall
    FlingLanding = 5,   // report_fling_landing
    PositionSample = 6, // record_position_sample(a: reason, at)
    PositionHistory = 7, // send_position_history(a: force)
    StandState = 8,     // set_stand_state(a: the state, b: room to stand)
    SitToggle = 9,      // ProcessControls' forward while unable to move: CEverQuest::Sit
    CloseLoot = 10,     // end_loot
    FollowOff = 11,     // stop_follow(true): the player's keys ended /follow
    TouchSwitch = 12,   // the body walked into switch a (a trap, a touch door, a portal)
    Attack = 13,        // a melee attack ProcessControls asked for, with slot a (DoAttack)
};
struct MotionEvent {
    MotionEventKind kind = MotionEventKind::Jump;
    std::int32_t a = 0, b = 0;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    bool operator==(const MotionEvent&) const = default;
};
inline constexpr std::size_t kMaxMotionEvents = 256; // a frame's at most
struct Motion {
    // The display moves the body; false gives it back (the box steps it again from here).
    bool drives = true;
    // The player's own move, turn or strafe keys this frame: they end the box's /nav, /stick and /follow, as a
    // window's keys end its own.
    bool player_moved = false;
    float x = 0.0f, y = 0.0f, z = 0.0f; // the player's spawn (the feet raised by its floor offset)
    float heading = 0.0f;              // 0..512
    float velocity_x = 0.0f, velocity_y = 0.0f, velocity_z = 0.0f;
    bool moving = false;
    float speed_run = 0.0f, speed_heading = 0.0f;
    std::uint8_t body_wet = 0, feet_wet = 0, head_wet = 0, fly_mode = 0, colliding_type = 0;
    std::uint32_t standing_on = 0;     // the vehicle the floor test stood on
    std::int32_t touching_switch = -1; // pTouchingSwitch, -1 none
    std::int32_t air_supply = 0;
    // The box's take-backs (OwnState::body_resets) the display had seen when it sent this: a motion sent before the
    // box took the body back (a teleport, a summon, a zone change: the display's, in flight) is of the place before,
    // and the box drops it, or it moved the body back there.
    std::uint32_t body_resets = 0;
    std::vector<MotionEvent> events;
    bool operator==(const Motion&) const = default;
};

// The box's possessions (2c). The box moves its items and coin itself (the client applies a move and its inventory
// reconcile keeps the books), so the stream's packets do not carry them: a copy has them from here, kept live or
// built from a catch-up. Coins as platinum, gold, silver, copper.
struct Possessions {
    std::vector<std::byte> inventory; // the body of an OP_CharInventory of every item the box has, its banks' too
    std::array<std::uint32_t, 4> carried{}, cursor{}, bank{};
    std::uint32_t shared_platinum = 0;
    bool operator==(const Possessions&) const = default;
};

// The remote windows (docs/research/headless-boxes.md "Which windows are the box's"). Paths are UTF-8: both ends are
// this build on one machine.
struct UiChatFace {
    std::string family, regular, bold;
    bool operator==(const UiChatFace&) const = default;
};
struct UiSetup {
    std::string pack_id, pack_dir, settings_file, data_root;
    std::vector<std::string> base_dirs, base_ids;
    bool game_art = false;
    bool trusted = false; // a pack Hailstone ships (ui::trusted_ui_pack): UiHost::trusted_ui on the box
    // The fonts (ui::UiFontSetup's fields).
    float font_size = 15.0f, scale = 1.0f;
    std::string font_path, face, face_bold, bundled_fonts_dir;
    std::vector<UiChatFace> chat_faces;
    std::string plate_face, plate_face_bold;
    float plate_size = 15.0f;
    bool plate_bold = false;
    float min_text_points = 0.0f;
    float text_scale = 1.0f;
    float width = 1920.0f, height = 1080.0f; // the screen, in ImGui's units
    bool operator==(const UiSetup&) const = default;
};
inline constexpr std::size_t kMaxUiList = 64; // a setup's folders, ids or chat faces at most
struct UiFrameRequest {
    // The last frame the display holds whole (UiFrame::number; 0 none): the next is a change from it, else whole.
    std::uint64_t have = 0;
    bool operator==(const UiFrameRequest&) const = default;
};
// A box window drawn in the frame: its draw group (netImgui's group id) and ImGui window, and where it is on the
// screen (the display's mouse goes to the box over it, step 4).
struct UiWindow {
    std::uint64_t group = 0;
    std::string name;
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool mouse = true; // takes the mouse (not a tooltip: ImGuiWindowFlags_NoMouseInputs)
    bool top = false;  // drawn over the display's own windows (a menu, a popup, a tooltip), and takes the mouse there
    bool operator==(const UiWindow&) const = default;
};
inline constexpr std::size_t kMaxUiWindows = 1024;
// The box's cursor attachment (UiFrame::cursor): a hot button (its face: icon and label) or a book spell (its icon,
// and its name in `label`). The icon by number, as the display's UiTextures names it: a spell gem's icon
// (gem_icon), an item's (item_icon) or a spell's (spell_icon), or none (a social's face is its label).
enum class UiCursorKind : std::uint8_t { HotButton = 1, BookSpell = 2 };
enum class UiCursorIcon : std::uint8_t { None = 0, Gem = 1, Item = 2, Spell = 3 };
struct UiCursor {
    UiCursorKind kind = UiCursorKind::HotButton;
    UiCursorIcon icon = UiCursorIcon::None;
    std::uint32_t icon_number = 0;
    std::string label;
    bool operator==(const UiCursor&) const = default;
};
struct UiFrame {
    std::uint64_t number = 0; // from 1, per box run
    std::uint64_t base = 0;   // the frame `draw` is a change from (0: whole)
    bool keyboard = false;    // the box's windows take the keys (a field typed in, ui::keyboard_for_ui)
    // What the box holds on its cursor that the display does not know (UiHost cursor_button, cursor_spell: a hot
    // button or a book spell picked up in its windows), for the display to draw at its own mouse, as it draws the item
    // or money held (hs.CursorAttachment): no round trip behind the pointer.
    std::optional<UiCursor> cursor;
    std::vector<UiWindow> windows;
    // netImgui's draw frame command (CmdDrawFrame, offsets form), as it is: ui/remote_frame.h checks and reads it.
    std::vector<std::byte> draw;
    bool operator==(const UiFrame&) const = default;
};
enum class UiTextureOp : std::uint8_t { Create = 1, Update = 2, Destroy = 3 };
enum class UiTextureFormat : std::uint8_t { Rgba32 = 1, Alpha8 = 2 };
// One of ImGui's own textures (the font atlas's pages), by its ImTextureData::UniqueID: made (its size, then the
// rows of its pixels in parts), changed (a rectangle's pixels) or let go. A part is at most kMaxUiTexturePart.
struct UiTexture {
    std::uint32_t id = 0;
    UiTextureOp op = UiTextureOp::Create;
    UiTextureFormat format = UiTextureFormat::Rgba32;
    std::uint32_t width = 0, height = 0;    // the texture's
    std::uint32_t x = 0, y = 0, w = 0, h = 0; // the rectangle `pixels` fills (Create and Update)
    std::vector<std::byte> pixels;
    bool operator==(const UiTexture&) const = default;
};
inline constexpr std::size_t kMaxUiTexturePart = std::size_t{1} << 20;
inline constexpr std::uint32_t kMaxUiTextureSide = 16384;
// One of the display's input events for the box's ImGui (step 4), as ImGui's own: `code` an ImGuiKey (a named key
// or one of ImGuiMod_Ctrl, _Shift, _Alt, _Super), a mouse button or a character; `down` a key's or button's state,
// or the window's focus; `x`, `y` a mouse position (-FLT_MAX: none) or a wheel's turn. Both ends are this build, so
// ImGui's numbering is shared; the box checks each against it.
enum class UiInputType : std::uint8_t { MousePos = 1, MouseButton = 2, MouseWheel = 3, Key = 4, Text = 5, Focus = 6 };
struct UiInputEvent {
    UiInputType type = UiInputType::MousePos;
    std::uint32_t code = 0;
    bool down = false;
    float x = 0.0f, y = 0.0f;
    bool operator==(const UiInputEvent&) const = default;
};
inline constexpr std::size_t kMaxUiInputEvents = 4096;
// Names of the pictures the box's windows draw (ui::TextureNames: an id and what it names).
struct UiName {
    std::uint64_t id = 0;
    std::string name;
    bool operator==(const UiName&) const = default;
};

// One of a box's chat lines: the box numbers them from 1 in the order it made them (per run), so a display that is
// given a line twice (the ring again after a resync) shows it once.
struct ChatLine {
    std::uint64_t number = 0;
    ChatEvent event;
};
inline constexpr std::size_t kMaxChatText = 64 * 1024; // a line's text, or one of its strings, at most

// What a box asks of the display it draws for (Kind::DisplayRequest).
enum class DisplayRequestKind : std::uint8_t {
    Key = 1,         // run the display's key command `value` (a display window's toggle, the map's, a camera's)
    ShowWindow = 2,  // show the display's window whose stock screen is `text` (app/box_windows.h kDisplayScreens)
    SetOption = 3,   // set the display's option `text` to `value` (one of the machine's, not the character's)
    WatchOption = 4, // send the values of options `text` (a name a line: those a frame's windows read), and their
                     // choices when `value` is 1, now and when they change
    SoundTest = 5,   // play the Individual Sounds option `text` once on the display (its speakers)
    ChatFaces = 6,   // the chat windows' font families, one a line in `text` (the display draws chat)
    RunLine = 7,     // run line `text` on the display: one of its own commands (app/box_view_input.h box_line_home)
    ClientCommand = 8, // run the display's client command: `text` its handler, a line break, its arguments
    SetPackSetting = 9, // a box window set the UI pack's shared setting: `text` its key, a line break, its value (the
                        // display owns and saves the pack's file; a character's settings go the other way)
};
inline constexpr std::size_t kMaxRequestText = 16 * 1024;
// The display's options for the box's windows (Kind::DisplayOptions): each a name with its value (none: not an option
// the display has) and, when watched with them, its choices.
struct DisplayOption {
    std::string name;
    std::optional<std::int32_t> value;
    std::optional<std::vector<std::string>> choices;
    bool operator==(const DisplayOption&) const = default;
};
inline constexpr std::size_t kMaxDisplayOptions = 1024, kMaxOptionChoices = 4096;
struct DisplayRequest {
    DisplayRequestKind kind = DisplayRequestKind::Key;
    std::int32_t value = 0;
    std::string text; // at most kMaxChatText
    bool operator==(const DisplayRequest&) const = default;
};

struct Message {
    Header header;
    std::vector<StreamPacket> packets; // Kind::Packets, Kind::CatchupPart
    std::optional<OwnState> own;       // Kind::OwnState
    std::optional<Possessions> possessions; // Kind::OwnPossessions
    std::vector<ChatLine> chat;        // Kind::ChatLines
    std::uint32_t catchup_parts = 0;   // Kind::CatchupBegin, Kind::CatchupEnd
    std::uint64_t live_sequence = 0;   // Kind::CatchupEnd
    Watch watch = Watch::None;         // Kind::Watch
    std::optional<Command> command;    // Kind::Command
    std::optional<Motion> motion;      // Kind::Motion
    std::optional<UiSetup> ui_setup;   // Kind::UiSetup
    std::optional<UiFrameRequest> ui_request; // Kind::UiFrameRequest
    std::optional<UiFrame> ui_frame;   // Kind::UiFrame
    std::optional<UiTexture> ui_texture; // Kind::UiTexture
    std::vector<UiName> ui_names;      // Kind::UiNames
    std::vector<UiInputEvent> ui_input; // Kind::UiInput
    std::vector<std::pair<std::string, std::string>> chat_layout; // Kind::ChatLayout, Kind::UiSettings
    bool ui_settings_whole = false;                              // Kind::UiSettings: every setting, not changes
    std::optional<DisplayRequest> display_request;               // Kind::DisplayRequest
    std::vector<DisplayOption> display_options;                  // Kind::DisplayOptions
};

// header.kind is set by each. A batch whose encoding would pass kMaxMessage is the caller's to split
// (packets_size gives a batch's size).
std::vector<std::byte> encode_packets(Header header, std::span<const StreamPacket> packets);
std::vector<std::byte> encode_own_state(Header header, const OwnState& own);
std::vector<std::byte> encode_possessions(Header header, const Possessions& p);
std::size_t packets_size(std::span<const StreamPacket> packets);
std::vector<std::byte> encode_catchup_begin(Header header, std::uint32_t parts);
std::vector<std::byte> encode_catchup_part(Header header, std::span<const StreamPacket> packets);
std::vector<std::byte> encode_catchup_end(Header header, std::uint32_t parts, std::uint64_t live_sequence);
std::vector<std::byte> encode_resync(Header header);
std::vector<std::byte> encode_watch(Header header, Watch watch);
std::vector<std::byte> encode_attach_request(Header header);
// Text past kMaxCommandText is cut there.
std::vector<std::byte> encode_command(Header header, const Command& command);
// Events past kMaxMotionEvents are left out.
std::vector<std::byte> encode_motion(Header header, const Motion& motion);
// Strings past kMaxChatText are cut there, a group's rows past kChatGroupMaxRows left out. A message whose encoding
// would pass kMaxMessage is the caller's to split (chat_line_size gives a line's share).
std::vector<std::byte> encode_chat_lines(Header header, std::span<const ChatLine> lines);
std::size_t chat_line_size(const ChatLine& line);
// The remote windows' messages. Strings past kMaxChatText, lists past their limits are cut. A frame or a texture part
// whose encoding would pass kMaxMessage is the caller's to keep under it (ui_texture_parts splits a texture).
std::vector<std::byte> encode_ui_setup(Header header, const UiSetup& setup);
std::vector<std::byte> encode_ui_request(Header header, const UiFrameRequest& request);
std::vector<std::byte> encode_ui_frame(Header header, const UiFrame& frame);
std::vector<std::byte> encode_ui_texture(Header header, const UiTexture& texture);
// Names past what fits in kMaxMessage are the caller's to send in another message (at most 4096 a message here).
std::vector<std::byte> encode_ui_names(Header header, std::span<const UiName> names);
inline constexpr std::size_t kMaxUiNames = 4096;
// The chat windows' layout: the [ChatManager] keys and values of the character's UI ini, as the chat manager saves
// them. Entries past kMaxChatLayoutEntries are left out, strings cut at kMaxChatText.
inline constexpr std::size_t kMaxChatLayoutEntries = 4096;
std::vector<std::byte> encode_chat_layout(Header header, std::span<const std::pair<std::string, std::string>> entries);
// The character's UI settings: `whole` all of them, else what changed (an empty value: the key gone). Entries past
// kMaxChatLayoutEntries are the caller's to send in another message (as changes).
std::vector<std::byte> encode_ui_settings(Header header, bool whole,
                                          std::span<const std::pair<std::string, std::string>> entries);
std::vector<std::byte> encode_display_request(Header header, const DisplayRequest& request);
// Options past kMaxDisplayOptions, and choices past kMaxOptionChoices, are left out.
std::vector<std::byte> encode_display_options(Header header, std::span<const DisplayOption> options);
// Events past kMaxUiInputEvents are left out.
std::vector<std::byte> encode_ui_input(Header header, std::span<const UiInputEvent> events);
// A texture's whole pixels (Create, or an Update of rectangle x, y, w, h) as parts of whole rows of at most
// kMaxUiTexturePart bytes each (a row larger alone goes as one part). `pixels`: the rectangle's rows, `pitch` bytes
// apart in it.
std::vector<UiTexture> ui_texture_parts(const UiTexture& texture, std::span<const std::byte> pixels, std::size_t pitch);
std::size_t ui_texel_bytes(UiTextureFormat format);

// The whole catch-up of `packets`: begin, parts of at most kMaxCatchupPart, end. `header` gives the epoch and zone
// generation; `live_sequence` is the next live message's.
std::vector<std::vector<std::byte>> encode_catchup(Header header, std::span<const StreamPacket> packets,
                                                   std::uint64_t live_sequence);

std::optional<Message> parse_box_message(std::span<const std::byte> bytes);

} // namespace hailstone::net::box
