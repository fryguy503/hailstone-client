#pragma once

// The InGame.cfg lines an add-on's manifest asks for (`ingame /mono e3`, docs/addons.md "InGame.cfg lines"): where
// the player can have one put, whether it runs there already, and putting it in and taking it out. The files are the
// player's own (docs/autoexec.md): a line is added at the end, the rest of the file is left as it is.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/addon_install.h"
#include "app/autoexec.h"

namespace hailstone::app {

// Two lines that run the same command: the case of ASCII letters and extra blanks do not count.
std::string cfg_line_key(std::string_view line);
// Whether a line of `text` that runs (cfg_lines: not a comment) is `line`.
bool cfg_has_line(std::string_view text, std::string_view line);
// `text` with `line` at its end, with the text's own line ends.
std::string cfg_with_line(std::string text, std::string_view line);
// `text` without the first line that is `line` (Hailstone's: it adds one only where there is none, so a later one is the
// player's); comments and all else as they were.
std::string cfg_without_line(std::string_view text, std::string_view line);

// Where a line can go: everyone's InGame.cfg (`profile` empty), a server's (`character` empty) or a character's.
// `world` and `character` are the folders' names under servers/<profile>/characters/.
struct AddonCfgPlace {
    std::string profile, world, character;

    // "all", "server" or "character:<world>/<character>": what the login screen's LoginDo names it by.
    std::string key() const;
};
// Every character, then the server `profile` ("" none picked), then each character it has a folder for, by name.
std::vector<AddonCfgPlace> addon_cfg_places(const std::filesystem::path& data_dir, std::string_view profile);
// The cfg folders a character at `place` runs its files from (those more specific than the place are empty).
CfgFolders addon_cfg_folders(const std::filesystem::path& data_dir, const AddonCfgPlace& place);

// What adding `lines` at a place would do.
struct AddonCfgState {
    std::string file;         // the InGame.cfg they go in, relative to the data folder; it may not exist yet
    bool has = false;         // every line runs there already (in that file, a broader one, or one it loads)
    std::string loads;        // the broader InGame.cfg a new file starts by loading ("" none, or the file is there)
    std::string has_in;       // the file the first line runs from then, relative to the data folder
    std::vector<std::string> not_in; // more specific InGame.cfg files that run instead of it, without the lines
};
AddonCfgState addon_cfg_state(const std::filesystem::path& data_dir, const AddonCfgPlace& place,
                              const std::vector<std::string>& lines);

// Whether the player is still to be asked about a line of the add-on's: one not answered yet (InstalledAddon::
// ingame_asked) that does not run for every character already.
bool addon_cfg_pending(const std::filesystem::path& data_dir, const InstalledAddon& addon);
// The lines Hailstone added for an earlier version of the add-on, which this one does not ask for any more: adding
// the new ones takes these out.
std::vector<std::string> addon_cfg_replaced(const InstalledAddon& addon);

// The player's yes: puts each of the add-on's lines that does not run at `place` yet in its InGame.cfg. A server's or
// character's new file starts by loading the broader file it would otherwise replace. A line Hailstone added to a more
// specific file that loads this one is taken out there, so it does not run twice. `addon` then has what was asked and
// where the lines are (for set_addon_cfg). False with *error when a file cannot be read or written; what was done up
// to then is in `addon`.
bool add_addon_cfg_lines(const std::filesystem::path& data_dir, const AddonCfgPlace& place, InstalledAddon& addon,
                         std::string* error);
// Takes the lines Hailstone added for the add-on out of their files again. The files that could not be written.
std::vector<std::string> remove_addon_cfg_lines(const std::filesystem::path& data_dir, const InstalledAddon& addon);
// remove_addon, and with `take_lines` remove_addon_cfg_lines once the add-on is gone; *note: the files that still have
// a line ("" none).
bool remove_addon_with_lines(const std::filesystem::path& data_dir, std::string_view name, bool take_lines,
                             std::string* note, std::string* error);

} // namespace hailstone::app
