#include "ui/imgui_layer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <imgui.h>
#include <imgui_internal.h> // FindWindowByName and the focused window, for the gamepad's focus requests
#include <imgui_impl_sdl3.h>

// ImGui's SDL backend's own key mapping (defined in imgui_impl_sdl3.cpp, not declared in its header): the keys a
// taker is offered are the ImGuiKey values the backend would have queued.
ImGuiKey ImGui_ImplSDL3_KeyEventToImGuiKey(SDL_Keycode keycode, SDL_Scancode scancode);

#include "core/log.h"
#if defined(__EMSCRIPTEN__)
#include "platform/web/web_clipboard.h"
#endif
#include "platform/window.h"
#include "render/scene_services.h"
#include "render/vk_context.h"
#include "ui/imgui_renderer.h"
#include "ui/scene_services.h"
#include "ui/lua/lua_host.h"
#include "ui/text_floor.h"

namespace hailstone::ui {

namespace {

// EQ UI fonts 1..6 (the <Font> numbers in the stock XML): Arial at these pixel sizes,
// here the Arial-class font found below.
constexpr std::array<float, 7> kUiFontSizes = {0, 10, 12, 13, 14, 16, 20};
std::array<ImFont*, 7> g_ui_fonts{};
std::uint32_t g_ui_font_revision = 0;
// The font list a chat window's font indexes (/chatfontsize 0..10, CChatWindow::SetChatFont: CXWndManager +0x118):
// EQGraphicsDX9's font table @0x100b2100, Arial at these cell heights, fonts 5, 6 and 10 bold (weight 700; the
// others 100 or 0, drawn regular).
constexpr std::array<float, kChatFonts> kChatFontSizes = {10, 12, 14, 15, 16, 20, 24, 20, 24, 14, 40};
constexpr std::array<bool, kChatFonts> kChatFontBold = {false, false, false, false, false, true, true, false, false, false, true};
std::array<ImFont*, kChatFonts> g_chat_fonts{};
float g_ui_scale = 1.0f; // the display scale the fonts were built for
// The chat tabs' own faces (ImGuiLayer::set_chat_faces), by family in lower case: regular and bold (null: none).
std::map<std::string, std::pair<ImFont*, ImFont*>> g_chat_faces;

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    return out;
}

// The name plates' (ImGuiLayer::set_plate_font).
ImFont* g_plate_font = nullptr;
float g_plate_font_size = 15.0f;
bool g_plate_faux_bold = false;
// The minimum text size in ImGui's pixels (ImGuiLayer::set_min_text_size; ui/text_floor.h); 0 none.
float g_text_floor_px = 0.0f;
// The Font Size option's multiplier (ImGuiLayer::set_text_scale; ui/text_floor.h).
float g_text_scale = 1.0f;

// These are borrowed from the current ImGui atlas. A new context may be created after this one goes away.
void clear_font_handles() {
    g_ui_fonts.fill(nullptr);
    g_chat_fonts.fill(nullptr);
    g_chat_faces.clear();
    g_plate_font = nullptr;
}

// Metric-compatible Arial-class fonts first (plan section 2), then common sans fonts.
// These are plain file paths; a missing file is simply skipped.
constexpr std::array kFontCandidates = {
    "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/noto/NotoSans-Regular.ttf",
    "C:/Windows/Fonts/arial.ttf",
    "C:/Windows/Fonts/segoeui.ttf",
    "/System/Library/Fonts/Supplemental/Arial.ttf",
    "/Library/Fonts/Arial.ttf",
};

// Their bold faces, in the same order.
constexpr std::array kBoldFontCandidates = {
    "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
    "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/noto/NotoSans-Bold.ttf",
    "C:/Windows/Fonts/arialbd.ttf",
    "C:/Windows/Fonts/segoeuib.ttf",
    "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
    "/Library/Fonts/Arial Bold.ttf",
};

// A path as UTF-8, which ImGui's file functions take (they widen it on Windows). path::string() would be in the
// ANSI code page there, and throws for a name that page cannot show.
std::string utf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::filesystem::path find_font(const std::filesystem::path& wanted) {
    std::error_code ec;
    if (!wanted.empty()) {
        if (std::filesystem::is_regular_file(wanted, ec)) return wanted;
        log::warn("UI font {} not found", utf8(wanted));
    }
    for (const char* p : kFontCandidates)
        if (std::filesystem::is_regular_file(p, ec)) return p;
    return {};
}

// The bold face going with `regular` (one of kFontCandidates), if there is one.
std::filesystem::path find_bold_font(const std::filesystem::path& regular) {
    std::error_code ec;
    for (std::size_t i = 0; i < kFontCandidates.size(); ++i)
        if (regular == kFontCandidates[i] && std::filesystem::is_regular_file(kBoldFontCandidates[i], ec))
            return kBoldFontCandidates[i];
    return {};
}

} // namespace

ImFontConfig detail::ui_font_config() {
    // Since ImGui 1.92 glyphs are rasterised on demand, at the density the backend reports
    // (io.DisplayFramebufferScale), so there are no glyph ranges to give and no per-font density.
    return ImFontConfig();
}

void detail::switch_ini_settings(std::string& ini_path, const std::string& to) {
    if (to == ini_path) return;
    ImGuiIO& io = ImGui::GetIO();
    if (GImGui->SettingsLoaded) {
        if (!ini_path.empty()) ImGui::SaveIniSettingsToDisk(ini_path.c_str());
        io.WantSaveIniSettings = false;
        std::error_code ec;
        const std::filesystem::path file(std::u8string(to.begin(), to.end()));
        if (!to.empty() && std::filesystem::is_regular_file(file, ec)) {
            ImGui::ClearIniSettings();
            ImGui::LoadIniSettingsFromDisk(to.c_str());
        } else {
            ImGui::MarkIniSettingsDirty(); // (the places in memory, written to the new file at ImGui's next save)
        }
    }
    ini_path = to;
    io.IniFilename = ini_path.empty() ? nullptr : ini_path.c_str();
}

void detail::add_bundled_fonts(ImFontAtlas& atlas, const std::filesystem::path& dir, float scale) {
    if (dir.empty()) return;
    std::error_code ec;
    const std::filesystem::path roboto = dir / "Roboto-Regular.ttf";
    if (!std::filesystem::is_regular_file(roboto, ec)) return;
    const auto add = [&](const char* name, float size) {
        ImFontConfig cfg = ui_font_config();
        std::snprintf(cfg.Name, sizeof cfg.Name, "%s", name);
        const float px = std::round(size * scale);
        if (atlas.AddFontFromFileTTF(utf8(roboto).c_str(), px, &cfg)) merge_icons(atlas, dir, px);
    };
    add(kRobotoFontName, 16.0f);
    add(kRobotoLargeFontName, 22.0f);
}

bool detail::merge_icons(ImFontAtlas& atlas, const std::filesystem::path& dir, float font_px) {
    if (dir.empty() || atlas.Fonts.Size == 0) return false;
    std::error_code ec;
    bool merged = false;
    // FontAwesome 4.7's glyphs (ICON_MIN_FA .. ICON_MAX_FA), in the Private Use Area text does not use. MQ's faConfig:
    // at 14 px into its 16 px font, each icon at least that wide.
    const std::filesystem::path awesome = dir / "fontawesome-webfont.ttf";
    if (std::filesystem::is_regular_file(awesome, ec)) {
        static constexpr ImWchar kIconRanges[] = {0xf000, 0xf2e0, 0};
        ImFontConfig fa = ui_font_config();
        std::snprintf(fa.Name, sizeof fa.Name, "%s", "FontAwesome");
        fa.MergeMode = true;
        const float icon_size = std::round(font_px * 14.0f / 16.0f);
        fa.GlyphMinAdvanceX = icon_size;
        merged = atlas.AddFontFromFileTTF(utf8(awesome).c_str(), icon_size, &fa, kIconRanges) != nullptr;
    }
    // Material Icons (ICON_MIN_MD .. ICON_MAX_MD), also in the Private Use Area. MQ's mdConfig: at the font's size,
    // each at least that wide, 3 px lower in its 16 px font.
    const std::filesystem::path material = dir / "MaterialIcons-Regular.ttf";
    if (std::filesystem::is_regular_file(material, ec)) {
        static constexpr ImWchar kMaterialRanges[] = {0xe000, 0xeb4c, 0};
        ImFontConfig md = ui_font_config();
        std::snprintf(md.Name, sizeof md.Name, "%s", "MaterialDesignIcons");
        md.MergeMode = true;
        md.GlyphMinAdvanceX = std::round(font_px);
        md.GlyphOffset.y = std::round(font_px * 3.0f / 16.0f);
        atlas.AddFontFromFileTTF(utf8(material).c_str(), std::round(font_px), &md, kMaterialRanges);
    }
    return merged;
}

bool detail::build_ui_font_atlas(ImFontAtlas& atlas) {
    // The built-in font and some custom faces lack curly quotes. Let those faces draw straight quotes while
    // keeping the original characters in the chat line, clipboard and log.
    static constexpr std::pair<ImWchar, ImWchar> quote_fallbacks[] = {
        {0x2018, '\''}, {0x2019, '\''}, {0x201c, '"'}, {0x201d, '"'},
    };
    for (ImFont* font : atlas.Fonts) {
        // A face the rasteriser cannot parse has no glyph for anything; the atlas no longer reports that when it is
        // built (there is no build step), so ask the font itself.
        if (!font->IsGlyphInFont('A') && !font->IsGlyphInFont(' ')) return false;
        for (const auto& [curly, straight] : quote_fallbacks) {
            if (!font->IsGlyphInFont(curly) && font->IsGlyphInFont(straight)) font->AddRemapCodepoint(curly, straight);
        }
    }
    return true;
}

namespace {
void clear_ui_interaction() {
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g) return;
    ImGuiIO& io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    ImGui::ClearActiveID();
    ImGui::ClearDragDrop();
    // Drop keyboard focus without FocusWindow's popup-closing side effect: confirmations remain open.
    ImGui::SetNavWindow(nullptr);
    g->NavId = 0;
    g->NavFocusScopeId = 0;
    ImGui::NavMoveRequestCancel();
    ImGui::SetNavCursorVisible(false);
    g->MovingWindow = nullptr;
    g->NavActivateId = g->NavActivateDownId = g->NavActivatePressedId = g->NavNextActivateId = 0;
    g->NavNextActivateFlags = ImGuiActivateFlags_None;
    g->WantCaptureMouseNextFrame = g->WantCaptureKeyboardNextFrame = -1;
    g->WantTextInputNextFrame = 0;
    g->PlatformImeData.WantVisible = false;
    io.WantCaptureMouse = io.WantCaptureKeyboard = io.WantTextInput = false;
}
void clear_ui_draw_data() {
    if (ImGuiContext* g = ImGui::GetCurrentContext())
        for (ImGuiViewportP* viewport : g->Viewports) viewport->DrawDataP.Clear();
}
} // namespace

void detail::ImGuiVisibility::set_visible(bool visible) {
    if (visible_ == visible) return;
    visible_ = visible;
    clear_ui_interaction();
    clear_ui_draw_data();
    if (ImGui::GetCurrentContext()) ImGui::GetIO().SetAppAcceptingEvents(visible);
}

void detail::ImGuiVisibility::prepare_input() {
    if (visible_ || !ImGui::GetCurrentContext()) return;
    clear_ui_interaction();
    ImGui::GetIO().SetAppAcceptingEvents(false);
}

bool detail::ImGuiVisibility::finish_frame(bool render) {
    if (visible_ && render) {
        ImGui::Render();
        return true;
    }
    ImGui::EndFrame();
    clear_ui_draw_data();
    if (!visible_) clear_ui_interaction();
    return false;
}

bool detail::ImGuiVisibility::wants_mouse() const {
    return visible_ && ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse;
}
bool detail::ImGuiVisibility::wants_keyboard(int requested) const {
    return visible_ && ImGui::GetCurrentContext() && keyboard_for_ui(requested);
}

struct ImGuiLayer::LiveOverlays {
    ImDrawList world{ImGui::GetDrawListSharedData()};
    ImDrawList foreground{ImGui::GetDrawListSharedData()};
    ImDrawData data;
    ImVector<ImTextureData*> textures;

    void reset() {
        const auto& viewport = *ImGui::GetMainViewport();
        for (ImDrawList* list : {&world, &foreground}) {
            list->_ResetForNewFrame();
            list->_SetPixelDensity(viewport.FramebufferScale.x);
            list->PushTexture(ImGui::GetIO().Fonts->TexRef);
            list->PushClipRect(viewport.Pos, {viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y});
        }
    }

    // `list` alone as draw data, in `out`; false when it has nothing to draw.
    bool fill(ImDrawData& out, ImDrawList& list) {
        if (list.VtxBuffer.empty()) return false;
        const auto& viewport = *ImGui::GetMainViewport();
        out.Clear();
        out.Valid = true;
        out.DisplayPos = viewport.Pos;
        out.DisplaySize = viewport.Size;
        out.FramebufferScale = viewport.FramebufferScale;
        // A frame that kept the HUD can draw overlays before EndFrame publishes the backend's texture list.
        // Use the live atlas list so the backend sees both newly grown pages and pages removed by NewFrame, and the
        // registered user textures (a headless box's fonts, app/box_remote_draw.h), which the draw guard
        // (ui/imgui_draw_texture.h) draws only when they are in the list.
        textures = ImGui::GetIO().Fonts->TexList;
        for (ImTextureData* t : ImGui::GetCurrentContext()->UserTextures) textures.push_back(t);
        out.Textures = &textures;
        out.AddDrawList(&list);
        return true;
    }

    void draw(SceneImGui& backend, ImDrawList& list, const render::FrameInfo& frame) {
        if (fill(data, list)) backend.draw(data, frame);
    }

    ImDrawData foreground_data; // the module's: the world's list in `data`, the foreground's here (one upload)
};

// Each at the UI font's size (a chat tab pushes it at its chat font's). A file the rasteriser cannot parse has no
// glyph for anything: taken out again, so one bad face never costs the whole UI its fonts (build_ui_font_atlas).
static void add_chat_faces(const UiFontSetup& setup) {
    ImGuiIO& io = ImGui::GetIO();
    const ImFontConfig cfg = detail::ui_font_config();
    const float size = std::round(setup.font_size * setup.scale * setup.text_scale);
    auto add = [&](const std::filesystem::path& file, const std::string& name) -> ImFont* {
        std::error_code ec;
        if (file.empty() || !std::filesystem::is_regular_file(file, ec)) return nullptr;
        ImFontConfig c = cfg;
        std::snprintf(c.Name, sizeof c.Name, "%s", name.c_str());
        ImFont* font = io.Fonts->AddFontFromFileTTF(utf8(file).c_str(), size, &c);
        if (font && !font->IsGlyphInFont('A') && !font->IsGlyphInFont(' ')) {
            log::warn("chat font {} could not be read; that tab draws in the UI font", utf8(file));
            io.Fonts->RemoveFont(font);
            return nullptr;
        }
        return font;
    };
    for (const ChatFaceFiles& face : setup.chat_faces) {
        ImFont* regular = add(face.regular, "Chat: " + face.family);
        if (!regular) continue;
        g_chat_faces[lower_ascii(face.family)] = {regular, add(face.bold, "Chat: " + face.family + " Bold")};
    }
}

void build_ui_fonts(const UiFontSetup& setup) {
    const float scale = setup.scale;
    g_ui_scale = scale;
    ++g_ui_font_revision;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    // The next frame takes its base size from the new atlas's first font, as the first frame did: ImGui keeps the size
    // it read then, so a font built at another size (the minimum text size, the Font Size option) would otherwise not
    // show. Cleared once the fonts are in: after a frame, adding one writes the old size back.
    struct ResetFontSizeBase {
        ~ResetFontSizeBase() { ImGui::GetStyle().FontSizeBase = 0.0f; }
    } const reset_base;
    clear_font_handles();
    g_text_floor_px = std::round(setup.min_text_points * scale);
    set_text_floor_px(g_text_floor_px);
    set_ui_text_scale(setup.text_scale);
    // Every font but the name plates' (their own size setting) is built at the Font Size option's multiple.
    const float text_px = scale * setup.text_scale;
    g_plate_font_size = floor_text_px(std::round(setup.plate_size * scale), g_text_floor_px);
    g_plate_faux_bold = false;
    const ImFontConfig cfg = detail::ui_font_config();
    float size = floor_text_px(std::round(setup.font_size * text_px), g_text_floor_px);
    // The face set (set_font_face) when its file is there, else the Arial-class font found.
    std::filesystem::path font, bold;
    try {
        std::error_code ec;
        font = !setup.face.empty() && std::filesystem::is_regular_file(setup.face, ec) ? setup.face
                                                                                    : find_font(setup.font_path);
        bold = font == setup.face ? setup.face_bold : find_bold_font(font);
        if (bold.empty() || !std::filesystem::is_regular_file(bold, ec)) bold = font;
    } catch (const std::exception& e) {
        // A saved face that cannot be used must not stop every start: the built-in font stands in.
        log::warn("UI font: {}; using the built-in font", e.what());
        font.clear();
        bold.clear();
    }
    auto use_default = [&] {
        io.Fonts->Clear();
        clear_font_handles();
        g_plate_faux_bold = setup.plate_bold;
        ImFontConfig def = cfg;
        def.SizePixels = floor_text_px(std::round(13.0f * text_px), g_text_floor_px);
        io.Fonts->AddFontDefault(&def);
        detail::merge_icons(*io.Fonts, setup.bundled_fonts_dir, def.SizePixels); // (see below)
        detail::add_bundled_fonts(*io.Fonts, setup.bundled_fonts_dir, text_px);
        add_chat_faces(setup);
        detail::build_ui_font_atlas(*io.Fonts);
        log::debug("UI font: built-in, scale {:.2f}", scale);
    };
    ImFont* loaded = nullptr;
    if (!font.empty()) loaded = io.Fonts->AddFontFromFileTTF(utf8(font).c_str(), size, &cfg);
    if (!loaded) {
        use_default();
        return;
    }
    // FontAwesome's icons in the UI's own face too, as MacroQuest has them in its default font: MQ's scripts and
    // plugins draw icons.FA_* (ImGui's "?" without) in whatever font their windows have, the default one.
    detail::merge_icons(*io.Fonts, setup.bundled_fonts_dir, size);
    log::debug("UI font: {} at {:.0f} px, scale {:.2f}", utf8(font), size, scale);

    {
        for (std::size_t i = 1; i < kUiFontSizes.size(); ++i) {
            g_ui_fonts[i] = io.Fonts->AddFontFromFileTTF(utf8(font).c_str(), std::round(kUiFontSizes[i] * text_px),
                                                         &cfg);
            if (g_ui_fonts[i])
                detail::merge_icons(*io.Fonts, setup.bundled_fonts_dir, std::round(kUiFontSizes[i] * text_px));
        }
        for (std::size_t i = 0; i < kChatFonts; ++i) {
            const std::filesystem::path& file = kChatFontBold[i] ? bold : font;
            g_chat_fonts[i] = io.Fonts->AddFontFromFileTTF(utf8(file).c_str(),
                                                           std::round(kChatFontSizes[i] * text_px), &cfg);
        }
        // The name plates': their own face when its file is there, else the UI's; its bold file when bold is asked
        // for, else the regular one struck twice (plate_font_faux_bold).
        std::error_code ec;
        const bool own = !setup.plate_face.empty() && std::filesystem::is_regular_file(setup.plate_face, ec);
        const std::filesystem::path& regular = own ? setup.plate_face : font;
        std::filesystem::path plate_bold = own ? setup.plate_face_bold
                                               : (bold == font ? std::filesystem::path() : bold);
        if (!plate_bold.empty() && !std::filesystem::is_regular_file(plate_bold, ec)) plate_bold.clear();
        const std::filesystem::path& file = setup.plate_bold && !plate_bold.empty() ? plate_bold : regular;
        g_plate_faux_bold = setup.plate_bold && plate_bold.empty();
        g_plate_font = io.Fonts->AddFontFromFileTTF(utf8(file).c_str(), g_plate_font_size, &cfg);
    }
    detail::add_bundled_fonts(*io.Fonts, setup.bundled_fonts_dir, text_px);
    add_chat_faces(setup);
    // A file that reads but is not a font the rasteriser can parse fails here, not when the texture is made.
    if (!detail::build_ui_font_atlas(*io.Fonts)) {
        log::warn("UI font {} could not be built; using the built-in font", utf8(font));
        use_default();
    }
}

void configure_ui_context(float scale) {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.FrameRounding = 3.0f;
    style.ScaleAllSizes(scale);
    // Script windows (ui/lua) rely on ImGui's error recovery to close what a failed script left open.
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigErrorRecovery = true;
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableTooltip = true;
    configure_keys();
}

void clear_ui_fonts() {
    clear_font_handles();
    ++g_ui_font_revision;
}

struct ImGuiLayer::Vulkan {
    render::VkContext& vk;
    std::unique_ptr<SceneImGui> backend = vk.services().ui().imgui();
};

ImGuiLayer::ImGuiLayer(platform::Window& window, render::VkContext& vk, const ImGuiLayerDesc& desc)
    : window_(window), vulkan_(std::make_unique<Vulkan>(Vulkan{vk})) {
    init(desc);
}

ImGuiLayer::ImGuiLayer(platform::Window& window, render::Renderer& renderer, const ImGuiLayerDesc& desc)
    : window_(window), renderer_(&renderer) {
    init(desc);
}

void ImGuiLayer::init(const ImGuiLayerDesc& desc) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    // The client's own windows keep their places (ImGui saves them every few seconds and at the end).
    ini_path_ = utf8(desc.ini_path);
    bundled_fonts_dir_ = desc.bundled_fonts_dir;
    io.IniFilename = ini_path_.empty() ? nullptr : ini_path_.c_str();
    // No keyboard navigation: as in the original, the keyboard stays the game's after a click on a window (with it
    // on, a focused window took every key, and Space / Enter pressed its last clicked button). Only an edit box
    // being typed in or a modal dialog keeps the keys, not a widget the mouse holds (keyboard_for_ui); Tab still
    // moves between fields.

    scale_ = desc.scale_override > 0.0f ? desc.scale_override : window_.content_scale();
    g_ui_scale = scale_;
    configure_ui_context(scale_);

    font_size_ = desc.font_size;
    font_path_ = desc.font_path;
    build_fonts();

    const bool sdl = vulkan_ ? ImGui_ImplSDL3_InitForVulkan(window_.sdl_window())
                             : ImGui_ImplSDL3_InitForOther(window_.sdl_window());
    if (!sdl) throw std::runtime_error("ImGui SDL3 initialisation failed");
#if defined(__EMSCRIPTEN__)
    platform::start_web_clipboard();
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
        platform::set_web_clipboard(text);
    };
    ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext*) {
        static std::string text; // ImGui reads it before the next call
        text = platform::web_clipboard();
        return text.c_str();
    };
#endif
    window_.set_event_listener([this](const SDL_Event& ev) {
        if (!offered_to_takers(ev)) ImGui_ImplSDL3_ProcessEvent(&ev);
        switch (ev.type) {
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            // The backend publishes the invalid mouse position only on its next NewFrame.
            if (cursor_overlay_) window_changed_ = true;
            break;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        case SDL_EVENT_WINDOW_RESTORED:
            window_changed_ = true;
            break;
        default:
            break;
        }
    });
    // The gamepad is the window's (platform::Window opens it): the backend gets it only in menu mode
    // (apply_pad_navigation), never opening pads itself.
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);

    attach_device();
}

bool ImGuiLayer::offered_to_takers(const SDL_Event& ev) {
    if ((ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP) && take_key_) {
        const ImGuiKey key = ImGui_ImplSDL3_KeyEventToImGuiKey(ev.key.key, ev.key.scancode);
        return key != ImGuiKey_None && take_key_(static_cast<int>(key), ev.type == SDL_EVENT_KEY_DOWN);
    }
    if (ev.type == SDL_EVENT_TEXT_INPUT && take_text_ && ev.text.text) {
        // One event's characters go together: the taker's answer for the first is every one's.
        bool taken = false;
        for (const char* at = ev.text.text; *at;) {
            unsigned int c = 0;
            const int n = ImTextCharFromUtf8(&c, at, nullptr);
            if (n <= 0) break;
            at += n;
            if (c == 0) continue;
            if (at - n == ev.text.text) taken = take_text_(c);
            else if (taken) (void)take_text_(c);
        }
        return taken;
    }
    return false;
}

void ImGuiLayer::attach_device() {
    if (backend_ready_) return;
    if (renderer_) {
        portable_ = std::make_unique<ImGuiRenderer>(*renderer_);
        backend_ready_ = true;
        return;
    }
    vulkan_->backend->attach(vulkan_->vk);
    backend_ready_ = true;
}

void ImGuiLayer::release_device() {
    if (!backend_ready_) return;
    if (portable_) {
        portable_.reset();
        backend_ready_ = false;
        return;
    }
    vulkan_->backend->release(vulkan_->vk);
    backend_ready_ = false;
}

ImGuiLayer::~ImGuiLayer() {
    window_.set_event_listener({});
    release_device();
    ImGui_ImplSDL3_Shutdown();
    live_overlays_.reset();
    clear_ui_fonts();
    ImGui::DestroyContext();
}

void ImGuiLayer::build_fonts() { build_ui_fonts(font_setup()); }

UiFontSetup ImGuiLayer::font_setup() const {
    UiFontSetup setup;
    setup.font_size = font_size_;
    setup.scale = scale_;
    setup.font_path = font_path_;
    setup.face = face_;
    setup.face_bold = face_bold_;
    setup.bundled_fonts_dir = bundled_fonts_dir_;
    setup.chat_faces = chat_faces_;
    setup.plate_face = plate_face_;
    setup.plate_face_bold = plate_face_bold_;
    setup.plate_size = plate_size_;
    setup.plate_bold = plate_bold_;
    setup.min_text_points = min_text_points_;
    setup.text_scale = text_scale_;
    return setup;
}

void ImGuiLayer::set_font_face(const std::filesystem::path& regular, const std::filesystem::path& bold) {
    if (regular == face_ && bold == face_bold_) return;
    face_ = regular;
    face_bold_ = bold;
    fonts_dirty_ = true;
}

void ImGuiLayer::set_chat_faces(std::vector<ChatFaceFiles> faces) {
    if (faces == chat_faces_) return;
    chat_faces_ = std::move(faces);
    fonts_dirty_ = true;
}

void ImGuiLayer::set_plate_font(const std::filesystem::path& regular, const std::filesystem::path& bold, float size,
                                bool bold_face) {
    if (regular == plate_face_ && bold == plate_face_bold_ && size == plate_size_ && bold_face == plate_bold_) return;
    plate_face_ = regular;
    plate_face_bold_ = bold;
    plate_size_ = size;
    plate_bold_ = bold_face;
    fonts_dirty_ = true;
}

void ImGuiLayer::set_ini_path(const std::filesystem::path& path) { pending_ini_ = utf8(path); }

void ImGuiLayer::set_min_text_size(float points) {
    points = std::max(points, 0.0f);
    if (points == min_text_points_) return;
    min_text_points_ = points;
    set_text_floor_px(std::round(min_text_points_ * scale_));
    fonts_dirty_ = true; // the UI and name plate fonts are built no smaller
}

void ImGuiLayer::set_text_scale(float scale) {
    if (!(scale > 0.0f)) scale = 1.0f;
    if (scale == text_scale_) return;
    text_scale_ = scale;
    set_ui_text_scale(scale);
    fonts_dirty_ = true; // every font but the name plates' is built again at it
}

namespace {

// A window drawn on the last frame under `pos`, between frames. ImGui's own FindHoveredWindowEx tests WasActive,
// which outside a frame is the frame before the last: a window first drawn on the last repaint would not count, and
// one closed on it still would. Active is the last frame's; the hit test is FindHoveredWindowEx's.
bool window_at(const ImGuiContext& g, const ImVec2& pos) {
    const ImVec2 padding_regular = g.Style.TouchExtraPadding;
    const ImVec2 padding_for_resize =
        ImMax(g.Style.TouchExtraPadding, ImVec2(g.Style.WindowBorderHoverPadding, g.Style.WindowBorderHoverPadding));
    for (const ImGuiWindow* window : g.Windows) {
        if (!window->Active || window->Hidden || (window->Flags & ImGuiWindowFlags_NoMouseInputs)) continue;
        const ImVec2 pad = (window->Flags & (ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize))
                               ? padding_regular
                               : padding_for_resize;
        if (!window->OuterRectClipped.ContainsWithPad(pos, pad)) continue;
        if (window->HitTestHoleSize.x != 0) {
            const ImVec2 hole_pos(window->Pos.x + static_cast<float>(window->HitTestHoleOffset.x),
                                  window->Pos.y + static_cast<float>(window->HitTestHoleOffset.y));
            const ImVec2 hole_size(static_cast<float>(window->HitTestHoleSize.x),
                                   static_cast<float>(window->HitTestHoleSize.y));
            if (ImRect(hole_pos, ImVec2(hole_pos.x + hole_size.x, hole_pos.y + hole_size.y)).Contains(pos)) continue;
        }
        return true;
    }
    return false;
}

} // namespace

bool window_under(float x, float y) { return ImGui::GetCurrentContext() && window_at(*GImGui, ImVec2(x, y)); }

detail::InputRefresh detail::queued_input_refresh(bool mouse_look, InputReads* reads) {
    const ImGuiContext& g = *GImGui;
    InputRefresh refresh = InputRefresh::None;
    InputReads reached;
    ImVec2 mouse = g.IO.MousePos; // where each button event happens
    for (const ImGuiInputEvent& event : g.InputEventsQueue) {
        if (event.Type == ImGuiInputEventType_MousePos) {
            mouse = ImVec2(event.MousePos.PosX, event.MousePos.PosY);
            if (mouse_look) continue;
            // (including leaving a hovered window: the window left draws again, can_replay)
            if (g.IO.WantCaptureMouse || window_at(g, ImVec2(event.MousePos.PosX, event.MousePos.PosY)))
                refresh = std::max(refresh, InputRefresh::Quiet);
        } else if (event.Type == ImGuiInputEventType_Text && g.IO.WantTextInput) {
            refresh = std::max(refresh, InputRefresh::Quiet); // (the field's window holds the active item)
        } else if (event.Type == ImGuiInputEventType_Key) {
            // A modifier changes what other windows show (a hot bar's page, Alt's move handles); in a field Enter,
            // Escape and Tab end the typing (ui.GetIO().typing) or move the focus, and another key goes to the field.
            // A key the game takes reaches the windows that read keys, and a command it runs bumps the Ui revision.
            const ImGuiKey key = event.Key.Key;
            if ((key & ImGuiMod_Mask_) || (key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper))
                return InputRefresh::Full;
            if (!g.IO.WantTextInput) {
                refresh = std::max(refresh, InputRefresh::Keys);
                reached.keys = true;
                continue;
            }
            if (key == ImGuiKey_Enter || key == ImGuiKey_KeypadEnter || key == ImGuiKey_Escape || key == ImGuiKey_Tab)
                return InputRefresh::Full;
            refresh = std::max(refresh, InputRefresh::Quiet);
        } else if (event.Type == ImGuiInputEventType_MouseButton &&
                   (event.MouseButton.Button == ImGuiMouseButton_Left ||
                    event.MouseButton.Button == ImGuiMouseButton_Right) &&
                   g.OpenPopupStack.Size == 0 && !g.ActiveId && !window_at(g, mouse)) {
            // Over the world (turning the camera, a click on a spawn): ImGui only drops the focus, and the windows
            // that read this button see it (a click elsewhere closing a menu); what the click does in the world comes
            // through the revisions (a target, a packet sent).
            refresh = std::max(refresh, InputRefresh::Keys);
            (event.MouseButton.Button == ImGuiMouseButton_Left ? reached.left : reached.right) = true;
        } else {
            return InputRefresh::Full;
        }
    }
    if (reads) *reads = reached;
    return refresh;
}

bool detail::queued_input_needs_refresh(bool mouse_look) { return queued_input_refresh(mouse_look) != InputRefresh::None; }

detail::InputRefresh ImGuiLayer::input_refresh(bool mouse_look, detail::InputReads* reads) const {
    using detail::InputRefresh;
    const ImGuiContext& g = *GImGui;
    if (pending_ini_ || fonts_dirty_ || window_changed_ || !focus_request_.empty() || pad_nav_ != pad_nav_applied_ ||
        ImGui::GetTopMostPopupModal())
        return InputRefresh::Full;
    if (pad_nav_ && std::ranges::any_of(window_.input().pad.axes, [](float value) { return value != 0.0f; }))
        return InputRefresh::Full;
    const auto& pad = window_.pad_pointer();
    const auto& fast = window_.fast_pointer();
    const ImVec2 pointer = pad.active ? ImVec2(pad.x, pad.y) : ImVec2(fast.x, fast.y);
    if (g.IO.MouseDrawCursor != (!cursor_overlay_ && (pad.active || fast.active)) ||
        ((pad.active || fast.active) && (pointer.x != g.IO.MousePos.x || pointer.y != g.IO.MousePos.y)) ||
        (pad.active && (pad.wheel != 0.0f || pad.left != pointer_left_ || pad.right != pointer_right_)))
        return InputRefresh::Full;
    const InputRefresh queued = detail::queued_input_refresh(mouse_look, reads);
    // A held item (a drag, a slider) repaints every frame: only its window changes. An idle text field: its caret, on
    // the routine refreshes (detail::idle_input_refresh).
    if (queued == InputRefresh::None) return detail::idle_input_refresh(g.ActiveId != 0, text_field_active());
    return queued;
}

bool ImGuiLayer::text_field_active() const {
    const ImGuiContext& g = *GImGui;
    // (An active text field holds the active item too: InputText keeps ActiveId while it has the keyboard.)
    return g.IO.WantTextInput && (!g.ActiveId || g.InputTextState.ID == g.ActiveId);
}

void ImGuiLayer::new_frame() {
    if (frame_open_) end_frame_without_render();
    window_changed_ = false;
    if (pending_ini_) {
        detail::switch_ini_settings(ini_path_, *pending_ini_);
        pending_ini_.reset();
    }
    if (fonts_dirty_) {
        // The UI font changed (/fontface): the atlas built again, its texture made again by the backend's NewFrame.
        fonts_dirty_ = false;
        if (vulkan_) vulkan_->vk.wait_idle();
        build_fonts();
    }
    if (vulkan_) vulkan_->backend->new_frame(vulkan_->vk);
    apply_pad_navigation();
    // SDL decides whether to hide its pointer here. feed_pad_pointer then tells ImGui whether to draw one.
    if (cursor_overlay_) ImGui::GetIO().MouseDrawCursor = true;
    ImGui_ImplSDL3_NewFrame();
    feed_pad_pointer();
    if (mouse_locked_) {
        // set_mouse_locked: this frame's presses and wheel turns are dropped before ImGui sees them.
        ImVector<ImGuiInputEvent>& q = GImGui->InputEventsQueue;
        for (int i = 0; i < q.Size;) {
            const ImGuiInputEvent& e = q[i];
            if ((e.Type == ImGuiInputEventType_MouseButton && e.MouseButton.Down) || e.Type == ImGuiInputEventType_MouseWheel)
                q.erase(q.Data + i);
            else
                ++i;
        }
    }
    visibility_.prepare_input();
    // Minimized (or not sized yet) the display is 0 x 0: ImGui would pull every window onto that empty screen, and
    // the UI ini would keep those places. The last real size stands in until the window is back.
    ImGuiIO& io = ImGui::GetIO();
    if (window_.minimized() || io.DisplaySize.x < 64.0f || io.DisplaySize.y < 64.0f) {
        if (last_w_ > 0.0f) io.DisplaySize = ImVec2(last_w_, last_h_);
    } else {
        last_w_ = io.DisplaySize.x;
        last_h_ = io.DisplaySize.y;
    }
    keyboard_request_ = GImGui->WantCaptureKeyboardNextFrame; // (NewFrame applies it to io, then clears it)
    keep_tab_from_windows();
    ImGui::NewFrame();
    visibility_.prepare_input();
    frame_open_ = true;
    // The pad's X (ImGui's "menu" key) is the windows' own shortcut (use, take, none, ...; the Lua windows read it from
    // hs.gamepad). Held, ImGui would start its window switcher (a list of every window, the focus moved on release)
    // and, tapped, toggle the menu layer. Locked to an owner (from the frame it goes down until it is let go), ImGui's
    // navigation does not see it; the on-screen keyboard asks for it with that owner.
    ImGui::SetKeyOwner(ImGuiKey_GamepadFaceLeft, ImHashStr("##PadX"), ImGuiInputFlags_LockUntilRelease);
    if (!focus_request_.empty()) {
        if (ImGui::FindWindowByName(focus_request_.c_str())) {
            ImGui::SetWindowFocus(focus_request_.c_str());
            ImGui::SetNavCursorVisible(true);
            focus_request_.clear();
        } else if (++focus_frames_ > 120) {
            log::debug("gamepad: no window '{}' took the focus", focus_request_);
            focus_request_.clear();
        }
    }
}

void ImGuiLayer::apply_pad_navigation() {
    ImGuiIO& io = ImGui::GetIO();
    // Called before the backend's frame: a pad the window closed (unplugged) is taken back from it first.
    SDL_Gamepad* pad = pad_nav_ ? window_.sdl_gamepad() : nullptr;
    if (pad != nav_pad_) {
        ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, pad ? &pad : nullptr, pad ? 1 : 0);
        nav_pad_ = pad;
    }
    if (pad_nav_ == pad_nav_applied_) return;
    pad_nav_applied_ = pad_nav_;
    if (pad_nav_) {
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        return;
    }
    // Off: the backend stops updating the pad's keys, so whatever was held is let go here.
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    for (int k = ImGuiKey_GamepadStart; k <= ImGuiKey_GamepadRStickDown; ++k)
        io.AddKeyAnalogEvent(static_cast<ImGuiKey>(k), false, 0.0f);
}

void ImGuiLayer::feed_pad_pointer() {
    ImGuiIO& io = ImGui::GetIO();
    const platform::Window::PadPointer& p = window_.pad_pointer();
    const platform::Window::FastPointer& fast = window_.fast_pointer();
    // ImGui draws the pointer itself (the backend hides the system's), so it shows where the pad put it, or the
    // window's own cursor (Window::set_pointer_speed) is.
    io.MouseDrawCursor = !cursor_overlay_ && (p.active || fast.active);
    if (fast.active && !p.active) {
        io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
        io.AddMousePosEvent(fast.x, fast.y);
    }
    if (p.active) {
        // After the backend's frame: its own place for the mouse (the system's) comes first and this one wins.
        io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
        io.AddMousePosEvent(p.x, p.y);
        if (p.wheel != 0.0f) io.AddMouseWheelEvent(0.0f, p.wheel);
    }
    const bool left = p.active && p.left, right = p.active && p.right;
    if (left != pointer_left_) io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
    if (right != pointer_right_) io.AddMouseButtonEvent(ImGuiMouseButton_Right, right);
    pointer_left_ = left;
    pointer_right_ = right;
}

void ImGuiLayer::request_window_focus(std::string name) {
    if (!visible()) return;
    std::erase(pad_windows_, name);
    pad_windows_.push_back(name);
    focus_request_ = std::move(name);
    focus_frames_ = 0;
}

bool ImGuiLayer::pad_window_open() {
    if (!visible()) return false;
    // Between frames: a window drawn in the last frame is Active (its Begin ran) until the next NewFrame.
    const std::string top = pad_windows_.empty() ? std::string() : pad_windows_.back();
    std::erase_if(pad_windows_, [](const std::string& name) {
        const ImGuiWindow* w = ImGui::FindWindowByName(name.c_str());
        return !w || !(w->Active || w->WasActive);
    });
    // The window on top closed (a Tip over the merchant): the pad window under it takes the focus at once, so the
    // pad's next button goes to it rather than only giving it the focus back.
    if (!pad_windows_.empty() && pad_windows_.back() != top && focus_request_.empty())
        request_window_focus(pad_windows_.back());
    return !pad_windows_.empty();
}

bool detail::pad_window_has_focus(const char* name) {
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g || !g->NavWindow) return false;
    ImGuiWindow* tracked = ImGui::FindWindowByName(name);
    return tracked && ImGui::IsWindowChildOf(g->NavWindow, tracked, true);
}

bool ImGuiLayer::pad_window_focused() const {
    return visible() && !pad_windows_.empty() && detail::pad_window_has_focus(pad_windows_.back().c_str());
}

std::string ImGuiLayer::pad_focus_window() const {
    if (!visible()) return {};
    if (!focus_request_.empty()) return focus_request_;
    const ImGuiContext* g = ImGui::GetCurrentContext();
    return g && g->NavWindow ? std::string(g->NavWindow->RootWindow->Name) : std::string();
}

void ImGuiLayer::refocus_pad_window() {
    if (!visible()) return;
    if (!pad_windows_.empty() && focus_request_.empty()) request_window_focus(pad_windows_.back());
}

std::string ImGuiLayer::debug_state() const {
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g) return "no context";
    const ImGuiIO& io = ImGui::GetIO();
    char buf[768];
    std::snprintf(buf, sizeof buf,
                  "nav window '%s', nav id %08x, active id %08x, nav cursor %d, nav active %d, nav visible %d, "
                  "pad nav %d, has gamepad %d, wants mouse %d, wants keyboard %d, text input %d, dpad down %d (owner "
                  "%08x), nav move dir %d, nav init %d, nav layer %d, items in nav window %d",
                  g->NavWindow ? g->NavWindow->Name : "", g->NavId, g->ActiveId, g->NavCursorVisible ? 1 : 0,
                  io.NavActive ? 1 : 0, io.NavVisible ? 1 : 0,
                  (io.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) ? 1 : 0,
                  (io.BackendFlags & ImGuiBackendFlags_HasGamepad) ? 1 : 0, io.WantCaptureMouse ? 1 : 0,
                  io.WantCaptureKeyboard ? 1 : 0, io.WantTextInput ? 1 : 0, ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown) ? 1 : 0,
                  ImGui::GetKeyOwner(ImGuiKey_GamepadDpadDown), static_cast<int>(g->NavMoveDir),
                  g->NavInitRequest ? 1 : 0, static_cast<int>(g->NavLayer),
                  g->NavWindow ? g->NavWindow->DC.NavLayersActiveMask : -1);
    std::string out = buf;
    out += "; pad windows";
    for (const auto& w : pad_windows_) out += " '" + w + "'";
    return out;
}

void ImGuiLayer::start_live_overlays(bool cached) {
    live_overlays_active_ = cached && (vulkan_ != nullptr || portable_ != nullptr);
    if (!live_overlays_active_) return;
    if (!live_overlays_) live_overlays_ = std::make_unique<LiveOverlays>();
    live_overlays_->reset();
}

ImDrawList* ImGuiLayer::world_draw_list() {
    return live_overlays_active_ ? &live_overlays_->world : ImGui::GetBackgroundDrawList();
}

ImDrawList* ImGuiLayer::foreground_draw_list() {
    return live_overlays_active_ ? &live_overlays_->foreground : ImGui::GetForegroundDrawList();
}

void ImGuiLayer::render(const render::FrameInfo& frame, bool cached) {
    if (!vulkan_) throw std::logic_error("Vulkan frame on a portable ImGui layer");
    auto& vk = vulkan_->vk;
    if (vk.device_lost()) {
        end_frame_without_render();
        return;
    }
    vk.begin_overlay(frame);
    const bool draw = frame_open_ && visibility_.finish_frame(true);
    frame_open_ = false;
    ImDrawData* data = draw ? ImGui::GetDrawData() : nullptr;
    if (!cached) {
        if (data) vulkan_->backend->draw(*data, frame);
        return;
    }

    if (data && vk.begin_hud_cache(frame)) {
        const bool captured = vulkan_->backend->draw(*data, frame);
        vk.end_hud_cache(frame);
        if (!captured) {
            vk.invalidate_hud_cache(); // the next frame must repaint the HUD instead of reusing the empty capture
            return;
        }
        data = nullptr;
    }
    live_overlays_->draw(*vulkan_->backend, live_overlays_->world, frame);
    if (data) vulkan_->backend->draw(*data, frame); // allocation failure falls back to direct drawing
    else if (vk.hud_cache_valid()) vk.composite_hud_cache(frame);
    live_overlays_->draw(*vulkan_->backend, live_overlays_->foreground, frame);
}

render::rhi::Hud ImGuiLayer::render(std::vector<render::rhi::Draw>& draws, bool cached) {
    if (!portable_) throw std::logic_error("Portable ImGui renderer is not attached");
    const bool draw = frame_open_ && visibility_.finish_frame(true);
    frame_open_ = false;
    ImDrawData* data = draw ? ImGui::GetDrawData() : nullptr;
    if (!cached || !live_overlays_active_) {
        if (data) portable_->append(*data, draws);
        return {};
    }
    // As the Vulkan path draws a kept HUD (render(frame, cached)): the world's live overlays, the HUD when it is
    // painted (the module keeps it, rhi::Hud), the live foreground; one upload.
    auto& live = *live_overlays_;
    const ImDrawData* parts[] = {live.fill(live.data, live.world) ? &live.data : nullptr, data,
                                 live.fill(live.foreground_data, live.foreground) ? &live.foreground_data : nullptr};
    std::size_t ends[3]{};
    portable_->append(parts, draws, ends);
    render::rhi::Hud hud;
    hud.mode = data ? render::rhi::kHudRepaint : render::rhi::kHudReuse;
    hud.first = static_cast<std::uint32_t>(ends[0]);
    hud.count = data ? static_cast<std::uint32_t>(ends[1] - ends[0]) : 0u;
    return hud;
}

void ImGuiLayer::end_frame_without_render() {
    if (!frame_open_) return;
    (void)visibility_.finish_frame(false);
    frame_open_ = false;
}

void ImGuiLayer::set_visible(bool visible) {
    const bool changed = visible != visibility_.visible();
    visibility_.set_visible(visible);
    if (changed) {
        keyboard_request_ = -1;
        focus_request_.clear();
        focus_frames_ = 0;
        pad_windows_.clear();
    }
}
bool ImGuiLayer::wants_mouse() const { return visibility_.wants_mouse() || (visible() && box_mouse_); }
bool ImGuiLayer::wants_keyboard() const {
    return visibility_.wants_keyboard(keyboard_request_) || (visible() && box_keyboard_);
}

void configure_keys() { ImGui::GetIO().ConfigMacOSXBehaviors = false; }

void keep_tab_from_windows() {
    // ImGui's tabbing is always on (NavUpdateCreateTabbingRequest, whatever ImGuiConfigFlags_NavEnableKeyboard says)
    // and, with no item active, a Tab focuses the first field of the focused window: the chat's input took the keys
    // from a Tab meant for the game. Owned for the frame, the press is not ImGui's navigation's (it tests for no
    // owner), while ImGui::IsKeyPressed (any owner: a browser page's keys) still sees it. A field being typed in
    // leaves Tab alone, so it still moves to the next field.
    if (GImGui->ActiveId == 0) ImGui::SetKeyOwner(ImGuiKey_Tab, ImHashStr("##GameTab"));
}

bool keyboard_for_ui(int requested) {
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantCaptureKeyboard) return false;
    if (requested == 1 || io.WantTextInput || ImGui::GetTopMostPopupModal()) return true;
    const ImGuiContext& g = *GImGui;
    if (g.ActiveId != 0) return g.ActiveIdSource != ImGuiInputSource_Mouse;
    // NewFrame computes capture before clearing a window's move ID on mouse release. With no active item,
    // only enabled keyboard navigation can account for the remaining capture flag.
    return io.NavActive && (io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) && io.ConfigNavCaptureKeyboard;
}

float ui_scale() { return g_ui_scale; }
std::uint32_t ui_font_revision() { return g_ui_font_revision; }
float text_floor_px() { return g_text_floor_px; }
void set_text_floor_px(float px) {
    px = std::max(px, 0.0f);
    if (g_text_floor_px == px) return;
    g_text_floor_px = px;
    ++g_ui_font_revision;
}
float text_scale() { return g_text_scale; }
void set_ui_text_scale(float scale) {
    if (g_text_scale == scale) return;
    g_text_scale = scale;
    ++g_ui_font_revision;
}
void set_ui_scale(float scale) { g_ui_scale = scale; }

ImFont* chat_font(int index) {
    return index >= 0 && index < static_cast<int>(kChatFonts) ? g_chat_fonts[static_cast<std::size_t>(index)] : nullptr;
}

bool chat_font_bold(int index) {
    return index >= 0 && index < static_cast<int>(kChatFonts) && kChatFontBold[static_cast<std::size_t>(index)];
}

ImFont* chat_face_font(std::string_view family, bool bold) {
    if (family.empty()) return nullptr;
    const auto it = g_chat_faces.find(lower_ascii(family));
    if (it == g_chat_faces.end()) return nullptr;
    return bold && it->second.second ? it->second.second : it->second.first;
}

float chat_font_size(int index) {
    return index >= 0 && index < static_cast<int>(kChatFonts) ? kChatFontSizes[static_cast<std::size_t>(index)] : 0.0f;
}

ImFont* plate_font() { return g_plate_font; }
float plate_font_size() { return g_plate_font_size; }
bool plate_font_faux_bold() { return g_plate_faux_bold; }

ImFont* ui_font(int index) {
    return index >= 1 && index < static_cast<int>(kUiFontSizes.size()) ? g_ui_fonts[static_cast<std::size_t>(index)]
                                                                         : nullptr;
}

} // namespace hailstone::ui
