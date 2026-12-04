// The game work the paced HUD moved out of drawing (app/client_app_ui.cpp update_in_game_ui), which runs every game
// frame whether or not the HUD is painted: SocialUi::update (the invitations' timers, the raid window opening for an
// invitation) and SpellUi's book toggle.
#include <doctest/doctest.h>

#include <chrono>
#include <string>

#include "app/social_ui.h"
#include "app/spell_ui.h"
#include "mock_server/harness.h"
#include "net/social_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;
using namespace std::chrono_literals;

namespace {

void raid_invite(GameConnection& conn, const std::string& leader) {
    RaidUpdate update;
    update.general.action = kRaidInviteSent;
    update.general.player_name = "Gennro";
    update.general.leader_name = leader;
    conn.receive_zone_packet_for_test(encode_raid_update(update));
}

void guild_invite(GameConnection& conn) {
    GuildCommand invite;
    invite.other_name = "Gennro";
    invite.my_name = "Recruiter";
    invite.guild_id = 5;
    invite.rank = 8;
    conn.receive_zone_packet_for_test(encode_guild_invite(invite));
}

} // namespace

TEST_CASE("SocialUi::update: a raid invitation opens the raid window once, without a draw") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    app::SocialUi social;
    const auto t0 = std::chrono::steady_clock::time_point{} + 1h;
    social.update(conn, t0);
    CHECK_FALSE(social.raid_open());

    raid_invite(conn, "Leader");
    REQUIRE(conn.raid().inviter == "Leader");
    social.update(conn, t0 + 100ms);
    CHECK(social.raid_open());
    // Closed by the player while the same invitation waits: it stays closed.
    social.toggle_raid();
    social.update(conn, t0 + 200ms);
    CHECK_FALSE(social.raid_open());
}

TEST_CASE("SocialUi::update: a guild invitation lapses after 10 s, and testing accepts after 2 s") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto t0 = std::chrono::steady_clock::time_point{} + 1h;

    SUBCASE("declined after 10 s") {
        app::SocialUi social;
        guild_invite(conn);
        REQUIRE(conn.guild().inviter == "Recruiter");
        social.update(conn, t0);
        social.update(conn, t0 + 9s);
        CHECK(conn.guild().inviter == "Recruiter");
        social.update(conn, t0 + 11s);
        CHECK(conn.guild().inviter.empty());
    }
    SUBCASE("--auto-accept: accepted after 2 s") {
        app::SocialUi social;
        social.set_testing(true);
        guild_invite(conn);
        social.update(conn, t0);
        social.update(conn, t0 + 1s);
        CHECK(conn.guild().inviter == "Recruiter");
        social.update(conn, t0 + 3s);
        CHECK(conn.guild().inviter.empty());
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::GuildInviteAccept) == 1; }));
        for (const auto& p : rig.server.zone_log)
            if (from_wire(p.opcode) == Op::GuildInviteAccept) {
                const auto accept = decode_guild_invite_accept(p);
                REQUIRE(accept);
                CHECK(accept->response == 8); // the rank offered: accepted
            }
    }
}

TEST_CASE("SpellUi: the book toggle opens and closes the book without a draw") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    REQUIRE(conn.profile());
    PlayerProfile caster = *conn.profile();
    caster.class_ = 2; // a cleric: the mock's warrior has no book
    conn.set_profile_for_test(caster);
    REQUIRE_FALSE(conn.spell_book_open());
    CHECK_FALSE(app::SpellUi::apply_book_toggle(conn, false));
    CHECK_FALSE(conn.spell_book_open());
    CHECK(app::SpellUi::apply_book_toggle(conn, true));
    CHECK(conn.spell_book_open());
    CHECK_FALSE(app::SpellUi::apply_book_toggle(conn, false)); // nothing pending: left open
    CHECK(conn.spell_book_open());
    CHECK(app::SpellUi::apply_book_toggle(conn, true));
    CHECK_FALSE(conn.spell_book_open());
}
