#pragma once

// The options of a headless box's windows (docs/research/headless-boxes.md, "Which windows are the box's"). The box
// draws the Options window, the Nameplate Manager and every other window that reads an option, but the machine's
// options (video, display, sound, nameplates, quality of life: hailstone.ini and the like) are the display's, which
// applies and saves them. The character's options (the game options, the boxes of its own state, the pet window's
// pop-up) are the box's, answered and set from its own connection as the window does.
//
// The box keeps what the display sent of the machine's options its windows read (BoxDisplayOptions): the first read
// of a name marks it, and after the frame every name marked goes to the display in one request (net::box::
// DisplayRequest WatchOption, the names a line each: an Options page reads about a hundred at once). The display
// sends each one's value, and its choices when asked, now and whenever they change (DisplayOptionsFeed,
// net::box::DisplayOptions). A change goes to the display (DisplayRequest SetOption), shown at once and corrected by
// what the display sends back.

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "net/box_stream.h"

namespace hailstone::net { class GameConnection; }

namespace hailstone::app {

// Whether option `name` is the character's (ClientApp::option_value's first answers): a game option, a box of the
// character's own state (with the connection's profile), or the pet window's pop-up. The display refuses to set one
// for a box.
bool character_option(const net::GameConnection* conn, std::string_view name);

// The box's side.
class BoxDisplayOptions {
public:
    using Send = std::function<bool(const net::box::DisplayRequest&)>;
    // The display's value of `name` (nullopt: not sent yet, or not an option it has); the first read marks it, asked
    // for at the next ask().
    std::optional<int> value(std::string_view name);
    // Its choices (empty: not sent yet, or none); the same.
    const std::vector<std::string>& choices(std::string_view name);
    // Every name read and not yet asked for, sent in as few requests as fit (one for the values, one for the values
    // with their choices; more only past net::box::kMaxRequestText). Those not sent (no display) are asked again at
    // the next call. Called after each frame of the box's windows.
    void ask(const Send& send);
    // Set on the display; shown here at once.
    void set(std::string_view name, int value, const Send& send);
    // What the display sent.
    void take(std::span<const net::box::DisplayOption> options);
    // A new display (or none): everything asked again.
    void reset() { entries_.clear(); }

private:
    struct Entry {
        bool known = false, choices_known = false; // sent by the display
        bool asked = false, asked_choices = false; // watched
        bool wanted = false, wanted_choices = false; // read, not asked for yet (ask)
        std::optional<int> value;
        std::vector<std::string> choices;
    };
    std::map<std::string, Entry, std::less<>> entries_;
    Entry& entry(std::string_view name);
};

// The display's side, for the box it shows.
class DisplayOptionsFeed {
public:
    static constexpr std::size_t kMaxWatched = 1024;
    // Watch `name` (its choices too when `choices`), sent at the next changes() even when watched already (the box
    // asks again after it forgot: a new attach); false past kMaxWatched.
    bool watch(std::string_view name, bool choices);
    // The watched options whose value changed since the last call (every one never sent), with the choices of those
    // watched with them when `with_choices` (they are slower to make: asked every few seconds) or never sent.
    std::vector<net::box::DisplayOption> changes(const std::function<std::optional<int>(std::string_view)>& value_of,
                                                 const std::function<std::vector<std::string>(std::string_view)>& choices_of,
                                                 bool with_choices);
    void reset() { watched_.clear(); }
    std::size_t watched() const { return watched_.size(); }

private:
    struct Watched {
        bool choices = false, sent = false, choices_sent = false;
        std::optional<int> value;
        std::vector<std::string> choice_list;
    };
    std::map<std::string, Watched, std::less<>> watched_;
};

} // namespace hailstone::app
