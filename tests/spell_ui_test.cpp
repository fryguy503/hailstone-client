// SpellUi builds each C++ spell window's view only while that window draws (app/spell_ui.h spell_windows_drawn).
#include <doctest/doctest.h>

#include <set>
#include <string>
#include <string_view>

#include "app/spell_ui.h"
#include "game/spells.h"
#include "ui/lua/lua_host.h"

using hailstone::app::spell_windows_drawn;
namespace lua = hailstone::ui::lua;

namespace {

// Replaces `screens` while it lives; no check after it.
struct Replaced {
    explicit Replaced(std::set<std::string, std::less<>> screens) {
        lua::set_replaced_check([s = std::move(screens)](std::string_view screen) { return s.contains(screen); });
    }
    ~Replaced() { lua::set_replaced_check(nullptr); }
    Replaced(const Replaced&) = delete;
    Replaced& operator=(const Replaced&) = delete;
};

} // namespace

TEST_CASE("spell UI: with no Lua windows every C++ window draws, the book only while open") {
    Replaced none({});
    auto closed = spell_windows_drawn(false);
    CHECK(closed.bar);
    CHECK(closed.cast);
    CHECK(closed.buffs);
    CHECK(closed.songs);
    CHECK(closed.target);
    CHECK_FALSE(closed.book); // its 720 entries and tooltips are not built while it is closed
    CHECK(spell_windows_drawn(true).book);
}

TEST_CASE("spell UI: a window its Lua window replaces is not built, the open book included") {
    Replaced pack({"CastSpellWnd", "SpellBookWnd", "BuffWindow", "TargetWindow"});
    auto d = spell_windows_drawn(true);
    CHECK_FALSE(d.bar);
    CHECK_FALSE(d.book);
    CHECK_FALSE(d.buffs);
    CHECK_FALSE(d.target);
    CHECK(d.cast);  // CastingWindow not replaced
    CHECK(d.songs); // ShortDurationBuffWindow not replaced
}

TEST_CASE("spell UI: the gem tooltip's recast countdown is the gem and linked timers, not the global recovery") {
    hailstone::game::SpellState st;
    hailstone::game::SpellData spell;
    spell.reuse_timer_index = 0;
    auto& gem = st.gems[0];
    const std::uint32_t eq_now = 100000;
    const std::int64_t unix_now = 1700000000;
    st.recovery_ready = eq_now + 2500; // the global lock alone: no countdown
    CHECK(hailstone::app::gem_recast_left_ms(gem, spell, st, eq_now, unix_now) == 0);
    gem.ready = eq_now + 8000;
    CHECK(hailstone::app::gem_recast_left_ms(gem, spell, st, eq_now, unix_now) == 8000);
    // A linked timer longer than the gem's (Unix seconds) wins.
    spell.reuse_timer_index = 3;
    st.linked_ready[3] = static_cast<std::uint32_t>(unix_now + 30);
    CHECK(hailstone::app::gem_recast_left_ms(gem, spell, st, eq_now, unix_now) == 30000);
}
