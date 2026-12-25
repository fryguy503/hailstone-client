#include "platform/web/web_clipboard.h"

#include <cstdlib>
#include <mutex>

#include <emscripten/em_asm.h>
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>

EM_JS_DEPS(hailstone_clipboard, "$stringToNewUTF8,$UTF8ToString");

namespace {
std::mutex g_mutex; // the page's thread pastes, the program's reads
std::string& clipboard() {
    static auto* text = new std::string; // the page outlives main
    return *text;
}
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void hailstone_web_pasted(char* text) {
    {
        std::lock_guard lock(g_mutex);
        clipboard() = text;
    }
    std::free(text);
}

namespace hailstone::platform {

void start_web_clipboard() {
    MAIN_THREAD_EM_ASM({ Module['pasted'] = text => _hailstone_web_pasted(stringToNewUTF8(text)); });
}

void set_web_clipboard(const char* text) {
    {
        std::lock_guard lock(g_mutex);
        clipboard() = text;
    }
    MAIN_THREAD_EM_ASM({ navigator.clipboard?.writeText(UTF8ToString($0)).catch(() => {}); }, text);
}

std::string web_clipboard() {
    std::lock_guard lock(g_mutex);
    return clipboard();
}

} // namespace hailstone::platform
