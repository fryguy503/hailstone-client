#pragma once

// The thread that runs the program: main's, and so the frame's, the scripts' and the plugins'.

namespace hailstone::core {

// Whether this is that thread. Known before main runs, which is on the thread that starts the program.
bool on_program_thread();
// For main where it runs on another thread than static initialisation did: in a browser, whose own thread only starts
// it. Before any other thread exists.
void set_program_thread();

} // namespace hailstone::core
