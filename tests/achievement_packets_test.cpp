#include <doctest/doctest.h>

#include <algorithm>
#include <format>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "achievement_test_packets.h"
#include "net/opcodes.h"
#include "net/player_packets.h"
#include "net/reward_packets.h"

using namespace hailstone;
using namespace hailstone::net;
namespace fixture = hailstone::test::achievement_fixture;

namespace {
AchievementCatalog catalog() {
    auto value = decode_achievement_catalog(fixture::catalog());
    if (!value) throw std::runtime_error("invalid achievement catalog fixture");
    return std::move(*value);
}
AppPacket compressed(const std::vector<std::byte>& body) {
    uLongf size = compressBound(static_cast<uLong>(body.size()));
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if (compress2(reinterpret_cast<Bytef*>(bytes.data()), &size, reinterpret_cast<const Bytef*>(body.data()),
                  static_cast<uLong>(body.size()), Z_BEST_SPEED) != Z_OK) throw std::runtime_error("test compression failed");
    bytes.resize(static_cast<std::size_t>(size));
    ByteWriter w; w.le(static_cast<std::uint32_t>(body.size())); w.bytes(bytes);
    return {kOpAchievementDefinitions, w.take()};
}
struct Category {
    std::uint32_t id = 0, parent = kAchievementRootCategory;
    std::vector<std::uint32_t> achievements{}, children{};
};
struct Component {
    std::uint32_t id = 0;
    std::uint8_t type = 0;
    std::string name{};
};
struct Definition {
    std::uint32_t id = 0;
    std::string name{};
    std::vector<Component> components{}; // all in the vector of type 0
    std::uint8_t persistent = 0;
    std::uint32_t reward = 0;
};
std::vector<std::byte> list(const std::vector<Category>& categories, const std::vector<Definition>& definitions) {
    ByteWriter w; w.le(static_cast<std::uint32_t>(categories.size()));
    for (const auto& category : categories) {
        w.le(category.id); w.le(category.parent);
        for (int i = 0; i < 3; ++i) fixture::string(w, "");
        w.le<std::uint32_t>(0); w.le(static_cast<std::uint32_t>(category.achievements.size()));
        for (const auto id : category.achievements) { w.le(id); fixture::string(w, ""); w.le<std::uint32_t>(0); }
        w.le(static_cast<std::uint32_t>(category.children.size()));
        for (const auto id : category.children) w.le(id);
    }
    w.le(static_cast<std::uint32_t>(definitions.size()));
    for (const auto& definition : definitions) {
        w.le(definition.id); fixture::string(w, definition.name); fixture::string(w, "");
        w.le<std::uint32_t>(0); w.le(definition.persistent); w.le<std::uint32_t>(1);
        w.le(static_cast<std::uint32_t>(definition.components.size()));
        for (const auto& component : definition.components) {
            w.le(component.id); w.le(component.type); w.le<std::uint32_t>(1);
            fixture::string(w, component.name); fixture::string(w, ""); w.le<std::uint8_t>(0);
        }
        for (int type = 1; type < 4; ++type) w.le<std::uint32_t>(0);
        w.le<std::uint32_t>(5); w.le(definition.reward);
    }
    return w.take();
}
AchievementCatalog read(const std::vector<Category>& categories, const std::vector<Definition>& definitions) {
    auto value = decode_achievement_catalog(compressed(list(categories, definitions)));
    if (!value) throw std::runtime_error("the achievement list was refused");
    return std::move(*value);
}
} // namespace

TEST_CASE("achievement packets: the switch-label opcode constants agree with the opcode table") {
    CHECK(kOpAchievementDefinitions == to_wire(Op::AchievementDefinitions));
    CHECK(kOpAchievementPrimary == to_wire(Op::AchievementUpdate));
    CHECK(kOpAchievementProgress == to_wire(Op::AchievementProgress));
    CHECK(kOpAchievementSnapshot == to_wire(Op::AchievementState));
    CHECK(kOpAchievementInspect == to_wire(Op::AchievementComparisonReply));
    CHECK(kOpAchievementEarned == to_wire(Op::AchievementEarned));
    CHECK(kOpAchievementWindow == to_wire(Op::AchievementWindow));
    CHECK(kOpAchievementWindowRequest == to_wire(Op::AchievementRequest));
    CHECK(kOpAchievementLinkRequest == to_wire(Op::AchievementLinkRequest));
    CHECK(kOpAchievementCompare == to_wire(Op::AchievementCompareRequest));
    CHECK(kOpPendingRewards == to_wire(Op::AchievementReward));
    CHECK(kOpRewardPreview == to_wire(Op::RewardSelection));
}

TEST_CASE("achievement packets: exact compressed catalog retains received indices and descriptive bucket") {
    const auto decoded = decode_achievement_catalog(fixture::catalog());
    REQUIRE(decoded);
    REQUIRE(decoded->categories.size() == 1);
    CHECK(decoded->categories[0].parent_id == 0xffffffffu);
    REQUIRE(decoded->definitions.size() == 2);
    CHECK(decoded->definitions[1].id == 900);
    CHECK(decoded->definition_indices.at(900) == 1);
    CHECK(decoded->definitions[1].name == fixture::second_name);
    CHECK(decoded->definitions[1].has_reward);
    CHECK(decoded->definitions[0].points == 5);
    CHECK(decoded->definitions[1].components[1][0].id == 201);
    CHECK(decoded->definitions[1].components[1][0].required_count == 5);
    CHECK(decoded->definitions[1].components[3][0].id == 303);
    CHECK(decoded->definitions[1].component_indices[3].at(303) == 0);
    const auto packet = fixture::catalog();
    for (std::size_t n = 0; n < packet.data.size(); ++n) {
        auto short_packet = packet; short_packet.data.resize(n);
        CHECK_FALSE(decode_achievement_catalog(short_packet));
    }
    auto trailing = packet; trailing.data.push_back(std::byte{0});
    CHECK_FALSE(decode_achievement_catalog(trailing));
    ByteWriter bomb; bomb.le(static_cast<std::uint32_t>(kMaxAchievementCatalogBytes + 1)); bomb.le<std::uint8_t>(0);
    CHECK_FALSE(decode_achievement_catalog({kOpAchievementDefinitions, bomb.take()}));
    ByteWriter empty; empty.le<std::uint32_t>(0); empty.le<std::uint32_t>(0);
    const auto disabled = decode_achievement_catalog(compressed(empty.take()));
    REQUIRE(disabled);
    CHECK(disabled->definitions.empty());
}

TEST_CASE("achievement packets: a refused catalog says which check, entry and byte") {
    const auto reason = [](const std::vector<std::byte>& bytes) {
        std::string text;
        CHECK_FALSE(decode_achievement_catalog(compressed(bytes), &text));
        return text;
    };
    const auto valid = list({{.id = 7, .achievements = {42}}},
                            {{.id = 42, .name = "Name", .components = {{100, 0, "Longer"}, {101, 0, "Last"}}}});
    std::string untouched = "untouched";
    CHECK(decode_achievement_catalog(compressed(valid), &untouched));
    CHECK(untouched == "untouched");
    constexpr std::size_t association_count = 19, component_count = 59, second_component = 81;
    const auto size = valid.size();
    const auto with = [&](std::size_t at, std::byte value) { auto bytes = valid; bytes[at] = value; return bytes; };
    CHECK(reason(with(association_count, std::byte{200})) ==
          std::format("achievement count 200 exceeds its bounds in category 1 of 1 (id 7), byte 23 of {}", size));
    CHECK(reason(with(component_count, std::byte{200})) ==
          std::format("achievement count 200 exceeds its bounds in achievement 1 of 1 (id 42), byte 63 of {}", size));
    CHECK(reason({valid.begin(), valid.begin() + second_component + 6}) ==
          "ByteReader: read past end in achievement 1 of 1 (id 42), type 0 component 2 of 2 (id 101), byte 86 of 87");
    auto trailing = valid; trailing.push_back(std::byte{0});
    CHECK(reason(trailing) == std::format("trailing achievement catalog bytes, byte {} of {}", size, size + 1));
}

TEST_CASE("achievement packets: two components with one id keep their places, and the first is found by it") {
    const auto data = read({{.id = 7, .achievements = {42, 43}}},
                           {{.id = 42, .components = {{100, 0, "First"}, {101, 0, "Middle"}, {100, 0, "Second"}}},
                            {.id = 43, .components = {{102, 0, "Next"}}}});
    REQUIRE(data.definitions.size() == 2);
    const auto& components = data.definitions[0].components[0];
    REQUIRE(components.size() == 3);
    CHECK(components[0].name == "First");
    CHECK(components[2].name == "Second");
    CHECK(components[2].id == 100);
    CHECK(data.definitions[0].component_indices[0].at(100) == 0);

    // The state has a bit for each component, by place, and the next achievement's follows whole.
    ByteWriter w; w.le<std::uint32_t>(1); w.le<std::uint8_t>(1); w.le<std::uint32_t>(2);
    w.le<std::int16_t>(1); w.le<std::uint16_t>(0b100);
    w.le<std::int16_t>(0); w.le<std::uint16_t>(1); w.le<std::uint32_t>(1234);
    const auto primary = decode_achievement_primary({kOpAchievementPrimary, w.take()}, &data);
    REQUIRE(primary);
    CHECK(primary->updates[0].state.satisfied[0] == std::vector<std::uint8_t>{0, 0, 1});
    CHECK(primary->updates[1].state.completed_at == 1234);

    // A link has a count for each, by place, there and back.
    const auto link = parse_achievement_link("Peer^42^1^4^5^6^7^", data);
    REQUIRE(link);
    CHECK(link->state.satisfied[0] == std::vector<std::uint8_t>{0, 0, 1});
    CHECK(link->state.counts[0] == std::vector<std::optional<std::uint64_t>>{5, 6, 7});
    const auto made = make_achievement_link("Peer", data.definitions[0], link->state);
    REQUIRE(made);
    CHECK(made->metadata == "Peer^42^1^4^5^6^7^");
}

TEST_CASE("achievement packets: odd categories cost only what the original does not show") {
    constexpr auto root = kAchievementRootCategory;
    const auto ids = [](const AchievementCatalog& data) {
        std::vector<std::uint32_t> result;
        for (std::size_t i = 0; i < data.categories.size(); ++i) {
            result.push_back(data.categories[i].id);
            CHECK(data.category_indices.at(data.categories[i].id) == i);
        }
        CHECK(data.category_indices.size() == data.categories.size());
        return result;
    };
    using Ids = std::vector<std::uint32_t>;
    const std::vector<Definition> one{{.id = 42}};

    auto data = read({{7, root, {42, 43, 42}, {8, 999}}, {8, 7, {43}, {}}}, one);
    CHECK(ids(data) == Ids{7, 8});
    CHECK(data.categories[0].child_ids == Ids{8});
    REQUIRE(data.categories[0].associations.size() == 2); // 43 is not in the list; 42 is named twice
    CHECK(data.categories[1].associations.empty());

    data = read({{7, root, {}, {}}, {8, 7, {42}, {}}}, one); // no category names 8 as its child
    CHECK(ids(data) == Ids{7});
    CHECK(data.definitions.size() == 1);
    CHECK(ids(read({{8, 999, {}, {}}, {7, root, {}, {}}}, one)) == Ids{7}); // a parent that is not there
    CHECK(ids(read({{7, 8, {}, {8}}, {8, 7, {}, {7}}}, one)).empty());      // a loop outside the tree

    data = read({{7, root, {}, {8}}, {8, 999, {}, {9}}, {9, 8, {}, {8, 9, 7}}}, one); // the child ids decide; a loop
    CHECK(ids(data) == Ids{7, 8, 9});
    CHECK(data.categories[1].parent_id == 7);
    CHECK(data.categories[2].child_ids.empty());

    data = read({{7, root, {}, {9}}, {8, root, {}, {9}}, {9, 8, {}, {}}}, one); // named by two
    CHECK(data.categories[0].child_ids == Ids{9});
    CHECK(data.categories[1].child_ids.empty());
    CHECK(data.categories[2].parent_id == 7);

    data = read({{7, root, {42}, {}}, {7, root, {}, {}}, {root, root, {}, {}}, {0, root, {}, {}}}, one);
    CHECK(ids(data) == Ids{7, 0}); // one id twice: the first; the root's own id names no category
    CHECK(data.categories[0].associations.size() == 1);
}

TEST_CASE("achievement packets: odd achievements keep their place, and too long a text is cut") {
    const auto long_name = std::string(5000, 'x');
    const auto data = read({{.id = 7, .achievements = {42}}},
                           {{.id = 42, .name = long_name, .components = {{100, 3, "Odd type"}}, .persistent = 2},
                            {.id = 42, .name = "Again", .reward = 256}});
    REQUIRE(data.definitions.size() == 2);
    CHECK(data.definitions[0].name == std::string(4096, 'x'));
    CHECK(data.definitions[0].persistent);
    CHECK_FALSE(data.definitions[0].has_reward);
    REQUIRE(data.definitions[0].components[0].size() == 1);
    CHECK(data.definitions[0].components[0][0].type == 0); // the vector it is in decides
    CHECK(data.definitions[1].name == "Again");
    CHECK(data.definitions[1].has_reward);
    CHECK(data.definition_indices.at(42) == 0);
}

TEST_CASE("achievement packets: state word boundaries use buckets one two zero and no type-three state") {
    AchievementCatalog data;
    AchievementDefinition definition; definition.id = 42;
    definition.components[1].resize(17); definition.components[2].resize(1);
    definition.components[0].resize(2); definition.components[3].resize(3);
    data.definitions.push_back(definition); data.definition_indices.emplace(42, 0);
    ByteWriter w; w.le<std::uint32_t>(7); w.le<std::uint8_t>(1); w.le<std::uint32_t>(1);
    w.le<std::int16_t>(0); w.le<std::uint16_t>(0x8001); w.le<std::uint16_t>(1);
    w.le<std::uint16_t>(1); w.le<std::uint16_t>(2); w.le<std::uint32_t>(123456);
    const AppPacket packet(kOpAchievementPrimary, w.take());
    const auto primary = decode_achievement_primary(packet, &data);
    REQUIRE(primary);
    const auto& state = primary->updates[0].state;
    CHECK(state.status == AchievementStatus::Completed);
    CHECK(state.completed_at == 123456);
    CHECK(state.satisfied[1][0] == 1);
    CHECK(state.satisfied[1][15] == 1);
    CHECK(state.satisfied[1][16] == 1);
    CHECK(state.satisfied[2][0] == 1);
    CHECK(state.satisfied[0][0] == 0);
    CHECK(state.satisfied[0][1] == 1);
    CHECK(state.satisfied[3].empty());
    CHECK_FALSE(state.counts[1][0]);
    for (std::size_t n = 0; n < packet.data.size(); ++n) {
        auto short_packet = packet; short_packet.data.resize(n);
        CHECK_FALSE(decode_achievement_primary(short_packet, &data));
    }
    ByteWriter sparse; sparse.le<std::uint32_t>(9); sparse.le<std::uint8_t>(0); sparse.le<std::uint32_t>(1);
    sparse.le<std::uint32_t>(900); fixture::state(sparse);
    const auto small = catalog();
    CHECK_FALSE(decode_achievement_primary({kOpAchievementPrimary, sparse.take()}, &small));
}

TEST_CASE("achievement packets: exact progress framing preserves full requirement IDs independently of display order") {
    const auto value = decode_achievement_progress(fixture::progress(9, 70000));
    REQUIRE(value);
    REQUIRE(value->size() == 1);
    CHECK((*value)[0].achievement_id == 900);
    CHECK((*value)[0].component_id == 201);
    CHECK((*value)[0].requirement_id == 70000);
    CHECK((*value)[0].requirement_type == 1);
    CHECK((*value)[0].current_count == 9);
    auto kind = fixture::progress(); kind.data[16] = std::byte{4}; // a requirement kind, not a bucket
    const auto typed = decode_achievement_progress(kind);
    REQUIRE(typed); CHECK((*typed)[0].requirement_type == 4);
    auto trailing = fixture::progress(); trailing.data.push_back(std::byte{0});
    CHECK_FALSE(decode_achievement_progress(trailing));
    ByteWriter empty; empty.le<std::uint32_t>(0);
    const auto zero = decode_achievement_progress({kOpAchievementProgress, empty.take()});
    REQUIRE(zero); CHECK(zero->empty());
}

TEST_CASE("achievement packets: link snapshots and canonical sharing keep known counts and signed words") {
    auto data = catalog();
    const auto link = parse_achievement_link(fixture::metadata(), data);
    REQUIRE(link);
    CHECK(link->achievement_id == 900);
    CHECK(link->state.counts[1][0] == 4);
    CHECK(link->state.counts[0][0] == 4);
    const auto shared = make_achievement_link("Peer", data.definitions[1], link->state);
    REQUIRE(shared); CHECK(shared->metadata == fixture::metadata());
    const auto request = encode_achievement_link_request(*link);
    CHECK(request.opcode == 0x675d);
    ByteReader r(request.data); CHECK(r.cstring() == "Peer"); CHECK(r.le<std::uint32_t>() == 900);
    CHECK(r.le<std::int16_t>() == 1); CHECK(r.le<std::uint16_t>() == 0); CHECK(r.le<std::uint16_t>() == 0);
    CHECK(r.le<std::uint32_t>() == 4); CHECK(r.le<std::uint32_t>() == 4);
    CHECK(r.le<std::uint8_t>() == 0); CHECK(r.empty());
    // The trailing u8 is the Shift key at the click (CChatWindow::WndNotification @0x656640: keyboard flags & 1).
    const auto shifted = encode_achievement_link_request(*link, true);
    REQUIRE(shifted.data.size() == request.data.size());
    CHECK(shifted.data.back() == std::byte{1});
    CHECK(std::equal(request.data.begin(), request.data.end() - 1, shifted.data.begin()));
    auto unknown = link->state; unknown.counts[1][0].reset();
    CHECK_FALSE(make_achievement_link("Peer", data.definitions[1], unknown));
    auto overflow = link->state; overflow.counts[1][0] = 0x100000000ull;
    CHECK_FALSE(make_achievement_link("Peer", data.definitions[1], overflow));
    for (const auto& invalid : {std::string("Pe'er"), std::string("Pe^er"), std::string("Pe\x12" "er"), std::string("Pe\ner")}) {
        CHECK_FALSE(make_achievement_link(invalid, data.definitions[1], link->state));
        CHECK_FALSE(parse_achievement_link(fixture::metadata(invalid), data));
    }
    for (std::size_t n = 0; n < fixture::metadata().size(); ++n)
        CHECK_FALSE(parse_achievement_link(std::string_view(fixture::metadata()).substr(0, n), data));
    CHECK_FALSE(parse_achievement_link(fixture::metadata() + "0^", data));
    CHECK_FALSE(parse_achievement_link("Peer^900^4^0^0^4^4^", data));
    CHECK_FALSE(parse_achievement_link("Peer^900^1^32768^0^4^4^", data));
    auto& definition = data.definitions[1];
    definition.components[1].resize(17); definition.components[0].clear();
    AchievementState words; words.status = AchievementStatus::Completed; words.completed_at = 99;
    words.satisfied[1].resize(17); words.satisfied[1][0] = words.satisfied[1][15] = words.satisfied[1][16] = 1;
    words.counts[1].resize(17, std::uint64_t{1});
    const auto signed_link = make_achievement_link("Peer", definition, words);
    REQUIRE(signed_link);
    CHECK(signed_link->metadata.starts_with("Peer^900^0^-32767^1^99^"));
    REQUIRE(parse_achievement_link(signed_link->metadata, data));
}

TEST_CASE("achievement packets: authoritative inspect and notifications never conflate IDs or raw metadata") {
    const auto data = catalog();
    const auto inspect = decode_achievement_inspect(fixture::inspect(), &data);
    REQUIRE(inspect); CHECK(inspect->player_name == "Peer"); CHECK(inspect->achievement_id == 900);
    const auto snapshot = decode_achievement_snapshot(fixture::comparison(), &data);
    REQUIRE(snapshot); REQUIRE(snapshot->size() == 2);
    CHECK((*snapshot)[1].status == AchievementStatus::Completed);
    CHECK_FALSE((*snapshot)[1].counts[1][0]);
    ByteWriter earned; earned.le<std::uint32_t>(777); earned.le<std::uint32_t>(900); earned.le<std::uint32_t>(3695);
    fixture::string(earned, fixture::metadata());
    const AppPacket event(kOpAchievementEarned, earned.take());
    const auto decoded = decode_achievement_earned(event, &data);
    REQUIRE(decoded); CHECK(decoded->spawn_id == 777); CHECK(decoded->sound_id == 3695);
    ByteWriter guild; guild.le<std::uint32_t>(3); guild.le<std::uint64_t>(0); guild.fixed_string("Peer", 64);
    guild.le<std::uint32_t>(0); guild.le<std::uint32_t>(900); fixture::string(guild, fixture::metadata());
    const AppPacket guild_packet(to_wire(Op::GuildUpdate), guild.take());
    const auto announcement = decode_achievement_guild(guild_packet, &data);
    REQUIRE(announcement); CHECK(announcement->player_name == "Peer"); CHECK(announcement->achievement_id == 900);
    for (const auto& packet : {fixture::inspect(), event, guild_packet}) for (std::size_t n = 0; n < packet.data.size(); ++n) {
        auto short_packet = packet; short_packet.data.resize(n);
        if (packet.opcode == kOpAchievementInspect) CHECK_FALSE(decode_achievement_inspect(short_packet, &data));
        if (packet.opcode == kOpAchievementEarned) CHECK_FALSE(decode_achievement_earned(short_packet, &data));
        if (packet.opcode == to_wire(Op::GuildUpdate)) CHECK_FALSE(decode_achievement_guild(short_packet, &data));
    }
    const auto open = encode_achievement_window_request();
    CHECK(open.opcode == 0x47cb); REQUIRE(open.data.size() == 1); CHECK(open.data[0] == std::byte{0x30});
    CHECK(decode_achievement_window(AppPacket(0x171e)));
    // HandleWorldMessage's 0x171e case (@0x4ccfc5) reads no body: it only shows the window.
    CHECK(decode_achievement_window(AppPacket(0x171e, {std::byte{0}})));
    CHECK_FALSE(decode_achievement_window(AppPacket(0x171f)));
}
