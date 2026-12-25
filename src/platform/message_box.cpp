#include "platform/message_box.h"

#include <SDL3/SDL_messagebox.h>

namespace hailstone::platform {

void show_error_box(const std::string& title, const std::string& text) {
#if defined(__EMSCRIPTEN__)
    // SDL asks for the page's alert(), which a worker does not have. The page shows the log's last lines when the
    // program stops (web/hailstone.js), and every caller logs its message too.
    static_cast<void>(title);
    static_cast<void>(text);
    return;
#endif
    // SDL needs no initialised video for this; without a window it is a top-level box.
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), text.c_str(), nullptr);
}

bool show_overlay_warning(SDL_Window* window, const std::string& modules) {
    const std::string text =
        "Hailstone is using an AMD GPU with these overlay or capture components loaded:\n\n" + modules +
        "\n\nThese components may interfere with Vulkan even if no overlay is visible. "
        "If you see flickering, freezes or crashes, try turning off one overlay or capture feature at a time "
        "and restarting Hailstone after each change.";
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Continue"},
        {0, 1, "Don't warn again for this list"},
    };
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, window, "Hailstone - Graphics overlays",
                                 text.c_str(), 2, buttons, nullptr};
    int choice = -1;
    return SDL_ShowMessageBox(&box, &choice) && choice == 1;
}

} // namespace hailstone::platform
