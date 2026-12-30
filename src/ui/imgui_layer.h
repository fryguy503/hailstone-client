#pragma once

// Dear ImGui context, SDL3 input and drawing for the client and Lua interfaces. See docs/dev-ui.md.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "render/rhi.h"

struct ImFont;
struct ImFontAtlas;
struct ImFontConfig;
struct ImDrawList;
union SDL_Event;

namespace hailstone::platform { class Window; }
namespace hailstone::render { class Renderer; class VkContext; struct FrameInfo; }

namespace hailstone::ui {

class ImGuiRenderer;

// Changes when the UI fonts are rebuilt, including a new face at the same size.
std::uint32_t ui_font_revision();

namespace detail {
// Shared by the default, sized UI, chat and nameplate fonts.
ImFontConfig ui_font_config();
bool build_ui_font_atlas(ImFontAtlas& atlas);

// The fonts Hailstone ships in fonts/ for the plugins and scripts that name MacroQuest's (HSMono's E3): Roboto 3 as
// "RobotoRegular" at 16 px and "RobotoRegular (Large)" at 22 px, both with FontAwesome 4.7's icons merged in, as
// MacroQuest's ConfigureDefaultFont and ConfigureLargeFont make them (MQ's Roboto is 2.0, Apache-2.0; this one is
// 3, under the OFL, as FontAwesome's font is). Times `scale`. A missing file adds nothing of it.
inline constexpr char kRobotoFontName[] = "RobotoRegular";
inline constexpr char kRobotoLargeFontName[] = "RobotoRegular (Large)";
void add_bundled_fonts(ImFontAtlas& atlas, const std::filesystem::path& dir, float scale);
// MacroQuest's icon fonts merged into the font the atlas added last, a `font_px` one, at MacroQuest's sizes for them
// (ConfigureDefaultFont): FontAwesome 4.7's (dir/fontawesome-webfont.ttf, 14 px to 16) and Google's Material Icons
// (dir/MaterialIcons-Regular.ttf, Apache-2.0, shipped as a file of its own: THIRD_PARTY.md), the icons.MD_* scripts
// draw. Only code points the font lacks: none of its own glyph is replaced. Each is merged when its file is there;
// false when FontAwesome's is missing or does not load.
bool merge_icons(ImFontAtlas& atlas, const std::filesystem::path& dir, float font_px);

// How much of a cached HUD an input may change (ImGuiLayer::input_refresh). Quiet: only the windows under the mouse,
// holding the active item or the text cursor, or losing focus, which a cached HUD draws again anyway
// (ui/lua/window_replay.h can_replay): a mouse move, a held button, typing in a text field. Keys: also the windows
// that read the keys (paint::kKeys), for a key no text field takes (a movement key; a key that runs a command bumps
// the Ui revision as it does, ClientApp::update_player), or that read a mouse button (paint::kMouseLeft /
// kMouseRight), for its press or release over the world with no popup open and no item held (the right button that
// turns the camera). Full: anything (a click on a window, another button, the wheel, a modifier, Enter, Escape or Tab
// in a field, the pad, a focus or window change). In that order: the larger wins.
enum class InputRefresh : std::uint8_t { None, Quiet, Keys, Full };
// What a Keys refresh reached: a key, the left or the right button.
struct InputReads {
    bool keys = false, left = false, right = false;
};

// The current context's queued input events: a mouse move over a window or while the UI holds the mouse, and text
// and keys (not modifiers) while a text field has the keyboard, are Quiet; another key (not a modifier) Keys; any
// other event Full. Mouse moves under mouse look are the camera's.
InputRefresh queued_input_refresh(bool mouse_look, InputReads* reads = nullptr);
bool queued_input_needs_refresh(bool mouse_look); // queued_input_refresh is not None
// With no input queued: a held item (a drag, a slider) repaints every frame, Quiet (only its window changes). A text
// field with the keyboard and nothing typed does not: only its caret blinks, which a routine refresh shows
// (ImGuiLayer::text_field_active keeps those painting), so an idle chat input does not repaint the HUD every frame.
constexpr InputRefresh idle_input_refresh(bool item_held, bool text_field_active) {
    return item_held && !text_field_active ? InputRefresh::Quiet : InputRefresh::None;
}

// The current context's settings file from `ini_path` (io.IniFilename points into it) to `to` (UTF-8; empty: none),
// outside a frame. Once ImGui has loaded its settings, those of the file left are saved to it first; then a `to` that
// exists is loaded in their place (ImGui moves the windows already open to its places), and one that does not yet
// starts from them (a character's first entry keeps the places it had) and is written soon. Before that first load
// only the name changes: NewFrame loads it.
void switch_ini_settings(std::string& ini_path, const std::string& to);

// A child window or popup can hold navigation focus for the tracked gamepad window.
bool pad_window_has_focus(const char* name);

// The context-only part of presentation visibility is also usable without SDL or a Vulkan device.
class ImGuiVisibility {
public:
    void set_visible(bool visible);
    bool visible() const { return visible_; }
    void prepare_input(); // before and after NewFrame; hidden input/capture never survives to restoration
    bool finish_frame(bool render); // closes the frame; false means there is no draw data to submit
    bool wants_mouse() const;
    bool wants_keyboard(int requested) const;

private:
    bool visible_ = true;
};
} // namespace detail

struct ImGuiLayerDesc {
    float font_size = 15.0f;          // in points at 100% display scale
    std::filesystem::path font_path;  // TTF to use; empty tries common system fonts, then ImGui's built-in font
    float scale_override = 0.0f;      // > 0 replaces the display content scale
    // Where ImGui keeps its windows' places and sizes (the client's own windows; the Lua windows keep theirs in
    // the character's UI ini); empty keeps none.
    std::filesystem::path ini_path;
    // The shipped fonts/ folder (detail::add_bundled_fonts); empty adds none.
    std::filesystem::path bundled_fonts_dir;
};

// A chat tab's own font face (ImGuiLayer::set_chat_faces): its family, as the font list names it, and its files.
struct ChatFaceFiles {
    std::string family;
    std::filesystem::path regular, bold; // bold empty: the regular one drawn for the bold chat fonts
    bool operator==(const ChatFaceFiles&) const = default;
};

// What the UI's fonts are built from (build_ui_fonts): ImGuiLayer's settings, or a headless box's, which builds the
// display's for the windows it draws there (docs/research/headless-boxes.md "Which windows are the box's").
struct UiFontSetup {
    float font_size = 15.0f;                       // in points at 100% display scale
    float scale = 1.0f;                            // the display scale
    std::filesystem::path font_path;               // ImGuiLayerDesc::font_path
    std::filesystem::path face, face_bold;         // ImGuiLayer::set_font_face
    std::filesystem::path bundled_fonts_dir;       // ImGuiLayerDesc::bundled_fonts_dir
    std::vector<ChatFaceFiles> chat_faces;         // ImGuiLayer::set_chat_faces
    std::filesystem::path plate_face, plate_face_bold; // ImGuiLayer::set_plate_font
    float plate_size = 15.0f;
    bool plate_bold = false;
    float min_text_points = 0.0f;                  // ImGuiLayer::set_min_text_size
    float text_scale = 1.0f;                       // ImGuiLayer::set_text_scale
    bool operator==(const UiFontSetup&) const = default;
};
// The current ImGui context's font atlas built from `setup`, outside a frame, with the UI, chat and name plate fonts
// (ui_font, chat_font, plate_font) and the minimum text size pointing into it. Needs no renderer: the atlas's texture
// is made by whatever renders the context (ImGuiBackendFlags_RendererHasTextures).
void build_ui_fonts(const UiFontSetup& setup);
// The fonts' handles let go (they point into the context's atlas): before the context that built them is destroyed.
void clear_ui_fonts();
// A new context's style (scaled), error recovery and keys, as the client's UI has them.
void configure_ui_context(float scale);

// One per process. Construct after the renderer and destroy before it.
class ImGuiLayer {
public:
    ImGuiLayer(platform::Window& window, render::VkContext& vk, const ImGuiLayerDesc& desc = {});
    ImGuiLayer(platform::Window& window, render::Renderer& renderer, const ImGuiLayerDesc& desc = {});
    ~ImGuiLayer();
    ImGuiLayer(const ImGuiLayer&) = delete;
    ImGuiLayer& operator=(const ImGuiLayer&) = delete;

    // Starts a UI frame after Window::poll_events,
    // then issue ImGui calls, then render() inside the frame's rendering.
    void new_frame();
    // A queued event or an interaction in progress wants a fresh screen UI (input_refresh), and how much of it may
    // change (detail::InputRefresh).
    detail::InputRefresh input_refresh(bool mouse_look, detail::InputReads* reads = nullptr) const;
    // A text field has the keyboard (its caret blinks): a cached HUD paints every routine refresh meanwhile, though
    // nothing else changed (detail::idle_input_refresh).
    bool text_field_active() const;
    // Scene-relative draws use independent lists when the screen UI is cached.
    void start_live_overlays(bool cached);
    ImDrawList* world_draw_list();
    ImDrawList* foreground_draw_list();
    // Ends the frame's scene (VkContext::begin_overlay) and records the UI over it.
    // Call before VkContext::end_frame. If the frame was skipped, call
    // end_frame_without_render() instead so ImGui's frame is closed.
    void render(const render::FrameInfo& frame, bool cached = false);
    // Append UI after the scene. Present these draws before starting another UI frame. With `cached` (a module that
    // keeps the HUD, app/hud_refresh.h) the HUD's draws come only on a frame that paints it, between the live
    // overlays' (start_live_overlays), and the result says which they are; else every draw is the UI's to draw.
    render::rhi::Hud render(std::vector<render::rhi::Draw>& draws, bool cached = false);
    void end_frame_without_render();
    // The Vulkan backend on the context's device: let go before a lost device is torn down, made again on the new one
    // (ClientApp::recover_device). The ImGui context, its windows and settings stay; render must not be called while
    // released.
    void release_device();
    void attach_device();
    // Presentation only: hiding retires input/drag/focus, not a window's shown state or saved layout.
    void set_visible(bool visible);
    bool visible() const { return visibility_.visible(); }

    // True while the UI uses the mouse or keyboard; the game should ignore them then. The keyboard: see
    // keyboard_for_ui.
    bool wants_mouse() const;
    bool wants_keyboard() const;
    // A shown box's windows have the mouse or the keys (app/box_remote_input.h): the game ignores them as for the
    // display's own windows, while the UI is visible.
    void set_box_input(bool mouse, bool keyboard) {
        box_mouse_ = mouse;
        box_keyboard_ = keyboard;
    }
    // The window's key events (as ImGuiKey values, ImGui's SDL backend's mapping) and typed characters, offered first to
    // these as they come: one they take never reaches the display's ImGui (app/box_remote_input.h: a shown box's
    // field). None set: all are the display's.
    using KeyTaker = std::function<bool(int key, bool down)>;
    using TextTaker = std::function<bool(std::uint32_t character)>;
    void set_key_takers(KeyTaker key, TextTaker text) {
        take_key_ = std::move(key);
        take_text_ = std::move(text);
    }

    float scale() const { return scale_; }
    // What the fonts are built from now (a headless box builds the same: app/box_app.h BoxUi).
    UiFontSetup font_setup() const;
    // The UI font's face (/fontface, ui.font_face; ui/font_faces.h): its regular and bold files (empty: the
    // Arial-class font found), for every font from the next frame.
    void set_font_face(const std::filesystem::path& regular, const std::filesystem::path& bold);
    // The name plates' font (game/nameplate_style.h): its face's regular and bold files (empty: the UI font's), its
    // size in points at 100 % scale and whether it is bold, from the next frame (plate_font()).
    void set_plate_font(const std::filesystem::path& regular, const std::filesystem::path& bold, float size, bool bold_face);
    // Dear ImGui's settings file (window places, sizes, tables) from the next frame (detail::switch_ini_settings): the
    // character's while one is in the world, the shared one before (platform::imgui_ini).
    void set_ini_path(const std::filesystem::path& path);
    // The faces the chat tabs use besides the UI's (Hailstone: a font per tab), into the atlas from the next frame
    // (chat_face_font). A face whose file the rasteriser cannot read is left out.
    void set_chat_faces(std::vector<ChatFaceFiles> faces);
    // The minimum text size (game/accessibility.h min_text_size), in points at 100 % display scale; 0 none. From the
    // next frame: the fonts are built again no smaller, and ui/text_floor.h holds the rest.
    void set_min_text_size(float points);
    // The Font Size option (ui.font_size), a multiplier over the fonts' sizes (1 their own; the name plates' font keeps
    // its own size setting). From the next frame: the fonts are built again, and ui::text_scale() follows.
    void set_text_scale(float scale);

    // The gamepad (a client extension, docs/gamepad.md): on, ImGui's gamepad navigation runs on the window's pad (menu
    // mode: the SDL3 backend drives it); off, ImGui gets nothing from the pad. Applied at the next new_frame. The pad's
    // pointer (platform::Window::pad_pointer, cursor mode) reaches ImGui as the mouse's place and buttons.
    void set_pad_navigation(bool on) { pad_nav_ = on; }
    // A live foreground pointer replaces both the system cursor and ImGui's cached pad / fast pointer.
    void set_cursor_overlay(bool on) {
        if (cursor_overlay_ != on) window_changed_ = true;
        cursor_overlay_ = on;
    }
    // The interface locked (/safelock, game/option_commands.h): __ProcessMouseEvents gives the windows no mouse, so
    // from the next new_frame no button press or wheel (the mouse's or the pad pointer's) reaches ImGui; releases
    // still do, so nothing stays held.
    void set_mouse_locked(bool on) { mouse_locked_ = on; }
    // Gives ImGui's focus (and the navigation cursor) to the window of that name once it exists (a gamepad window
    // asking for the pad); a request no window answers within two seconds of frames is dropped.
    void request_window_focus(std::string name);
    bool window_focus_pending() const { return !focus_request_.empty(); }
    // The windows that asked for the pad (request_window_focus), newest last, while they are still drawn: whether one
    // is open, whether it has the focus, and giving it the focus back (after a mouse click took it elsewhere).
    bool pad_window_open();
    bool pad_window_focused() const;
    // The window the pad's focus is on or going to (a pending request_window_focus first), "" for none.
    std::string pad_focus_window() const;
    void refocus_pad_window();
    // Testing (app/input_script.h): the focused window, the active and nav items and what ImGui captures, in a line.
    std::string debug_state() const;

private:
    void init(const ImGuiLayerDesc& desc);
    void apply_pad_navigation();
    void feed_pad_pointer();
    platform::Window& window_;
    struct Vulkan;
    std::unique_ptr<Vulkan> vulkan_;
    render::Renderer* renderer_ = nullptr;
    std::unique_ptr<ImGuiRenderer> portable_;
    std::string ini_path_; // io.IniFilename points into it
    std::optional<std::string> pending_ini_; // set_ini_path's, switched to before the next frame
    float last_w_ = 0.0f, last_h_ = 0.0f; // the display size of the last frame not minimized
    bool backend_ready_ = false; // attach_device ran, release_device not since
    float scale_ = 1.0f;
    void build_fonts();
    float font_size_ = 15.0f;
    std::filesystem::path font_path_, face_, face_bold_;
    std::filesystem::path bundled_fonts_dir_;
    std::vector<ChatFaceFiles> chat_faces_;
    std::filesystem::path plate_face_, plate_face_bold_; // set_plate_font's
    float plate_size_ = 15.0f;
    bool plate_bold_ = false;
    float min_text_points_ = 0.0f;
    float text_scale_ = 1.0f;
    bool fonts_dirty_ = false;
    bool window_changed_ = false;
    bool frame_open_ = false;
    detail::ImGuiVisibility visibility_;
    int keyboard_request_ = -1; // the last frame's SetNextFrameWantCaptureKeyboard (-1: none), read before NewFrame
    bool box_mouse_ = false, box_keyboard_ = false; // set_box_input
    KeyTaker take_key_;
    TextTaker take_text_;
    bool offered_to_takers(const SDL_Event& ev); // true: taken, not the display's ImGui's
    bool pad_nav_ = false;
    bool mouse_locked_ = false;
    std::vector<std::string> pad_windows_; // request_window_focus's windows, newest last
    struct LiveOverlays;
    std::unique_ptr<LiveOverlays> live_overlays_;
    bool live_overlays_active_ = false;
    bool pad_nav_applied_ = false;
    void* nav_pad_ = nullptr;                  // the SDL_Gamepad ImGui's backend was given
    bool cursor_overlay_ = false;
    bool pointer_left_ = false, pointer_right_ = false; // the pad pointer's buttons as ImGui has them
    std::string focus_request_;
    int focus_frames_ = 0;
};

// Whether the keys are the UI's in the current ImGui frame: ImGuiIO::WantCaptureKeyboard, less an item the mouse
// holds. ImGui gives the keyboard to any active item, so a press on a button, a slider, a title bar or a window's
// background took it, and the game let go of the movement keys still held. As in the original, a click on a window
// leaves the keys the game's. An edit box being typed in, a modal dialog, an item made active from the keyboard or
// the pad, and a frame that asked for the keys (`requested` == 1: the last frame's SetNextFrameWantCaptureKeyboard,
// ui.CaptureKeyboard) keep them.
bool keyboard_for_ui(int requested);

// Between frames: whether one of the current ImGui context's windows drawn on the last frame is under (x, y) (as
// ImGui's own hover test finds it, its resize borders included). What the display's windows cover of a box's.
bool window_under(float x, float y);

// Called before ImGui::NewFrame: a Tab pressed while no item is active does not move ImGui's focus into a window's
// first field (the chat input), so it stays the game's. Tab still moves between fields while one is typed in.
void keep_tab_from_windows();

// The name plates' font as ImGuiLayer::set_plate_font set it (nullptr when the built-in font stands in: draw with
// ImGui's font at plate_font_size()), and its size in ImGui's pixels. plate_font_faux_bold: bold was asked for and
// the face has no bold file, so the plates strike each letter twice.
ImFont* plate_font();
float plate_font_size();
bool plate_font_faux_bold();

// The current ImGui context's keys as on Windows on every system: Ctrl is Ctrl in the windows, as in the game's own
// keys, the original client and the Ctrl-clicks the windows use (on items, loot, the spell gems). ImGui's macOS
// default would make Cmd the windows' Ctrl, with Mac-style text editing; a deliberate difference from a usual Mac
// program, so a Ctrl-click means the same in a window as in the game.
void configure_keys();

} // namespace hailstone::ui
