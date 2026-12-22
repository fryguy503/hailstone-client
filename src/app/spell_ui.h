#pragma once

// Glue between net::GameConnection's spell state and the spell windows
// (ui/spell_windows.h): builds the view models each frame, draws them and
// passes the player's clicks back to the connection.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "game/spell_slot_colors.h"
#include "ui/spell_windows.h"

namespace hailstone { class GameDir; }
namespace hailstone::render { class Renderer; class VkContext; }
namespace hailstone::net { class GameConnection; }
namespace hailstone::game { struct SpellData; struct SpellDisplay; struct SpellGem; struct SpellState; class EqStrings; }
namespace hailstone::game::mechanics { class Character; }

namespace hailstone::app {

class SpellUi {
public:
    SpellUi(render::VkContext& vk, const GameDir& game);
    SpellUi(render::Renderer& renderer, const GameDir& game);
    ~SpellUi();

    // Apply a pending book toggle even when the HUD reuses its last image. Returns whether one was consumed.
    bool update(net::GameConnection& conn);
    // update's toggle: opens the book when it is closed and closes it when open (the connection's rules may refuse
    // the opening). Returns `toggle`.
    static bool apply_book_toggle(net::GameConnection& conn, bool toggle);
    // `character` (the stats port) gives the descriptions CalcAffectChange and SpellDuration. `box_key`
    // (UiHost::box_key): while a headless box is shown, a gem's cast goes to it as the gem's key.
    void draw(net::GameConnection& conn, const game::mechanics::Character* character = nullptr,
              const std::function<bool(int command)>* box_key = nullptr);
    // Asks the connection to open or close the book on the next update
    // (GameConnection::open_spell_book / close_spell_book).
    void toggle_book() { toggle_ = !toggle_; }
    bool book_open() const { return book_.open; }

private:
    std::unique_ptr<ui::SpellIconCache> icons_;
    ui::SpellBookView book_;
    bool toggle_ = false;
};

// Who reads a description: the player's level and class and the stats port
// (game/spell_description.h).
struct DescriptionPlayer {
    const game::mechanics::Character* character = nullptr;
    int level = 1;
    std::uint8_t class_id = 0;
};
DescriptionPlayer description_player(const net::GameConnection& conn, const game::mechanics::Character* character);
game::SpellDisplay spell_display(const game::SpellData& spell, const net::GameConnection& conn,
                                 const game::mechanics::Character* character, bool extended,
                                 const game::SpellSlotColors& colors = {});
// Buff Slot Details (QoL): the spell's effect slot lines alone, coloured (game::spell_slot_stml), at the player's level.
std::string spell_slot_text(const game::SpellData& spell, const net::GameConnection& conn,
                            const game::SpellSlotColors& colors);
// Spell Slot Details' colours as the player set them (Options > QoL: qol_color_*, through hs.Option's reader); the
// defaults without one.
game::SpellSlotColors spell_slot_colors(const std::function<int(std::string_view option)>& get_option);
// The same, from the client's own copy (UiHost::slot_colors) when there is one: a copy of 32 bytes in place of eight
// option lookups by name, each frame a window that shows them is open. Tests without one read the options.
inline game::SpellSlotColors spell_slot_colors(const game::SpellSlotColors* live,
                                               const std::function<int(std::string_view option)>& get_option) {
    return live ? *live : spell_slot_colors(get_option);
}
// Hailstone: the gem tooltip's "Recast in" countdown (ms; 0 for none): the gem timer and the spell's linked timer,
// not the global recovery lock, as the packs' hs.GemInfo `left` (the overlay's own timer) gives it.
std::int64_t gem_recast_left_ms(const game::SpellGem& gem, const game::SpellData& spell, const game::SpellState& st,
                                std::uint32_t eq_now, std::int64_t unix_now);

// Which of SpellUi's C++ windows draw this frame: each is off while its Lua window stands in for it
// (ui::lua::replaces), and the book also needs to be open. SpellUi::draw builds a window's view (names, tooltips,
// buff texts) only when it draws; a UI pack that replaces them all builds none.
struct SpellWindowsDrawn {
    bool bar = true;    // CastSpellWnd
    bool cast = true;   // CastingWindow
    bool book = true;   // SpellBookWnd, open
    bool buffs = true;  // BuffWindow
    bool songs = true;  // ShortDurationBuffWindow
    bool target = true; // TargetWindow (the target's effects)
};
SpellWindowsDrawn spell_windows_drawn(bool book_open);

// The tooltip of a spell: name, level, mana, times, target and the dbstr
// description with its codes filled in as GetSpellDescriptionText does
// (game::spell_description_text).
std::string spell_tooltip(const game::SpellData& spell, const game::EqStrings& strings, int level_needed,
                          const DescriptionPlayer& player = {});
std::string spell_description(const game::SpellData& spell, const game::EqStrings& strings,
                              const DescriptionPlayer& player = {});

} // namespace hailstone::app
