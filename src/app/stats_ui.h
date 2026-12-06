#pragma once

// The character / stats window (developer UI): the local player's stats as
// the original client computes them (game/mechanics: ProcessAllStats, Max_HP,
// regen, skills ...), next to the server's maxima, the way the original's
// inventory window shows them. Logs a warning when the computed maximum HP,
// mana or endurance differs from what the server sends (information only when
// a server's client patch answers them with the server's values, the NMS
// patch's detours: server_ext().character_vitals).

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

namespace hailstone { class GameDir; }
namespace hailstone::net { class GameConnection; }
namespace hailstone::game::mechanics {
struct GameTables;
struct CharacterSheet;
class Character;
}

namespace hailstone::app {

class ClassColors;

// Tells the connection what its player's own HP leaves out (net::GameConnection::own_hp): the character's items' HP
// (DerivedStats::hp_bonus) for each of Cur_HP and Max_HP a server extension does not give whole; nothing without a
// character.
void share_own_hp_items(net::GameConnection& conn, const game::mechanics::Character* ch);

class StatsUi {
public:
    explicit StatsUi(const GameDir& game);
    ~StatsUi();

    void update(net::GameConnection& conn);
    void draw(net::GameConnection& conn, const ClassColors& class_colors);
    void toggle() { open_ = !open_; }
    void set_open(bool open) { open_ = open; }
    bool is_open() const { return open_; }
    // The player as the original computes it (null before the first in-zone frame). Movement reads it for STR, STA,
    // skills and TotalEffect; the hot bars and windows too. update() builds it again when what its sheet is built
    // from changed (game::mechanics::sheet_inputs_fingerprint), and every second at least (an item changed in place).
    // A rebuild replaces it: hold it for the frame only.
    const game::mechanics::Character* character() const { return character_.get(); }
    // Drops that player. It reads its connection's spell table (spell_lookup) and server extension
    // (CharacterSheet::skill_rules), which go with the connection: the app calls this before it drops or replaces
    // one, and update() does when not in a zone (camping counts as in one).
    void forget();

private:
    std::unique_ptr<game::mechanics::GameTables> tables_;
    // Character keeps a reference to its sheet, so both live here.
    std::unique_ptr<game::mechanics::CharacterSheet> sheet_;
    std::unique_ptr<game::mechanics::Character> character_;
    std::unique_ptr<game::mechanics::CharacterSheet> class_sheet_; // the per-class comparison's copy, reused
    // What the player was last built from (sheet_inputs_fingerprint and this window's own inputs), and the next
    // rebuild due without a change.
    std::uint64_t built_from_ = 0;
    std::chrono::steady_clock::time_point next_rebuild_{};
    std::uint64_t rebuilds_ = 0;
public:
    // Tests: how many times update() built the player.
    std::uint64_t rebuilds_for_test() const { return rebuilds_; }
private:
    bool open_ = false;
    std::int64_t warned_hp_[2] = {-1, -1};   // computed, server: the last mismatch logged
    std::int64_t warned_mana_[2] = {-1, -1};
    std::int64_t warned_end_[2] = {-1, -1};
    std::chrono::steady_clock::time_point next_check_{};
};

} // namespace hailstone::app
