#pragma once

// The browser build's WebGL 2 drawing surface. The program runs in a worker whose loop never returns, and a browser
// shows a worker's canvas only when it does. So the worker draws in a canvas of its own and hands each finished frame to
// the page (web/hailstone.js showFrame), which shows it at the display's next refresh.

namespace hailstone::platform {

// Makes the canvas and its context, current on this thread. 0 when the browser refuses.
int create_web_context(int width, int height);
void destroy_web_context(int context);
bool make_web_context_current(int context);
// The drawing buffer's size. It follows the window's.
void resize_web_canvas(int context, int width, int height);
// Hands the frame to the page. Waits while two are already on their way, so the page sets the pace, but not for long:
// a hidden page shows nothing, and the client has to go on running. Its frames are dropped until the page shows again.
void present_web_frame(int context);

} // namespace hailstone::platform
