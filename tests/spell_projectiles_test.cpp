// game/spell_projectiles.h: which spells fly or fall, and the projectiles timed to the server's landings.
#include <doctest/doctest.h>

#include <cmath>

#include "app/spell_bolts.h"
#include "game/spell_projectiles.h"
#include "game/spells.h"

using namespace hailstone::game;

namespace {

SpellData nuke(const char* name, std::uint8_t target_type, std::uint8_t resist) {
    SpellData s;
    s.name = name;
    s.target_type = target_type;
    s.resist = resist;
    s.effect.fill(254);
    s.effect[0] = 0; // current HP
    s.base[0] = -100;
    return s;
}

// Caster at the origin, target 80 units along x.
ProjectileWorld world() {
    ProjectileWorld w;
    w.hands = [](std::uint32_t id, const glm::vec3&) -> std::optional<glm::vec3> {
        if (id == 1) return glm::vec3(0, 0, 4);
        return std::nullopt;
    };
    w.chest = [](std::uint32_t id) -> std::optional<glm::vec3> {
        if (id == 2) return glm::vec3(80, 0, 3);
        return std::nullopt;
    };
    w.feet = [](std::uint32_t id) -> std::optional<glm::vec3> {
        if (id == 2) return glm::vec3(80, 0, 0);
        return std::nullopt;
    };
    return w;
}

void run(SpellProjectiles& p, double from, double to, const ProjectileWorld& w) {
    for (double t = from; t <= to + 1e-9; t += 1.0 / 60.0) p.update(t, w);
}

// A projectile's style as the viewer throws one (projectile_style gives the game only server missiles' bolts).
ProjectileStyle thrown(ProjectileForm form, SpellElement element) {
    ProjectileStyle s;
    s.form = form;
    s.element = element;
    if (form == ProjectileForm::Rain) s.area = 10.0f;
    return s;
}

} // namespace

TEST_CASE("projectile styles from the spell's target, resist and name") {
    auto s = projectile_style(nuke("Fire Bolt", kTargetSingle, 2));
    CHECK(s.form == ProjectileForm::Bolt);
    CHECK(s.element == SpellElement::Fire);
    CHECK_FALSE(s.server_missile);
    s = projectile_style(nuke("Ice Comet", kTargetSingle, 3));
    CHECK(s.form == ProjectileForm::Comet);
    CHECK(s.element == SpellElement::Cold);
    s = projectile_style(nuke("Lightning Bolt", kTargetSingle, 1));
    CHECK(s.element == SpellElement::Lightning);
    s = projectile_style(nuke("Rain of Fire", kTargetAETarget, 2));
    CHECK(s.form == ProjectileForm::Rain);
    s = projectile_style(nuke("Ice Comet", kTargetOptional, 3)); // the server throws it: a bolt on its missile
    CHECK(s.form == ProjectileForm::Bolt);
    s = projectile_style(nuke("Bolt of Flame", kTargetOptional, 2));
    CHECK(s.form == ProjectileForm::Bolt);
    CHECK(s.server_missile);
    // Not projectiles: a heal, damage over time, a point-blank area, a lifetap.
    auto heal = nuke("Light Healing", kTargetSingle, 0);
    heal.spell_type = 1;
    heal.base[0] = 100;
    CHECK(projectile_style(heal).form == ProjectileForm::None);
    auto dot = nuke("Flame Lick", kTargetSingle, 2);
    dot.duration_formula = 3;
    dot.duration_cap = 6;
    CHECK(projectile_style(dot).form == ProjectileForm::None);
    CHECK(projectile_style(nuke("Fire Flux", kTargetAECaster, 2)).form == ProjectileForm::None);
    CHECK(projectile_style(nuke("Lifetap", kTargetTap, 1)).form == ProjectileForm::None);
}

TEST_CASE("a projectile the server does not throw is thrown only for a spell that wants one") {
    SpellProjectiles p;
    auto w = world();
    p.set_wanted([](std::uint32_t spell) { return spell == 78; });
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    p.own_cast(77, style, 1, 2, 0.0, 1.0);                // not wanted: no bolt waits for the cast
    CHECK(p.landed(77, style, 3, 2, 0.0, 80.0f) == 0.0); // nor leaves at another's landing; the impact plays at once
    CHECK(p.landed(79, thrown(ProjectileForm::Rain, SpellElement::Fire), 3, 2, 0.0, 80.0f) == 0.0);
    CHECK(p.projectiles().empty());
    CHECK(p.landed(78, style, 3, 2, 0.0, 80.0f) > 0.0);   // wanted (a missile look to fly)
    p.own_cast(78, style, 1, 2, 0.0, 1.0);
    CHECK(p.projectiles().size() == 2);
    // A bolt spell the server throws follows its missile, wanted or not.
    auto server = projectile_style(nuke("Bolt of Flame", kTargetOptional, 2));
    p.cast_begun(80, server, 4, 0.0);
    CHECK(p.follow_missile(5, 4, 2, 0.1));
    run(p, 0.1, 0.2, w);
}

TEST_CASE("the player's bolt leaves in time to arrive as the cast ends, and bursts on the landing") {
    SpellProjectiles p;
    auto w = world();
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    p.own_cast(77, style, 1, 2, 0.0, 2.0);
    run(p, 0.0, 1.0, w);
    REQUIRE(p.projectiles().size() == 1);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Waiting);
    run(p, 1.0 + 1.0 / 60.0, 1.9, w);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Flying);
    CHECK(p.projectiles()[0].head.x > 0.0f);
    run(p, 1.9 + 1.0 / 60.0, 2.05, w);
    // There before the server's word: it waits.
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Holding);
    CHECK(p.landed(77, style, 1, 2, 2.05) == 0.0);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Burst);
    CHECK_FALSE(p.sparks().empty());
    run(p, 2.06, 3.5, w);
    CHECK(p.projectiles().empty());
}

TEST_CASE("an interrupted cast's bolt never leaves; one that never lands fizzles") {
    SpellProjectiles p;
    auto w = world();
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    p.own_cast(77, style, 1, 2, 0.0, 3.0);
    run(p, 0.0, 0.5, w);
    p.own_cast_ended(1, 0.5);
    CHECK(p.projectiles().empty());

    p.own_cast(77, style, 1, 2, 10.0, 1.0);
    run(p, 10.0, 11.0 + SpellProjectiles::kHold + 0.05, w);
    REQUIRE(p.projectiles().size() == 1);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Fizzle);
    run(p, 11.8, 12.5, w);
    CHECK(p.projectiles().empty());
}

TEST_CASE("another's bolt leaves on the landing, and the impact waits for it") {
    SpellProjectiles p;
    auto w = world();
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    double wait = p.landed(77, style, 1, 2, 0.0, 80.0f);
    CHECK(wait == doctest::Approx(80.0 / SpellProjectiles::kBoltSpeed));
    run(p, 0.0, wait - 0.05, w);
    REQUIRE(p.projectiles().size() == 1);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Flying);
    run(p, wait - 0.05 + 1.0 / 60.0, wait + 0.05, w);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Burst);
    CHECK(p.projectiles()[0].head.x == doctest::Approx(80.0f).epsilon(0.02));
}

TEST_CASE("each projectile has its own id; a hidden one sheds nothing and is neither drawn nor lit") {
    SpellProjectiles p;
    auto w = world();
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    const double wait = p.landed(77, style, 1, 2, 0.0, 80.0f);
    p.landed(78, style, 1, 2, 0.0, 80.0f);
    REQUIRE(p.projectiles().size() == 2);
    CHECK(p.projectiles()[0].id != 0);
    CHECK(p.projectiles()[0].id != p.projectiles()[1].id);
    // The second shown, the first hidden (an extension's look flies in its place).
    const std::uint32_t hidden = p.projectiles()[0].id;
    p.hide(hidden);
    p.hide(9999); // no such one: nothing
    run(p, 0.0, wait - 0.05, w);
    REQUIRE(p.projectiles().size() == 2);
    CHECK(p.projectiles()[0].hidden);
    CHECK_FALSE(p.projectiles()[1].hidden);
    std::vector<hailstone::render::SpellFxPiece> pieces, shown;
    hailstone::app::projectile_pieces(p, wait - 0.05, pieces);
    CHECK_FALSE(pieces.empty());
    CHECK(hailstone::app::projectile_lights(p, wait - 0.05, 8).size() == 1); // the second's alone
    // Alone, the hidden one draws nothing and sheds no sparks, in flight or as it bursts.
    SpellProjectiles alone;
    alone.landed(77, style, 1, 2, 0.0, 80.0f);
    alone.hide(alone.projectiles()[0].id);
    run(alone, 0.0, wait + 0.1, w);
    REQUIRE(alone.projectiles().size() == 1);
    CHECK(alone.projectiles()[0].phase == Projectile::Phase::Burst);
    CHECK(alone.sparks().empty());
    hailstone::app::projectile_pieces(alone, wait + 0.1, shown);
    CHECK(shown.empty());
    CHECK(hailstone::app::projectile_lights(alone, wait + 0.1, 8).empty());
}

TEST_CASE("another's bolt whose caster is gone before it leaves is dropped, not kept until the next zone") {
    SpellProjectiles p;
    auto w = world();
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    double wait = p.landed(77, style, 9, 2, 0.0, 80.0f); // spawn 9 has no hands: not in the world
    run(p, 0.0, wait, w);
    REQUIRE(p.projectiles().size() == 1);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Waiting);
    run(p, wait, wait + SpellProjectiles::kHold + 0.05, w);
    CHECK(p.projectiles().empty());
}

TEST_CASE("a comet falls onto its target's foot; a rain drops three") {
    SpellProjectiles p;
    auto w = world();
    auto comet = thrown(ProjectileForm::Comet, SpellElement::Cold);
    double wait = p.landed(78, comet, 1, 2, 0.0, 80.0f);
    CHECK(wait == doctest::Approx(SpellProjectiles::kCometFall));
    run(p, 0.0, 0.2, w);
    REQUIRE(p.projectiles().size() == 1);
    CHECK(p.projectiles()[0].head.z > 20.0f);
    run(p, 0.2 + 1.0 / 60.0, wait + 0.05, w);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Burst);
    CHECK(p.projectiles()[0].head.z == doctest::Approx(0.0f).epsilon(0.05));

    SpellProjectiles r;
    r.landed(79, thrown(ProjectileForm::Rain, SpellElement::Fire), 1, 2, 0.0, 80.0f);
    CHECK(r.projectiles().size() == 3);
}

TEST_CASE("a followed missile that disappears before its first sample leaves no flash at the origin") {
    SpellProjectiles p;
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    style.server_missile = true;
    p.cast_begun(80, style, 1, 5000.0);
    REQUIRE(p.follow_missile(5, 1, 2, 5000.0));
    auto check_empty = [&] {
        std::vector<hailstone::render::SpellFxPiece> pieces;
        hailstone::app::projectile_pieces(p, 5000.0, pieces);
        CHECK(pieces.empty());
        CHECK(hailstone::app::projectile_lights(p, 5000.0, 8).empty());
        CHECK(p.sparks().empty());
    };
    CHECK(p.follows(5));
    check_empty();
    auto w = world();
    w.missile = [](std::uint32_t) -> std::optional<glm::vec3> { return std::nullopt; };
    p.update(5000.0, w);
    CHECK_FALSE(p.follows(5));
    CHECK(p.projectiles().empty());
    check_empty();
}

TEST_CASE("a followed bolt starts emitting at launch regardless of clock origin and can hit the origin") {
    for (double start : {0.0, 5000.0}) {
        SpellProjectiles p;
        auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
        style.server_missile = true;
        p.cast_begun(80, style, 1, start);
        REQUIRE(p.follow_missile(5, 1, 2, start));
        auto w = world();
        w.missile = [](std::uint32_t) { return glm::vec3(0.0f); };
        p.update(start, w);
        CHECK(p.sparks().size() == 1);
        CHECK(hailstone::app::projectile_lights(p, start, 8).size() == 1);
        w.missile = {};
        p.update(start + 0.1, w);
        REQUIRE(p.projectiles().size() == 1);
        CHECK(p.projectiles().front().phase == Projectile::Phase::Burst);
        CHECK(p.projectiles().front().head == glm::vec3(0.0f));
    }
}

TEST_CASE("a replacement resolved after the update takes away only its own projectile's sparks") {
    SpellProjectiles p;
    const auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    p.landed(77, style, 1, 2, 0.0, 80.0f);
    p.landed(78, style, 1, 2, 0.0, 80.0f);
    p.update(0.0, world());
    REQUIRE(p.projectiles().size() == 2);
    REQUIRE(p.sparks().size() == 2);
    p.hide(p.projectiles()[0].id);
    REQUIRE(p.sparks().size() == 1);
    CHECK(p.sparks().front().projectile == p.projectiles()[1].id);
    CHECK(hailstone::app::projectile_lights(p, 0.0, 8).size() == 1);
    p.hide(p.projectiles()[1].id);
    p.update(0.1, world());
    CHECK(p.sparks().empty());
    std::vector<hailstone::render::SpellFxPiece> pieces;
    hailstone::app::projectile_pieces(p, 0.1, pieces);
    CHECK(pieces.empty());
}

TEST_CASE("a server-flown bolt follows its missile and bursts where it ends") {
    SpellProjectiles p;
    auto style = projectile_style(nuke("Bolt of Flame", kTargetOptional, 2));
    p.cast_begun(80, style, 1, 0.0);
    // No own-cast projectile for it: the server's missile shows the flight.
    p.own_cast(80, style, 1, 2, 0.0, 2.0);
    CHECK(p.projectiles().empty());
    CHECK(p.follow_missile(5, 1, 2, 2.0));
    CHECK(p.follows(5));
    glm::vec3 at(10, 0, 4);
    bool flying = true;
    auto w = world();
    w.missile = [&](std::uint32_t serial) -> std::optional<glm::vec3> {
        if (serial == 5 && flying) return at;
        return std::nullopt;
    };
    p.update(2.0, w);
    CHECK(p.projectiles()[0].head.x == doctest::Approx(10.0f));
    at = {50, 0, 4};
    p.update(2.1, w);
    flying = false;
    p.update(2.2, w);
    CHECK(p.projectiles()[0].phase == Projectile::Phase::Burst);
    CHECK(p.projectiles()[0].head.x == doctest::Approx(50.0f));
    CHECK(p.landed(80, style, 1, 2, 2.2) == 0.0);
    // Another's missile with no remembered cast of a server-flown spell is not followed.
    CHECK_FALSE(p.follow_missile(6, 9, 2, 2.2));
}

TEST_CASE("a bolt near the camera gets the last light ahead of an equally bright distant bolt") {
    SpellProjectiles projectiles;
    auto style = thrown(ProjectileForm::Bolt, SpellElement::Fire);
    style.server_missile = true;
    for (std::uint32_t id : {1u, 2u}) {
        projectiles.cast_begun(80, style, id, 0);
        REQUIRE(projectiles.follow_missile(id, id, 3, 2));
    }
    ProjectileWorld w;
    w.missile = [](std::uint32_t id) { return glm::vec3(id == 1 ? 200 : 10, 0, 4); };
    projectiles.update(2, w);
    auto lights = hailstone::app::projectile_lights(projectiles, 2, 1, glm::vec3(0));
    REQUIRE(lights.size() == 1);
    CHECK(lights.front().position.x == 10.0f);
}

TEST_CASE("projectiles: a distance or time that is not a number gives the shortest flight, not a NaN") {
    ProjectileStyle style;
    CHECK(SpellProjectiles::bolt_flight(style, std::nanf("")) == SpellProjectiles::kMinFlight);
    CHECK(SpellProjectiles::bolt_flight(style, INFINITY) == SpellProjectiles::kMaxFlight);
    Projectile p;
    p.launch_at = 1.0;
    p.arrive_at = std::nan("");
    CHECK(SpellProjectiles::flight(p, 1.5) == 1.0f);
    p.arrive_at = 2.0;
    CHECK(SpellProjectiles::flight(p, std::nan("")) == 1.0f);
    CHECK(SpellProjectiles::flight(p, 1.5) == doctest::Approx(0.5f));
}
