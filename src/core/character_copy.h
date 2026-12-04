#pragma once

// Copying one character's settings to other characters (the box set screen, while logged out), file by file in the
// character folders of core/character_files.h. A player sets up one character and gives a whole box set the same
// windows, hot buttons and options. Every copy backs up what it replaces first, so the last copy can be undone: a
// wrong pick must not cost the other characters their own layouts.
//   backups_root/<stamp>/manifest.txt                   which targets were written, and per target the files it had
//                                                       (put back by undo) and the files it lacked (removed by undo)
//   backups_root/<stamp>/<world folder>/<character>/    the target's files as they were before the copy

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "platform/paths.h"

namespace hailstone {

// What a copy takes, as bits.
enum class CopyPart : unsigned {
    Layout = 1,     // UI.ini, hailstone-windows.ini and every ui-<pack>.txt (the UI packs' per-character settings)
    HotButtons = 2, // hotbuttons.ini (hot buttons, socials, abilities, blocked buffs) and every HB_<n>.ini (hotbar sets)
    Chat = 4,       // chat.ini
    Options = 8,    // options.ini
    Settings = 16,  // the character's hailstone.ini (its client settings and key bindings)
    Scripts = 32,   // scripts.ini (the Lua scripts started for the character)
    // Hailstone: only the window and frame-rate keys of the character's hailstone.ini (copy_window_key), merged into
    // the target's own file; its other settings and keys stay. Nothing more with Settings, which copies the whole file.
    Window = 64,
};
constexpr unsigned kCopyAll = 127;

// A key of a character's hailstone.ini that CopyPart::Window copies: the window's place, size and mode
// (window.*, display.window_mode, display.resolution: a box window's own, core/config.h set_display_per_character)
// and the frame rates (display.max_fps, display.background_fps).
bool copy_window_key(std::string_view key);

constexpr unsigned operator|(CopyPart a, CopyPart b) { return static_cast<unsigned>(a) | static_cast<unsigned>(b); }
constexpr unsigned operator|(unsigned a, CopyPart b) { return a | static_cast<unsigned>(b); }

// The files of `parts` that exist in the character folder `from` (file names as found there, sorted). Names are
// matched ignoring case, as Windows does. CopyPart::Window copies keys, not a file, and adds none.
std::vector<std::string> copy_part_files(const std::filesystem::path& from, unsigned parts);

struct CopyTarget {
    std::string world;
    std::string character;
};

struct CopyReport {
    int characters = 0;              // targets written
    int files = 0;                   // files written in all
    std::vector<std::string> failed; // "<character>: <why>" for a target that could not be written (left as it was)
    std::filesystem::path backup;    // the backup folder made (empty when nothing was written)
};

// Copies `parts` of the character `from` to each target, on the saved server `profile` (its folder under
// `servers`). Each target's files of those parts are backed up into backups_root/<stamp>/ before it is written; a
// target that fails halfway gets back what it had. A target equal to the source (or listed twice) is skipped, a
// target whose folder does not exist yet is created, and a file the source lacks is left alone in the target. The
// source is only read. `stamp` names the backup folder (e.g. "20261129-153000"); when it exists, "-2", "-3"...
// follow it. CopyPart::Window (without Settings) sets the source's window keys in each target's hailstone.ini, backed
// up as any file; a target without one gets a file that starts as `shared_settings`' (hailstone.ini's) keys that are
// not shared, as a first entry would (core/config.h attach_character), so its other settings are not lost to
// defaults.
CopyReport copy_character_settings(std::string_view profile, const CopyTarget& from, const std::vector<CopyTarget>& to,
                                   unsigned parts, const std::filesystem::path& backups_root, std::string_view stamp,
                                   const std::filesystem::path& servers = platform::servers_dir(),
                                   const std::filesystem::path& shared_settings = {});

// A saved server's backups: servers/<id>/copy-backups (docs/layout.md "Box sets").
std::filesystem::path copy_backups_dir(std::string_view id,
                                       const std::filesystem::path& servers = platform::servers_dir());

// The newest backup under backups_root (empty when none).
std::filesystem::path last_copy_backup(const std::filesystem::path& backups_root);
// One line for the screen: "12 characters, 54 files, 2026-11-29 15:30" (the date from the stamp, left out when the
// folder's name is not one). Empty when the manifest cannot be read.
std::string describe_copy_backup(const std::filesystem::path& backup);

// Undoes that copy: puts back each target's backed-up files, deletes the files the copy created and removes the
// backup folder. Returns the number of files put back or removed; -1, with nothing changed, when the manifest or a
// backed-up file is missing or unreadable. A file that cannot be put back also gives -1, and keeps the backup
// folder, so undo can be tried again (it only writes what the backup holds).
int undo_character_copy(std::string_view profile, const std::filesystem::path& backup,
                        const std::filesystem::path& servers = platform::servers_dir());

} // namespace hailstone
