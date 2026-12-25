#include "core/program_thread.h"

#include <thread>

namespace hailstone::core {
namespace {
std::thread::id g_program_thread = std::this_thread::get_id();
}

bool on_program_thread() { return std::this_thread::get_id() == g_program_thread; }
void set_program_thread() { g_program_thread = std::this_thread::get_id(); }

} // namespace hailstone::core
