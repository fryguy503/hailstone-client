// An animation pack's choices for a spawn, the same for both renderers (render/actor_packs.h): what its rules read
// (the weapon style, combat), and which of a slot's set each play is.
#include <doctest/doctest.h>

#include <string>

#include "game/appearance.h"
#include "game/world_state.h"
#include "net/player_packets.h"
#include "render/actor_packs.h"

using namespace hailstone;

TEST_CASE("Animation packs: a spawn's weapon style and combat, as the rules read them") {
    game::Spawn s;
    s.class_id = 1;
    auto style = [&] { return render::spawn_pack_state(s).style; };
    CHECK(style() == assets::kPackStyleNone); // empty hands
    s.appearance.material[game::kSlotPrimary] = 1;
    CHECK(style() == assets::kPackStyle2H); // a primary alone: taken as two-handed
    s.appearance.material[game::kSlotSecondary] = 2;
    CHECK(style() == assets::kPackStyleDW); // both hands
    s.appearance.material[game::kSlotSecondary] = 200; // a stock shield model
    CHECK(style() == assets::kPackStyleSH);
    s.player_state = net::kPlayerStateInstrument;
    CHECK(style() == assets::kPackStyleNone); // playing an instrument
    s.player_state = 0x4; // aggressive
    CHECK(render::spawn_pack_state(s).combat);
    CHECK(render::spawn_pack_state(s).class_id == 1);
    s.player_state = 0;
    CHECK_FALSE(render::spawn_pack_state(s).combat);
}

TEST_CASE("Animation packs: a slot's set chosen once a play, the same however often asked; with its own generator") {
    render::SpawnPackPlays plays(7u); // (its own generator: as each actor of the Direct3D 12 renderer has)
    assets::PackSet empty;
    CHECK(plays.choose("C01", empty) == nullptr);

    assets::PackSet seq;
    seq.single_mode = assets::PackSet::Mode::Sequence;
    seq.single = {"a", "b", "c"};
    plays.set_play(1);
    REQUIRE(plays.choose("C01", seq));
    CHECK(*plays.choose("C01", seq) == "a");
    CHECK(*plays.choose("C01", seq) == "a"); // the same play: the same
    plays.set_play(2);
    CHECK(*plays.choose("C01", seq) == "b");
    plays.set_play(3);
    CHECK(*plays.choose("C01", seq) == "c");
    plays.set_play(4);
    CHECK(*plays.choose("C01", seq) == "a");
    CHECK(*plays.choose("C02", seq) == "a"); // each slot keeps its own count

    assets::PackSet pick;
    pick.single_mode = assets::PackSet::Mode::Pick;
    pick.single = {"x", "y", "z"};
    plays.set_play(5);
    const std::string first = *plays.choose("D01", pick);
    for (int i = 0; i < 5; ++i) CHECK(*plays.choose("D01", pick) == first);

    assets::PackSet one;
    one.single = {"only", "never"};
    CHECK(*plays.choose("E01", one) == "only");
}
