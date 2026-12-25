#include "platform/web/web_canvas.h"

#include <atomic>
#include <chrono>
#include <thread>

#include <emscripten/em_asm.h>
#include <emscripten/em_js.h>
#include <emscripten/html5_webgl.h>
#include <emscripten/threading.h>
#include <pthread.h>

EM_JS(int, hailstone_canvas_create, (int width, int height), {
    const canvas = new OffscreenCanvas(width, height);
    // The renderer draws in buffers of its own and copies the result here.
    return GL.createContext(canvas, {majorVersion: 2, minorVersion: 0, alpha: false, depth: false, stencil: false,
                                     antialias: false, powerPreference: 'high-performance'});
});
EM_JS(void, hailstone_canvas_resize, (int context, int width, int height), {
    const canvas = GL.contexts[context].GLctx.canvas;
    if (canvas.width != width) canvas.width = width;
    if (canvas.height != height) canvas.height = height;
});
EM_JS(void, hailstone_canvas_present, (int context, void* waiting), {
    const frame = GL.contexts[context].GLctx.canvas.transferToImageBitmap();
    postMessage({frame, waiting}, [frame]); // not one of Emscripten's own messages, which have a cmd
});
// Lets the browser run what waits for this thread. A message rather than a timer, which it would hold to 4 ms.
EM_ASYNC_JS(void, hailstone_canvas_yield, (), {
    const channel = Module['yieldChannel'] ||= new MessageChannel();
    await new Promise(resolve => {
        channel.port1.onmessage = resolve;
        channel.port2.postMessage(0);
    });
});
EM_JS_DEPS(hailstone_canvas, "$GL,$PThread");

namespace hailstone::platform {
namespace {
std::atomic<int> g_waiting{0}; // frames the page has not shown yet; the page counts it down
}

int create_web_context(int width, int height) {
    static bool listening = false; // one thread draws for the whole run
    if (!listening) {
        MAIN_THREAD_EM_ASM({
            PThread.pthreads[$0].addEventListener('message', ({data}) => {
                if (data.frame) Module['showFrame'](data.frame, data.waiting);
            });
        }, pthread_self());
        listening = true;
    }
    const int context = hailstone_canvas_create(width > 0 ? width : 1, height > 0 ? height : 1);
    if (context && !make_web_context_current(context)) {
        emscripten_webgl_destroy_context(context);
        return 0;
    }
    return context;
}

void destroy_web_context(int context) { emscripten_webgl_destroy_context(context); }

bool make_web_context_current(int context) {
    return static_cast<int>(emscripten_webgl_get_current_context()) == context ||
           emscripten_webgl_make_context_current(context) == EMSCRIPTEN_RESULT_SUCCESS;
}

void resize_web_canvas(int context, int width, int height) { hailstone_canvas_resize(context, width, height); }

void present_web_frame(int context) {
    static_assert(sizeof(g_waiting) == 4 && std::atomic<int>::is_always_lock_free);
    // A page that shows nothing (another tab in front, one of the browser's dialogs open) gets no more frames: each
    // would keep its graphics memory until the page came back to it.
    if (g_waiting.load() < 2) {
        g_waiting.fetch_add(1);
        hailstone_canvas_present(context, &g_waiting);
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (g_waiting.load() >= 2 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::microseconds(250));
    // A frame's memory comes back to this thread as a browser task once the page is done with it. The program's loop
    // never returns to the browser, so without this every frame ever drawn stays in the graphics card's memory.
    hailstone_canvas_yield();
    // The page's events for this thread arrive as queued calls, which a thread that never returns has to run itself.
    emscripten_current_thread_process_queued_calls();
}

} // namespace hailstone::platform
