#pragma once

// Named sections of the main loop's frame, timed for the performance window (app/perf_ui.h): its hitch log (what
// in a slow phase took the time) and its "Frame sections" table, which averages them over the last frames. Main
// thread only.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/profile.h"

namespace hailstone::core::frame_sections {

using Entry = std::pair<const char*, float>; // a name with static storage, milliseconds

std::vector<Entry>& current();

// Adds `ms` to the section `name` (the same name twice in a frame adds up).
inline void add(const char* name, float ms) {
    profile::plot(name, ms);
    for (auto& e : current())
        if (e.first == name) {
            e.second += ms;
            return;
        }
    current().emplace_back(name, ms);
}

// A lasting copy of `name`, for a section named at run time (a Lua window's).
const char* intern(std::string_view name);

// The frame's sections, emptied for the next frame.
inline std::vector<Entry> take() {
    std::vector<Entry> out;
    out.swap(current());
    return out;
}

// take() into `out`: its old contents are dropped and its storage becomes the next frame's, so a caller that hands
// back the same vectors each frame allocates nothing once they have grown (app::PerfUi does, every frame).
inline void take_into(std::vector<Entry>& out) {
    out.clear();
    out.swap(current());
}

// Bytes a section allocated this frame (the Lua UI's windows: what their draw functions made, most of it garbage
// the collector takes later), kept beside the times under the same names.
using Bytes = std::pair<const char*, std::size_t>;

std::vector<Bytes>& current_bytes();

inline void add_bytes(const char* name, std::size_t bytes) {
    for (auto& e : current_bytes())
        if (e.first == name) {
            e.second += bytes;
            return;
        }
    current_bytes().emplace_back(name, bytes);
}

inline std::vector<Bytes> take_bytes() {
    std::vector<Bytes> out;
    out.swap(current_bytes());
    return out;
}

// take_bytes() into `out`, recycling its storage as take_into does.
inline void take_bytes_into(std::vector<Bytes>& out) {
    out.clear();
    out.swap(current_bytes());
}

// The rows the performance window's selector picks by (app/perf_ui.cpp): a section named with one of these prefixes
// is a plugin's, a script's or a Lua UI window's; any other is the client's own.
inline constexpr std::string_view kPluginPrefix = "Plugin ";     // "Plugin <name> pulse", "Plugin <name> imgui"
inline constexpr std::string_view kScriptPrefix = "Script ";     // "Script <name> pulse", "Script <name> imgui"
inline constexpr std::string_view kLuaWindowPrefix = "Lua window "; // lua_host.cpp's "Lua window <name>"

enum class Kind : std::uint8_t { Client, Plugin, Script, LuaWindow };

inline Kind kind_of(std::string_view name) {
    if (name.starts_with(kPluginPrefix)) return Kind::Plugin;
    if (name.starts_with(kScriptPrefix)) return Kind::Script;
    if (name.starts_with(kLuaWindowPrefix)) return Kind::LuaWindow;
    return Kind::Client;
}

// A plugin's part ("Plugin <name>/<part>", the SDK's frame_section): inside the plugin's own rows, so not added again.
inline bool is_plugin_part(std::string_view name) {
    return name.starts_with(kPluginPrefix) && name.find('/', kPluginPrefix.size()) != std::string_view::npos;
}

// The interned section "<prefix><name> <what>" (a plugin's or a script's pulse or imgui).
inline const char* named(std::string_view prefix, std::string_view name, std::string_view what) {
    std::string s;
    s.reserve(prefix.size() + name.size() + what.size() + 1);
    s.append(prefix).append(name).append(" ").append(what);
    return intern(s);
}

// Charges the time from its making to its end to `name` (null: nothing); code left by an exception is timed too.
class Timed {
public:
    explicit Timed(const char* name) : zone_(name), name_(name) {
        if (name_) start_ = std::chrono::steady_clock::now();
    }
    ~Timed() {
        if (name_) add(name_, std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start_).count());
    }
    Timed(const Timed&) = delete;
    Timed& operator=(const Timed&) = delete;

private:
    [[no_unique_address]] profile::Zone zone_; // the same on a profiler's timeline
    const char* name_;
    std::chrono::steady_clock::time_point start_{};
};

// Times a run of code in laps: mark(name) charges the time since the last mark (or the Lap's start) to `name`.
//
// On a profiler's timeline a lap is a block only when its name is told at its start: to the constructor, as mark's
// `next`, or to begin() where a condition decides what comes next. That name changes no time and no section. Blocks
// nest with the zones round them: a function that makes a zone and then marks a caller's Lap needs that Lap without an
// open block when it is called, and leaves it so.
class Lap {
public:
    Lap() = default;
    explicit Lap(const char* first) { block_.next(first); }
    // The block from here to the next mark or begin, which end it; null: none.
    void begin(const char* name) {
        block_.end();
        if (name) block_.next(name);
    }
    // As a new Lap: the time since the last mark is nobody's.
    void restart() {
        block_.end();
        last_ = std::chrono::steady_clock::now();
    }
    void mark(const char* name) {
        block_.end();
        auto now = std::chrono::steady_clock::now();
        add(name, std::chrono::duration<float, std::milli>(now - last_).count());
        last_ = now;
    }
    void mark(const char* name, const char* next) {
        mark(name);
        block_.next(next);
    }

private:
    [[no_unique_address]] profile::Steps block_;
    std::chrono::steady_clock::time_point last_ = std::chrono::steady_clock::now();
};

} // namespace hailstone::core::frame_sections
