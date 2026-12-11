#include <doctest/doctest.h>

#include <algorithm>

#include "core/byte_io.h"
#include "game/mechanics/character.h"
#include "game/mechanics/sheet_builder.h"
#include "game/mechanics/tables.h"
#include "mock_server/harness.h"
#include "net/mercenary_support_packets.h"
#include "net/tribute_packets.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

auto packet_count(const Rig& rig, std::uint16_t opcode) {
    return std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(),
                         [=](const net::AppPacket& p) { return p.opcode == opcode; });
}

const net::AppPacket& last_packet(const Rig& rig, std::uint16_t opcode) {
    const auto& log = rig.server.zone_log;
    auto packet = std::find_if(log.rbegin(), log.rend(), [=](const net::AppPacket& p) { return p.opcode == opcode; });
    REQUIRE(packet != log.rend());
    return *packet;
}

net::AppPacket merc_offer(std::uint32_t sender, std::uint32_t recipient) {
    ByteWriter w;
    w.le(sender);
    w.le(recipient);
    w.le<std::uint32_t>(41);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(0x11223344);
    w.le<std::uint32_t>(0x55667788);
    w.le<std::uint32_t>(0);
    return {net::kOpMercOffer, w.take()};
}

net::AppPacket personal_snapshot(bool active) {
    ByteWriter w;
    w.le<std::uint32_t>(active ? 1 : 0);
    w.le<std::uint32_t>(501);
    for (std::size_t i = 1; i < net::kPersonalTrophySlots; ++i) w.le(net::kTributeNone);
    w.le<std::uint32_t>(1);
    w.zeros(36);
    return {net::kOpTrophyTributeUpdate, w.take()};
}

net::AppPacket guild_snapshot(std::uint32_t id, bool active = false) {
    ByteWriter w;
    w.le(id);
    w.le<std::uint32_t>(600);
    w.le<std::uint32_t>(120'000);
    w.le<std::uint8_t>(active ? 1 : 0);
    w.zeros(7);
    w.le<std::uint32_t>(701);
    for (std::size_t i = 1; i < net::kGuildTrophySlots; ++i) w.le(net::kTributeNone);
    w.zeros(16);
    return {net::kOpGuildTrophyActive, w.take()};
}

} // namespace

TEST_CASE("mercenary notices and transfers use the current recipient and echo an explicit choice") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    const auto me = c.world().player_id;
    constexpr std::uint32_t sender = 202;
    auto other = *c.world().player();
    other.id = sender;
    other.name = "MercenaryOwner";
    c.world_for_test().spawns[sender] = std::move(other);

    ByteWriter notice;
    notice.zeros(8);
    notice.fixed_string("Mercenary notice", 17);
    rig.server.zone.send_reliable({net::kOpMercNotice, notice.take()});
    REQUIRE(rig.until([&] { return has_line(rig.chat(), "Mercenary notice."); }));

    const auto offer = merc_offer(sender, me);
    rig.server.zone.send_reliable(merc_offer(sender, me + 1));
    rig.run_for(40ms);
    CHECK_FALSE(c.confirmation());
    rig.server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    CHECK(c.confirmation()->text.find("MercenaryOwner") != std::string::npos);
    c.answer_confirmation(false);
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpMercOfferReply) == 1; }));
    const auto& declined = last_packet(rig, net::kOpMercOfferReply);
    REQUIRE(net::decode_merc_offer(declined));
    CHECK(net::decode_merc_offer(declined)->result == 1);
    CHECK(std::equal(declined.data.begin(), declined.data.begin() + 24, offer.data.begin()));

    rig.server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    c.answer_confirmation(true);
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpMercOfferReply) == 2; }));
    CHECK(last_packet(rig, net::kOpMercOfferReply).data == offer.data);
    auto result = offer;
    result.opcode = net::kOpMercOfferReply;
    rig.server.zone.send_reliable(result);
    REQUIRE(rig.until([&] { return has_line(rig.chat(), "Your mercenary has been transferred to Gennro!"); }));

    // Merc_HandleTransferResult's order (the jump table at 0x565718); the recipient by name, "your target" when
    // its spawn is unknown, and result 7 with no name.
    auto outcome = [&](std::uint32_t code, std::uint32_t recipient) {
        net::AppPacket r = merc_offer(me, recipient);
        r.opcode = net::kOpMercOfferReply;
        r.data[24] = static_cast<std::byte>(code);
        rig.server.zone.send_reliable(r);
    };
    outcome(2, sender);
    REQUIRE(rig.until([&] {
        return has_line(rig.chat(), "MercenaryOwner must be in your group to perform a mercenary transfer!");
    }));
    outcome(3, sender);
    REQUIRE(rig.until([&] {
        return has_line(rig.chat(),
                        "You can not transfer a mercenary to MercenaryOwner, because they already have the maximum number!");
    }));
    outcome(5, 9999);
    REQUIRE(rig.until([&] {
        return has_line(rig.chat(),
                        "You can not transfer a mercenary to your target, because they do not meet the requirements!");
    }));
    outcome(7, sender);
    REQUIRE(rig.until([&] {
        return has_line(rig.chat(), "You can not transfer a mercenary until both parties are in fast regeneration mode.");
    }));

    rig.server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    ++c.world_for_test().spawns[sender].incarnation;
    c.answer_confirmation(true);
    rig.run_for(40ms);
    CHECK(packet_count(rig, net::kOpMercOfferReply) == 2);
}

TEST_CASE("mercenary upgrade and dismissal use separate explicit confirmations") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    ByteWriter w;
    w.le<std::uint32_t>(100);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(20);
    w.le<std::uint32_t>(30);
    w.le<std::uint32_t>(0xffffffff);
    w.zeros(100);
    const net::AppPacket offer{net::kOpMercUpgradePrompt, w.take()};

    rig.server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    CHECK(c.confirmation()->text.find("level 20 to level 30") != std::string::npos);
    c.answer_confirmation(false);
    REQUIRE(c.confirmation());
    CHECK(c.confirmation()->text.starts_with("Dismiss"));
    c.answer_confirmation(false);
    CHECK_FALSE(c.confirmation());
    rig.run_for(40ms);
    CHECK(packet_count(rig, net::kOpMercUpgradeReply) == 0);

    rig.server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    c.answer_confirmation(true);
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpMercUpgradeReply) == 1; }));
    CHECK(last_packet(rig, net::kOpMercUpgradeReply).data[16] == std::byte{0});

    rig.server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    c.answer_confirmation(false);
    c.answer_confirmation(true);
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpMercUpgradeReply) == 2; }));
    CHECK(last_packet(rig, net::kOpMercUpgradeReply).data[16] == std::byte{1});
}

TEST_CASE("personal trophies keep server authority over slot writes, activation, timers and resets") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    CHECK_FALSE(c.toggle_trophy_tribute(false));

    rig.server.zone.send_reliable(personal_snapshot(true));
    ByteWriter timer;
    timer.le<std::uint32_t>(120'000);
    rig.server.zone.send_reliable({net::kOpTrophyTributeTimer, timer.take()});
    REQUIRE(rig.until([&] { return c.trophy_tribute().personal_timer_ms == 120'000; }));
    CHECK(c.trophy_tribute().personal.active);
    CHECK(c.trophy_tribute().personal.benefits.front().id == 501);
    CHECK(c.trophy_tribute().time_left(false, c.trophy_tribute().personal_timer_at + 125'000) == 0);
    CHECK_FALSE(c.set_trophy_benefit(0, {}));
    REQUIRE(c.toggle_trophy_tribute(false));
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpTrophyTributeToggle) == 1; }));
    CHECK(c.trophy_tribute().personal.active);

    rig.server.zone.send_reliable(personal_snapshot(false));
    REQUIRE(rig.until([&] { return !c.trophy_tribute().personal.active; }));
    CHECK_FALSE(c.set_trophy_benefit(10, {}));
    REQUIRE(c.set_trophy_benefit(0, {}));
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpTrophyTributeSlot) == 1; }));
    const net::AppPacket remove = last_packet(rig, net::kOpTrophyTributeSlot);
    REQUIRE(net::decode_trophy_slot(remove));
    CHECK(net::decode_trophy_slot(remove)->benefit.id == net::kTributeNone);
    CHECK(c.trophy_tribute().personal.benefits.front().id == 501);
    rig.server.zone.send_reliable(remove);
    REQUIRE(rig.until([&] { return !c.trophy_tribute().personal.benefits.front().present(); }));

    rig.server.zone.send_reliable(personal_snapshot(true));
    REQUIRE(rig.until([&] { return c.trophy_tribute().personal.active; }));
    rig.server.zone.send_reliable(net::AppPacket(net::kOpTrophyTributeReset));
    REQUIRE(rig.until([&] { return !c.trophy_tribute().personal.active; }));
    CHECK_FALSE(c.trophy_tribute().personal.benefits.front().present());
    CHECK(c.trophy_tribute().personal_timer_ms == 0);
}

TEST_CASE("guild trophy edits require current guild, matching permission and server lock") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    const auto me = static_cast<std::uint16_t>(c.world().player_id);
    rig.server.zone.send_reliable(net::encode(net::SpawnAppearance{me, 22, 3}));
    rig.server.zone.send_reliable(net::encode(net::SpawnAppearance{me, 23, 5}));
    REQUIRE(rig.until([&] { return c.guild().guild_id == 3 && c.guild().rank == 5; }));
    rig.server.zone.send_reliable(guild_snapshot(3));
    ByteWriter catalog;
    catalog.le<std::uint32_t>(3);
    catalog.le<std::uint32_t>(1);
    catalog.le<std::uint32_t>(702);
    rig.server.zone.send_reliable({net::kOpGuildTrophyCatalog, catalog.take()});
    REQUIRE(rig.until([&] { return c.trophy_tribute().guild_known && c.trophy_tribute().guild_catalog.ids.size() == 1; }));
    CHECK_FALSE(c.edit_guild_trophy_tribute(true));
    CHECK_FALSE(c.toggle_trophy_tribute(true));

    rig.server.zone.send_reliable(net::encode_guild_rank_permission(5, 25, true));
    REQUIRE(rig.until([&] { return c.can_edit_trophy_tribute(); }));
    REQUIRE(c.edit_guild_trophy_tribute(true));
    auto draft = c.trophy_tribute().guild.benefits;
    draft.front() = {702, 0};
    CHECK_FALSE(c.save_guild_trophy_tribute(draft));
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpGuildTrophyEdit) == 1; }));
    rig.server.zone.send_reliable({net::kOpGuildTrophyEdit, {std::byte{1}}});
    REQUIRE(rig.until([&] { return c.trophy_tribute().guild_editing; }));
    REQUIRE(c.save_guild_trophy_tribute(draft));
    CHECK_FALSE(c.save_guild_trophy_tribute(draft));
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpGuildTrophySave) == 1; }));
    const auto& save = last_packet(rig, net::kOpGuildTrophySave);
    REQUIRE(save.data.size() == 68);
    ByteReader r(save.data);
    r.skip(20);
    CHECK(r.le<std::uint32_t>() == 702);
    CHECK(c.trophy_tribute().guild.benefits.front().id == 701);

    auto master = *c.world().player();
    master.id = 77;
    master.is_npc = true;
    master.class_id = 64;
    c.world_for_test().spawns[master.id] = master;
    auto open = net::encode(net::StartTribute{me, master.id, 1});
    open.opcode = net::to_wire(net::Op::OpenGuildTributeMaster);
    rig.server.zone.send_reliable(open);
    REQUIRE(rig.until([&] { return c.guild_tribute().master_id == master.id; }));
    CHECK(packet_count(rig, net::kOpEndGuildTributeMaster) == 0);
    c.close_guild_tribute_master();
    REQUIRE(rig.until([&] { return packet_count(rig, net::kOpEndGuildTributeMaster) == 1; }));
    ByteReader release(last_packet(rig, net::kOpEndGuildTributeMaster).data);
    CHECK(release.le<std::uint32_t>() == me);
    CHECK(release.le<std::uint32_t>() == master.id);
    CHECK(release.le<std::uint32_t>() == 0);

    rig.server.zone.send_reliable(net::encode(net::SpawnAppearance{me, 22, 4}));
    REQUIRE(rig.until([&] { return c.guild().guild_id == 4; }));
    CHECK_FALSE(c.trophy_tribute().guild_known);
    CHECK_FALSE(c.trophy_tribute().guild_editing);
    CHECK(c.trophy_tribute().guild_catalog.ids.empty());
}

TEST_CASE("received trophy tribute items affect stats only for active selected slots") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    REQUIRE(c.profile());
    const auto me = static_cast<std::uint16_t>(c.world().player_id);
    c.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{me, 22, 3}));
    REQUIRE(c.guild().guild_id == 3);

    const game::mechanics::GameTables tables;
    const auto strength = [&] {
        const auto sheet = game::mechanics::build_sheet(*c.profile(), c.inventory(), c.spell_state(), c.live_state());
        game::mechanics::Character character(sheet, tables, {});
        character.process_all_stats();
        return character.stats().stats.str;
    };
    const auto receive = [&](std::int16_t type, std::int16_t slot, std::int8_t bonus) {
        auto item = make_item(static_cast<std::uint32_t>(20'000 + type * 10 + slot), "Trophy effect", slot);
        const net::ItemSlot at{type, slot, -1, -1};
        item.slot = at;
        item.astr = bonus;
        net::ItemPacket packet;
        packet.type = type == net::kInvGuildTrophyTribute ? 109u : 108u;
        packet.item = std::move(item);
        c.receive_zone_packet_for_test(net::encode_item_packet(false, packet));
        REQUIRE(c.inventory().at(at));
    };

    const auto base = strength();
    receive(net::kInvTrophyTribute, 0, 11);
    receive(net::kInvGuildTrophyTribute, 0, 13);
    CHECK(strength() == base);

    c.receive_zone_packet_for_test(personal_snapshot(true));
    c.receive_zone_packet_for_test(guild_snapshot(3, true));
    CHECK(strength() == base);
    receive(net::kInvTrophyTribute, 0, 11);
    receive(net::kInvGuildTrophyTribute, 0, 13);
    receive(net::kInvTrophyTribute, 1, 80);
    receive(net::kInvGuildTrophyTribute, 1, 80);
    CHECK(strength() == base + 24);

    c.receive_zone_packet_for_test(net::encode(net::GuildTributeOpt{c.character_name(), false, false}));
    receive(net::kInvGuildTrophyTribute, 0, 13);
    CHECK(strength() == base + 11);

    c.receive_zone_packet_for_test(personal_snapshot(false));
    c.receive_zone_packet_for_test(guild_snapshot(3));
    receive(net::kInvTrophyTribute, 0, 11);
    receive(net::kInvGuildTrophyTribute, 0, 13);
    CHECK(strength() == base);
}

TEST_CASE("trophy and mercenary decoders reject truncated packets and out of range slot references") {
    auto snapshot = personal_snapshot(true);
    snapshot.data.pop_back();
    CHECK_FALSE(net::decode_personal_trophies(snapshot));
    CHECK_FALSE(net::decode_trophy_slot(net::encode_trophy_slot({10, {}})));
    CHECK_FALSE(net::decode_guild_trophy_edit(net::AppPacket(net::kOpGuildTrophyEdit)));
    auto guild = guild_snapshot(3);
    guild.data.pop_back();
    CHECK_FALSE(net::decode_guild_trophies(guild));

    ByteWriter catalog;
    catalog.le<std::uint32_t>(3);
    catalog.le<std::uint32_t>(0xffffffff);
    CHECK_FALSE(net::decode_guild_trophy_catalog({net::kOpGuildTrophyCatalog, catalog.take()}));
    auto offer = merc_offer(202, 203);
    offer.data.pop_back();
    CHECK_FALSE(net::encode_merc_offer_reply(offer, true));
    CHECK_FALSE(net::decode_merc_notice({net::kOpMercNotice, std::vector<std::byte>(9, std::byte{1})}));
}
