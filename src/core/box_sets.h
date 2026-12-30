#pragma once

// A server's box sets (Hailstone's own; the original client has none): named lists of characters that log in
// together, each in a Hailstone window of its own, as MacroQuest's AutoLogin profiles do. Kept per saved server in
// servers/<id>/boxsets.ini, beside server.ini (core/server_profile.h):
//   [Boxsets]     last=<the set picked last>
//   [Set:<name>]  pacing (delay or ready), delay, max_loading, launcher, background_fps, relaunch, and
//                 entry1, entry2 ... = <username>|<world>|<character>|<tag>|<flags>
//                 (flags, comma separated: off, min, box)
// The entries are characters, not accounts: one account plays one character at a time, so a set holds an account at
// most once. No password is ever written here (they are in the system keyring, platform/credentials.h).
// A set's export is the same text, a [Set:<name>] section, so a set moves between computers by copy and paste.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/server_profile.h"

namespace hailstone {

struct BoxEntry {
    std::string username;
    std::string world;     // the character's world as the login server lists it ("": the one played last)
    std::string character; // "": stop at character select on that world
    std::string tag;       // the player's group for it ("tanks", "healers"); "" none
    bool on = true;        // logs in when the set plays (off: kept in the set, left out this time)
    bool minimized = false; // its window starts minimized
    // Starts as a headless box (hailstone_box: no window, GPU or render assets) instead of a window; flag "box".
    bool headless = false;
};

// How the set's windows are spaced out as they start: a fixed number of seconds between each, or (Ready) the next
// one once fewer than max_loading are still logging in or loading a zone, delay seconds apart at the least.
enum class BoxPacing { Delay, Ready };

struct BoxSet {
    std::string name;
    std::vector<BoxEntry> entries;
    BoxPacing pacing = BoxPacing::Ready;
    int delay = 3;       // seconds: between windows (Delay), the least between two starts (Ready)
    int max_loading = 4; // Ready: how many windows may be logging in or loading at once
    // This window: false plays the first entry that is on (as the box set always did); true stays at the login
    // screen as the launcher and starts every entry in a window of its own.
    bool launcher = false;
    int background_fps = 0; // the windows' display.background_fps while launched from the set: 0 their own, -1 none
    bool relaunch = false;  // starts a window that crashed again (three times at most)
    bool show_console = false; // opens a console window for each headless box (--console)
};

inline constexpr int kBoxMaxDelay = 600;
inline constexpr int kBoxMaxLoading = 64;
inline constexpr std::size_t kBoxMaxEntries = 512;
inline constexpr std::size_t kBoxMaxSets = 64; // a server's
inline constexpr std::size_t kBoxMaxNameBytes = 64;
inline constexpr std::size_t kBoxMaxTagBytes = 32;

struct BoxSets {
    std::vector<BoxSet> sets;
    std::string last; // the set picked last
};

std::filesystem::path box_sets_ini(std::string_view id, const std::filesystem::path& servers = platform::servers_dir());

// The set's name as it is kept: trimmed, without '[', ']', '|', line breaks or control characters, at most
// kBoxMaxNameBytes; "" when nothing is left.
std::string clean_box_set_name(std::string_view name);
// A tag as it is kept: trimmed, without '|' and line breaks, at most kBoxMaxTagBytes.
std::string clean_box_tag(std::string_view tag);
// A name no set has yet (any case): `base`, else "<base> 2", "<base> 3" ...
std::string unique_box_set_name(const BoxSets& sets, std::string_view base);
// "<name>-imported" (the name cut to fit): where an import from MacroQuest puts a set whose name is taken.
std::string imported_box_set_name(std::string_view name);
BoxSet* find_box_set(BoxSets& sets, std::string_view name);
const BoxSet* find_box_set(const BoxSets& sets, std::string_view name);

// The sets of servers/<id>/boxsets.ini. Without that file, the accounts ticked into the box set before there were
// sets (SavedAccount::box) become one set called "Box set", playing what each account played (nothing is written
// until the sets are saved).
BoxSets load_box_sets(std::string_view id, const std::vector<SavedAccount>& accounts,
                      const std::filesystem::path& servers = platform::servers_dir());
bool save_box_sets(std::string_view id, const BoxSets& sets,
                   const std::filesystem::path& servers = platform::servers_dir());

// The text of the sets, as boxsets.ini keeps them; and back. Parsing keeps the sets it can read and drops what it
// cannot (an entry with no username, an account a second time, past kBoxMaxEntries).
std::string box_sets_text(const BoxSets& sets);
BoxSets parse_box_sets(std::string_view text);

// One set's export: its [Set:<name>] section alone.
std::string export_box_set(const BoxSet& set);
// The sets in pasted text (an export of one or more), each renamed when `into` has its name already. Empty when the
// text holds none.
std::vector<BoxSet> import_box_sets(std::string_view text, const BoxSets& into);

} // namespace hailstone
