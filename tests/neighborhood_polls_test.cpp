#include <doctest/doctest.h>

#include <algorithm>
#include <string_view>

#include "app/lua_ui_windows.h"
#include "core/byte_io.h"
#include "mock_server/harness.h"
#include "net/neighborhood_poll_packets.h"

namespace {

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

void poll_text(ByteWriter& w, std::string_view text) {
    w.le<std::uint32_t>(static_cast<std::uint32_t>(text.size()));
    w.bytes(std::as_bytes(std::span(text.data(), text.size())));
}

AppPacket poll_catalog(std::uint16_t opcode, NeighborhoodPollStatus status, bool hide_results = false) {
    ByteWriter w;
    w.le<std::uint16_t>(1);
    w.le<std::uint32_t>(18);
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(3);
    poll_text(w, "Choose a neighborhood name");
    w.zeros(8);
    w.le(static_cast<std::uint32_t>(status));
    w.zeros(4);
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(27);
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(101);
    w.le<std::uint32_t>(1);
    w.le<std::uint32_t>(2);
    poll_text(w, "");
    w.le<std::uint8_t>(hide_results ? 1 : 0);
    w.le<std::uint8_t>(1);
    return AppPacket(opcode, w.take());
}

AppPacket poll_labels() {
    ByteWriter w;
    w.le<std::uint16_t>(2);
    w.le<std::uint32_t>(27);
    poll_text(w, "Harbor");
    w.le<std::uint32_t>(101);
    poll_text(w, "Commons");
    return AppPacket(kOpNeighborhoodPollLabels, w.take());
}

AppPacket poll_eligibility(bool may_vote) {
    ByteWriter w;
    w.le<std::uint32_t>(1);
    w.le<std::uint32_t>(18);
    w.le<std::uint8_t>(may_vote ? 1 : 0);
    return AppPacket(kOpNeighborhoodPollEligibility, w.take());
}

AppPacket poll_receipt(std::uint32_t response, bool active) {
    ByteWriter w;
    w.le<std::uint16_t>(1);
    w.le<std::uint32_t>(18);
    w.le<std::uint32_t>(330);
    w.le(response);
    poll_text(w, "");
    w.le<std::uint8_t>(active ? 1 : 0);
    return AppPacket(kOpNeighborhoodPollVoteReceipt, w.take());
}

AppPacket poll_results() {
    ByteWriter w;
    w.le<std::uint16_t>(1);
    w.le<std::uint32_t>(18);
    w.le<std::uint32_t>(1);
    w.le<std::uint32_t>(101);
    poll_text(w, "Commons");
    w.le<std::uint32_t>(31);
    w.le<std::uint32_t>(55);
    return AppPacket(kOpNeighborhoodPollResults, w.take());
}

const AppPacket* last_vote(const MockEqServer& server) {
    const auto packet = std::ranges::find(server.zone_log.rbegin(), server.zone_log.rend(),
                                          kOpNeighborhoodPollVote, &AppPacket::opcode);
    return packet == server.zone_log.rend() ? nullptr : &*packet;
}

std::size_t vote_count(const MockEqServer& server) {
    return static_cast<std::size_t>(std::ranges::count(server.zone_log, kOpNeighborhoodPollVote, &AppPacket::opcode));
}

} // namespace

TEST_CASE("neighborhood poll decoders require bounded complete records") {
    const auto full_catalog = poll_catalog(kOpNeighborhoodPollCatalog, NeighborhoodPollStatus::Open);
    const auto decoded = decode_neighborhood_poll_catalog(full_catalog);
    REQUIRE(decoded);
    REQUIRE(decoded->size() == 1);
    CHECK(decoded->at(0).question == "Choose a neighborhood name");
    CHECK(decoded->at(0).choices.at(0).id == 101);
    CHECK(decoded->at(0).answer_limit == 2);

    const auto results = decode_neighborhood_poll_results(poll_results());
    REQUIRE(results);
    CHECK(results->at(0).choices.at(0).votes == 31);
    const auto receipts = decode_neighborhood_poll_vote_receipts(poll_receipt(27, true));
    REQUIRE(receipts);
    CHECK(receipts->at(0).response_id == 27);

    const auto check_truncation = [](const AppPacket& packet, auto decode) {
        REQUIRE(decode(packet));
        auto bad = packet;
        for (std::size_t n = bad.data.size(); n > 0; --n) {
            bad.data.pop_back();
            CHECK_FALSE(decode(bad));
        }
        bad = packet;
        bad.data.push_back(std::byte{0x00});
        CHECK_FALSE(decode(bad));
    };
    check_truncation(full_catalog, decode_neighborhood_poll_catalog);
    check_truncation(poll_results(), decode_neighborhood_poll_results);
    check_truncation(poll_receipt(27, true), decode_neighborhood_poll_vote_receipts);
    check_truncation(poll_labels(), decode_neighborhood_poll_labels);
    check_truncation(poll_eligibility(true), decode_neighborhood_poll_eligibility);
    check_truncation(AppPacket(kOpNeighborhoodPollEnabled, {std::byte{1}}), decode_neighborhood_poll_enabled);
}

TEST_CASE("neighborhood polls use server eligibility, receipts and results") {
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& polls = rig.conn.neighborhood_polls();
    auto& server = rig.server;
    server.zone.send_reliable(AppPacket(kOpNeighborhoodPollEnabled, {std::byte{1}}));
    server.zone.send_reliable(poll_catalog(kOpNeighborhoodPollCatalog, NeighborhoodPollStatus::Open));
    server.zone.send_reliable(poll_labels());
    server.zone.send_reliable(poll_eligibility(false));
    server.zone.send_reliable(AppPacket(kOpNeighborhoodPollVoteReceipt, {std::byte{0}, std::byte{0}}));
    REQUIRE(rig.until([&] { return polls.ready(); }));
    CHECK_FALSE(polls.popup_requested);
    CHECK_FALSE(rig.conn.vote_in_neighborhood_poll(18, 101, true));
    CHECK(vote_count(server) == 0);
    server.zone.send_reliable(poll_eligibility(true));
    REQUIRE(rig.until([&] { return polls.popup_requested; }));
    CHECK_FALSE(rig.conn.vote_in_neighborhood_poll(18, 999, true));

    app::UiHost host;
    host.conn = &rig.conn;
    std::vector<std::unique_ptr<app::StockWindow>> windows;
    app::add_neighborhood_poll_window(windows);
    REQUIRE(windows.size() == 1);
    auto& window = *windows.front();
    CHECK(window.shown(host));
    const auto* answers = window.list(host, "VW_ChoiceList");
    REQUIRE(answers);
    REQUIRE(answers->rows.size() == 2);
    CHECK(answers->rows[0].texts[0] == "Commons");
    REQUIRE(window.list_click(host, "VW_ChoiceList", 0, false, 0));
    REQUIRE(window.click(host, "VW_Submit_Button", "left", false));
    CHECK(rig.conn.neighborhood_poll_vote_pending(18));
    CHECK_FALSE(polls.has_vote(18, 101));
    CHECK_FALSE(rig.conn.vote_in_neighborhood_poll(18, 27, true));
    REQUIRE(rig.until([&] { return vote_count(server) == 1; }));
    const auto* first = last_vote(server);
    REQUIRE(first);
    ByteReader first_vote(first->data);
    CHECK(first_vote.le<std::uint32_t>() == 18);
    CHECK(first_vote.le<std::uint32_t>() == 101);
    CHECK(first_vote.le<std::uint8_t>() == 1);
    CHECK(first_vote.le<std::uint32_t>() == 0);
    CHECK(first_vote.empty());

    server.zone.send_reliable(poll_receipt(999, true));
    server.zone.send_reliable(poll_receipt(101, true));
    REQUIRE(rig.until([&] { return polls.has_vote(18, 101); }));
    CHECK_FALSE(polls.has_vote(18, 999));
    CHECK_FALSE(rig.conn.neighborhood_poll_vote_pending(18));
    REQUIRE(rig.conn.vote_in_neighborhood_poll(18, 27, true));
    REQUIRE(rig.until([&] { return vote_count(server) == 2; }));
    const auto* second = last_vote(server);
    REQUIRE(second);
    ByteReader second_vote(second->data);
    second_vote.skip(9);
    CHECK(second_vote.le<std::uint32_t>() == 1);
    CHECK(second_vote.le<std::uint32_t>() == 101);
    CHECK(second_vote.empty());
    clock.hold();
    clock.advance(std::chrono::seconds(8));
    CHECK_FALSE(rig.conn.neighborhood_poll_vote_pending(18));

    server.zone.send_reliable(poll_results());
    server.zone.send_reliable(poll_catalog(kOpNeighborhoodPollUpdate, NeighborhoodPollStatus::Closed));
    REQUIRE(rig.until([&] {
        return polls.results.contains(18) && polls.catalog.at(18).status == NeighborhoodPollStatus::Closed;
    }));
    CHECK_FALSE(rig.conn.vote_in_neighborhood_poll(18, 101, false));
    const auto* closed = window.list(host, "VW_ChoiceList");
    REQUIRE(closed);
    REQUIRE(closed->rows.size() == 1);
    CHECK(closed->labels[1] == "Votes");
    CHECK(closed->rows[0].texts[1] == "31");
    window.set_shown(host, false);
    CHECK_FALSE(window.shown(host));
    rig.conn.disconnect();
    CHECK_FALSE(polls.ready());
    CHECK(polls.catalog.empty());
    CHECK(polls.results.empty());
    CHECK(polls.votes.empty());
}
