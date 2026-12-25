#pragma once

// Included before SDL's browser gamepad source (cmake/WebClient.cmake). SDL asks for a gamepad's rumble in JavaScript
// on the thread that opens it. The program runs in a worker, whose navigator has no gamepads: the call threw, and
// plugging in a gamepad ended the client. The page's thread has them.

#include <emscripten/em_asm.h>

#undef EM_ASM_INT
#define EM_ASM_INT(...) MAIN_THREAD_EM_ASM_INT(__VA_ARGS__)
