#pragma once

// The client's string tables: eqstr_us.txt (message templates by id, used by
// OP_FormattedMessage and others) and dbstr_us.txt (names by id and type, e.g.
// AA names). Templates use %1..%9 for arguments, %T<n> likewise, and
// %B<n>(<type>) for "argument n looked up in dbstr under that type".

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>

namespace hailstone { class GameDir; }

namespace hailstone::game {

class EqStrings {
public:
    // Reads both files over what is held: a row an earlier load() read and these files lack stays (a server's
    // eqstr_us.txt of its own lines alone, read after the game folder's). The server's rows (set_db) stay too.
    void load(const GameDir& game);
    // What load() read gone, for a reload that must not mix two reads (the content feed's: a row the files no
    // longer have does not stay under the server's). The server's rows (set_db) are not the files' and stay.
    void clear_files();
    bool loaded() const { return !templates_.empty(); }
    bool has(std::uint32_t id) const { return templates_.contains(id); }

    struct ArgumentSpan {
        std::size_t index; // one-based template argument
        std::size_t offset = std::string::npos, length = 0;
    };

    // The template with its arguments filled in; "[id] args..." when the id is unknown.
    // A tracked argument reports its first direct substitution, in bytes.
    std::string format(std::uint32_t id, std::span<const std::string> args, ArgumentSpan* tracked = nullptr) const;
    std::string db_string(std::uint32_t id, std::uint32_t type) const;
    // Adds or replaces a template (tests).
    void set(std::uint32_t id, std::string text) { templates_[id] = std::move(text); }
    // The server's text for a dbstr row (the content feed, net/content_feed.h), over the file's; an empty text too.
    void set_db(std::uint32_t id, std::uint32_t type, std::string text);
    // The server's row gone: the file's text shows again, or none.
    void erase_db(std::uint32_t id, std::uint32_t type);
    // Every server row gone.
    void clear_db_overrides() { db_fed_.clear(); }
    std::size_t db_override_count() const { return db_fed_.size(); }

private:
    std::unordered_map<std::uint32_t, std::string> templates_;
    std::unordered_map<std::uint64_t, std::string> db_;
    std::unordered_map<std::uint64_t, std::string> db_fed_; // the server's rows, looked up before db_
};

} // namespace hailstone::game
