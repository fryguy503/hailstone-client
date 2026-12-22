#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <map>

#include "assets/character.h"
#include "assets/eqg_character.h"
#include "game/actor_look.h"
#include "game/animation_types.h"
#include "game/appearance.h"
#include "game/appearance_data.h"
#include "game/race_models.h"
#include "game_files.h"
#include "net/opcodes.h"
#include "net/zone_packets.h"

using namespace hailstone;
using namespace hailstone::assets;

TEST_CASE("PC-model races fold TextureType into slots 1-6") {
    game::Appearance a;
    a.texture = 2;
    a.material[0] = 1;
    game::normalize_appearance(a, 1); // human
    CHECK(a.texture == game::kNoTexture);
    CHECK(a.material[0] == 1);
    for (int s = 1; s <= 6; ++s) CHECK(a.material[static_cast<std::size_t>(s)] == 2);

    game::Appearance npc;
    npc.texture = 2;
    game::normalize_appearance(npc, 39); // gnoll: keeps its body texture
    CHECK(npc.texture == 2);
    CHECK(npc.material[1] == 0);
    CHECK(game::is_pc_model_race(522));
    CHECK_FALSE(game::is_pc_model_race(566));
}

TEST_CASE("races without per-slot armour are drawn without armour colours (a skeleton illusion in dyed armour)") {
    game::Appearance a;
    for (std::size_t s = 0; s < 9; ++s) {
        a.material[s] = 3;
        a.tint[s] = 0xffff0000u;
    }
    auto ske = game::drawn_appearance(a, 60);
    for (std::size_t s = 0; s <= game::kSlotFeet; ++s) CHECK(ske.tint[s] == 0u);
    CHECK(ske.tint[game::kSlotPrimary] == 0xffff0000u); // held items keep their own tint index
    CHECK(ske.material == a.material);                 // the armour itself still swaps the textures it has
    for (std::uint32_t race : {1u, 128u, 130u, 330u, 522u}) CHECK(game::drawn_appearance(a, race) == a);
}

TEST_CASE("a werewolf holds nothing (SetHeldModel turns race 14 away)") {
    game::Appearance a;
    a.material[game::kSlotPrimary] = 10;
    a.material[game::kSlotSecondary] = 200;
    CHECK(a.held_models);
    auto wolf = game::drawn_appearance(a, game::Race::Werewolf);
    CHECK_FALSE(wolf.held_models);
    CHECK(wolf.material == a.material); // the items stay recorded; only the points stay empty
    // Its neighbours and the wolf (42) hold what they are given.
    for (std::uint32_t race : {13u, 15u, 42u, 1u, 60u}) CHECK(game::drawn_appearance(a, race).held_models);
}

TEST_CASE("OP_WearChange follows the client's slot rules") {
    game::Appearance a; // per-slot armour
    CHECK(game::apply_wear_change(a, 1, 3, 0, 0xff102030u));
    CHECK(a.material[1] == 3);
    CHECK(a.tint[1] == 0xff102030u);
    CHECK(game::apply_wear_change(a, 7, 10, 0, 0));
    CHECK(a.material[7] == 10);
    CHECK(game::apply_wear_change(a, 1, 0xffffffffu, 0, 0)); // -1 resets the slot
    CHECK(a.material[1] == 0);
    CHECK_FALSE(game::apply_wear_change(a, 9, 1, 0, 0));

    game::Appearance npc;
    npc.texture = 1; // fixed body texture: body slots ignored, held items not
    CHECK_FALSE(game::apply_wear_change(npc, 2, 3, 0, 0));
    CHECK(npc.material[2] == 0);
    CHECK(game::apply_wear_change(npc, 8, 200, 0, 0));
    CHECK(npc.material[8] == 200);

    // Robes: arms and wrists show the chest's material.
    game::Appearance robe;
    robe.material[1] = 12;
    robe.material[2] = 1;
    CHECK(game::effective_material(robe, 2) == 12);
    CHECK(game::effective_material(robe, 3) == 12);
    CHECK(game::effective_material(robe, 4) == 0);
    CHECK(game::is_robe(10));
    CHECK_FALSE(game::is_robe(17));

    // Luclin models (HandleMaterialEx): under a robe the arms and wrists, and a Froglok's legs, take the chest's
    // record: the material the chest was drawn in, its recorded tint and its forge id as the chest step left it.
    robe.tint[1] = 0x112233;
    robe.tint[2] = 0x445566;
    const auto dress = [](const game::Appearance& ap, std::uint32_t race, int slot, bool filtered = false) {
        return game::luclin_slot_dress(ap, race, slot, filtered, static_cast<std::int32_t>(ap.material[1]), ap.tint[1]);
    };
    for (int slot : {game::kSlotArms, game::kSlotWrists}) {
        const game::LuclinSlotDress d = dress(robe, 5, slot);
        CHECK(d.from_chest);
        CHECK(d.material == 12);
        CHECK(d.tint == 0x112233u);
        CHECK_FALSE(d.no_tint);
    }
    CHECK_FALSE(dress(robe, 5, game::kSlotHands).from_chest);
    CHECK_FALSE(dress(robe, 5, game::kSlotLegs).from_chest);
    CHECK(dress(robe, 330, game::kSlotLegs).from_chest);
    CHECK_FALSE(dress(robe, 330, game::kSlotFeet).from_chest);
    const game::LuclinSlotDress chest = dress(robe, 5, game::kSlotChest);
    CHECK_FALSE(chest.from_chest);
    CHECK(chest.material == 12);
    game::Appearance tunic;
    tunic.material[1] = 3;
    tunic.material[2] = 4;
    tunic.tint[2] = 0x778899;
    const game::LuclinSlotDress arms = dress(tunic, 5, game::kSlotArms);
    CHECK_FALSE(arms.from_chest);
    CHECK(arms.material == 4);
    CHECK(arms.tint == 0x778899u);

    // A forge id with the filter clear: the slot is drawn in its new armour type, untinted; filtered, as sent.
    game::Appearance forge = tunic;
    forge.hero_forge[2] = 7;
    forge.new_armor_type[2] = 9;
    CHECK(dress(forge, 5, game::kSlotArms).material == 9);
    CHECK(dress(forge, 5, game::kSlotArms).no_tint);
    CHECK(dress(forge, 5, game::kSlotArms, true).material == 4);
    CHECK_FALSE(dress(forge, 5, game::kSlotArms, true).no_tint);

    // The sleeves read the chest as drawn, not as sent: a robe-material chest drawn as its forge piece (type 0 from
    // EQEmu) is no robe, and a chest drawn as a robe type is one, the sleeves untinted by its forge id unless filtered.
    game::Appearance forge_chest = robe;
    forge_chest.hero_forge[1] = 5;
    CHECK_FALSE(game::luclin_slot_dress(forge_chest, 5, game::kSlotArms, false, 0, 0).from_chest);
    forge_chest.material[1] = 2;
    const game::LuclinSlotDress sleeve = game::luclin_slot_dress(forge_chest, 5, game::kSlotArms, false, 14, 0xabc);
    CHECK(sleeve.from_chest);
    CHECK(sleeve.material == 14);
    CHECK(sleeve.tint == 0xabcu);
    CHECK(sleeve.no_tint);
    CHECK_FALSE(game::luclin_slot_dress(forge_chest, 5, game::kSlotArms, true, 14, 0xabc).no_tint);
    // A chest whose swap failed without the no-tint flag is recorded as 0: no robe.
    CHECK_FALSE(game::luclin_slot_dress(robe, 5, game::kSlotArms, false, 0, 0).from_chest);
}

TEST_CASE("a secondary is a shield by its model number, not its textures (CDisplay::IsShield)") {
    const auto is_shield_model = hailstone::game::is_stock_shield_model;
    // The ranges' ends and one past them.
    CHECK_FALSE(is_shield_model(199));
    CHECK(is_shield_model(200));
    CHECK(is_shield_model(228));
    CHECK_FALSE(is_shield_model(229));
    CHECK_FALSE(is_shield_model(300)); // held_type's shield range (IT200..300) is another table
    CHECK(is_shield_model(10530));
    CHECK(is_shield_model(10544));
    CHECK_FALSE(is_shield_model(10545));
    CHECK(is_shield_model(10664));
    CHECK(is_shield_model(10671));
    CHECK_FALSE(is_shield_model(10672));
    CHECK(is_shield_model(11001));
    CHECK(is_shield_model(11020));
    CHECK_FALSE(is_shield_model(11021));
    CHECK(is_shield_model(11496));
    CHECK(is_shield_model(11497));
    CHECK_FALSE(is_shield_model(11498));
    // Single numbers: the 10th anniversary shield IT14000 and the highest, IT67367.
    CHECK(is_shield_model(14000));
    CHECK(is_shield_model(67367));
    CHECK(is_shield_model(11443));
    CHECK_FALSE(is_shield_model(11444));
    // The Haunting Nightmares Shield Ornament's IT101064 (shield_round_halloween textures) is held in the hand.
    CHECK_FALSE(is_shield_model(101064));
    CHECK_FALSE(is_shield_model(0));
}

TEST_CASE("ActorTagInfo.txt: field 2 of 1 marks a shield, and a loaded table is the whole answer") {
    using hailstone::game::ActorTagTable;
    using hailstone::game::is_shield_model;
    ActorTagTable tags;
    // The 10-value layout (CRLF, no trailing caret); a trailing caret after ten values changes nothing.
    tags.parse("1^0^1^0^0^0^0^0^0^0\r\n"
               "6^2^36^0^0^0^0^0^0^0\r\n"
               "200^1^-1^0^0^0^0^0^0^0\r\n"
               "23643^1^-1^-1^0^0^2.6^0^0^0\r\n"
               "101064^1^-1^0^0^0^0^0^0^0^\n"
               "101068^1^-1^0^0^0^0^0^0^0\n");
    CHECK(tags.loaded());
    CHECK(tags.record_count() == 6);
    CHECK(tags.shield_count() == 4);
    CHECK(is_shield_model(200, &tags));
    CHECK(is_shield_model(23643, &tags));     // on no fixed list
    CHECK(is_shield_model(101064, &tags));    // the Haunting Nightmares ornament, held in the hand by the fixed list
    CHECK(is_shield_model(101068, &tags));
    CHECK_FALSE(is_shield_model(6, &tags));   // kind 2 is not a shield
    CHECK_FALSE(is_shield_model(1, &tags));
    // Not in the file: not a shield, even where the fixed list has it.
    CHECK(hailstone::game::is_stock_shield_model(11004));
    CHECK_FALSE(is_shield_model(11004, &tags));
    CHECK_FALSE(is_shield_model(14000, &tags));
}

TEST_CASE("ActorTagInfo.txt: a current live install's 9-value lines have no kind, so the fixed list decides") {
    using hailstone::game::ActorTagTable;
    using hailstone::game::is_shield_model;
    // That layout lacks field 2: IT200's 10 and IT1's 1 are the 10-value layout's field 3, not kinds.
    ActorTagTable live;
    live.parse("1^1^0^0^0^0^0^0^0^\r\n"
               "200^10^0^0^0^0^0^0^0^\r\n"
               "228^10^0^0^0^0^0^0^0^\r\n"
               "23643^-1^1^0^0^2.6^0^0^0^\r\n"
               "101064^10^0^0^0^0^0^0^0\r\n");  // nine values without the caret too
    CHECK_FALSE(live.loaded());
    CHECK(live.record_count() == 0);
    CHECK(is_shield_model(200, &live));
    CHECK(is_shield_model(228, &live));
    CHECK(is_shield_model(11004, &live));       // the fixed list's
    CHECK_FALSE(is_shield_model(1, &live));
    CHECK_FALSE(is_shield_model(23643, &live));
    CHECK_FALSE(is_shield_model(101064, &live));
}

TEST_CASE("ActorTagInfo.txt: bad lines are skipped, a model listed twice takes its last line") {
    using hailstone::game::ActorTagTable;
    ActorTagTable tags;
    tags.parse("\n"
               "x^1^0\n"            // not a number
               "-5^1^0\n"           // negative
               "4294967296^1^0\n"   // past 32 bits
               "7\n"                // one field
               "8 ^1^0\n"           // trailing text in field 1
               "9^1x^0\n"           // trailing text in field 2
               "300^1^0\n"
               "300^0^0\n"
               "301^0^0\n"
               "301^1^0\n");
    CHECK(tags.record_count() == 4);
    CHECK_FALSE(tags.is_shield(300));
    CHECK(tags.is_shield(301));
    CHECK_FALSE(tags.is_shield(7));
    CHECK_FALSE(tags.is_shield(8));
    CHECK_FALSE(tags.is_shield(9));
}

TEST_CASE("without ActorTagInfo.txt the fixed list decides") {
    using hailstone::game::is_shield_model;
    hailstone::game::ActorTagTable empty;
    empty.parse("");
    CHECK_FALSE(empty.loaded());
    // A file without one valid line falls back too (Hailstone, a deliberate difference: the original counts any file
    // that opens as loaded).
    hailstone::game::ActorTagTable junk;
    junk.parse("not a table\r\n#^1\r\n");
    CHECK_FALSE(junk.loaded());
    const hailstone::game::ActorTagTable* const tables[] = {nullptr, &empty, &junk};
    for (const hailstone::game::ActorTagTable* tags : tables) {
        CHECK(is_shield_model(200, tags));
        CHECK(is_shield_model(11004, tags));
        CHECK(is_shield_model(14000, tags));
        CHECK_FALSE(is_shield_model(23643, tags));
        CHECK_FALSE(is_shield_model(101064, tags));
    }
}

TEST_CASE("the game folder's ActorTagInfo.txt loads with the appearance data" * doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    auto data = hailstone::assets::load_appearance_data(game);
    REQUIRE(data);
    if (!game.find("Resources/ActorTagInfo.txt")) {
        CHECK_FALSE(data->actor_tags.loaded());
        return;
    }
    // A 10-value file loads and lists shields; a current live install's 9-value one does not load. IT200..228, the
    // classic shields, are shields either way: in every 10-value file seen and on the fixed list.
    if (data->actor_tags.loaded()) CHECK(data->actor_tags.shield_count() > 0);
    CHECK(hailstone::game::is_shield_model(200, &data->actor_tags));
    CHECK(hailstone::game::is_shield_model(228, &data->actor_tags));
    CHECK_FALSE(hailstone::game::is_shield_model(1, &data->actor_tags));
}

TEST_CASE("moddat.ini's held-model switches empty the points they name") {
    using hailstone::game::HeldItemSwitches;
    using hailstone::game::HeldPoint;
    HeldItemSwitches s;
    s.parse("[SPT]\r\n"
            "DisAtt=1\r\n"
            "BDSEnable=1\r\n"
            "\r\n"
            "[FRY]\r\n"
            "DisSecAtt=1\r\n"
            "DisShlAtt=1\r\n"
            "[GLM]\r\n"
            "DisShlAtt=1\r\n"
            "[ABC]\r\n"
            "DisPriAtt=1\r\n");
    CHECK(s.size() == 4);
    for (HeldPoint p : {HeldPoint::Head, HeldPoint::Primary, HeldPoint::Secondary, HeldPoint::Shield})
        CHECK(s.blocks("SPT", p)); // DisAtt: nothing, the head point too
    CHECK_FALSE(s.blocks("FRY", HeldPoint::Primary));
    CHECK(s.blocks("FRY", HeldPoint::Secondary));
    CHECK(s.blocks("FRY", HeldPoint::Shield));
    CHECK_FALSE(s.blocks("FRY", HeldPoint::Head));
    // A shield switch leaves a secondary held in the hand alone.
    CHECK(s.blocks("GLM", HeldPoint::Shield));
    CHECK_FALSE(s.blocks("GLM", HeldPoint::Secondary));
    CHECK(s.blocks("ABC", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("ABC", HeldPoint::Secondary));
    // The DLL's lookup ignores case; a model without a section holds everything.
    CHECK(s.blocks("spt", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("HUM", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("", HeldPoint::Primary));
}

TEST_CASE("moddat.ini's held-model switches: the DLL's ini reader") {
    using hailstone::game::HeldItemSwitches;
    using hailstone::game::HeldPoint;
    HeldItemSwitches s;
    s.parse("DisAtt=1\n"            // before any section: nowhere
            "[TAR]\n"
            "ROffset=0.938\n"
            "DisAtt=1\n"
            "[ONE]\n"
            "DisAtt = 1\n"          // blanks before the '=' go; the value reads as 1
            "[TWO]\n"
            "DisAtt=2\n"            // only 1 switches it on
            "DisPriAtt=yes\n"
            "[THR]\n"
            " DisAtt=1\n"           // a leading blank is part of the key
            "[FOU]\n"
            "DisAtt=0\n"
            "DisAtt=1\n"            // a key's first line counts
            "[fiv]\n"
            "disatt=1\n"            // names compare without case
            "[SIX\n"                // no ']': still in [fiv], and not a key line
            "DisPriAtt=1\n"
            "[LONG]\n"
            "DisAtt=1\n"            // a four-letter code: the DLL never asks for it
            "[TAR]\n"
            "BDSEnable=1\n"
            "DisAtt=0\n");          // a repeated section: its keys go nowhere
    CHECK(s.blocks("TAR", HeldPoint::Primary));
    CHECK(s.blocks("ONE", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("TWO", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("THR", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("FOU", HeldPoint::Primary));
    CHECK(s.blocks("FIV", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("SIX", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("LONG", HeldPoint::Primary));
    CHECK_FALSE(s.blocks("LON", HeldPoint::Primary));
    HeldItemSwitches empty;
    empty.parse("");
    CHECK(empty.size() == 0);
    CHECK_FALSE(empty.blocks("SPT", HeldPoint::Primary));
}

TEST_CASE("the game folder's moddat.ini switches off the dragons' held models" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    if (!game.find("Resources/moddat.ini")) return;
    auto data = hailstone::assets::load_appearance_data(game);
    REQUIRE(data);
    using hailstone::game::HeldPoint;
    // The folders at hand set DisAtt on the dragons and SPT, and nothing on the player races.
    for (const char* code : {"DRG", "CDR", "MDR", "SDR", "WYR", "DRC", "SPT"})
        CHECK(data->held_item_switches.blocks(code, HeldPoint::Primary));
    CHECK_FALSE(data->held_item_switches.blocks("HUM", HeldPoint::Primary));
    CHECK_FALSE(data->held_item_switches.blocks("HUM", HeldPoint::Shield));
}

TEST_CASE("OP_WearChange round trip") {
    net::WearChange w;
    w.spawn_id = 0x1234;
    w.armor.material = 22;
    w.armor.hero_forge_model = 7;
    w.tint = 0xff00ff00u;
    w.slot = 8;
    auto p = net::encode(w);
    CHECK(p.data.size() == 27);
    auto d = net::decode_wear_change(p);
    REQUIRE(d);
    CHECK(d->spawn_id == 0x1234);
    CHECK(d->armor.material == 22);
    CHECK(d->armor.hero_forge_model == 7);
    CHECK(d->tint == 0xff00ff00u);
    CHECK(d->slot == 8);
}

TEST_CASE("EQG animation fallback chain follows the race table") {
    CHECK(game::animation_fallback_code("HNM") == "HUM"); // race 566 -> race 1
    CHECK(game::animation_fallback_code("HUM") == "DKM"); // race 1 -> 522
    CHECK(game::animation_fallback_code("RTN").empty());  // no fallback flag
    CHECK(eqg_character::clip_code("STND") == "P01");
    CHECK(eqg_character::clip_code("walk") == "L01");
    CHECK(eqg_character::clip_code("XXXX").empty());
    // The original's mapping (the sequence table and its new-to-old map), not the names' look.
    CHECK(eqg_character::clip_code("PATK") == "C08");
    CHECK(eqg_character::clip_code("BLPR") == "C05");
    CHECK(eqg_character::clip_code("NBOW") == "S28");
    CHECK(eqg_character::clip_code("STUN").empty());
    CHECK(eqg_character::is_track_name("STND_BA_1"));
    CHECK(eqg_character::is_track_name("SLPR_1H_4"));
    CHECK(eqg_character::is_track_name("WALK_MT_2"));
    CHECK_FALSE(eqg_character::is_track_name("STND_BA_5"));
    CHECK_FALSE(eqg_character::is_track_name("STND_XX_1"));
    CHECK_FALSE(eqg_character::is_track_name("DEST_BA_1"));
    CHECK_FALSE(eqg_character::is_track_name("XXXX_BA_1"));
    CHECK_FALSE(eqg_character::is_track_name("STND_BA_1_HUM"));
    auto aliases = eqg_character::classic_aliases(
        [](std::string_view t) { return t == "SLPR_BA_1" || t == "IDLE_BA_1" || t == "SIDL_BA_1"; });
    CHECK(aliases.at("C05") == "SLPR_BA_1");
    CHECK(aliases.at("O01") == "IDLE_BA_1");
    CHECK(aliases.at("O02") == "IDLE_BA_1");
    CHECK(aliases.at("O03") == "SIDL_BA_1");
    CHECK_FALSE(aliases.contains("C06"));
}

TEST_CASE("EQGL material layers: names, texture roles by suffix, entry sizes per version") {
    // Version 4 (8 u32 entries), as gus.lay: the normal map may come first.
    std::string strings;
    auto add = [&](const std::string& s) {
        auto off = static_cast<std::uint32_t>(strings.size());
        strings += s;
        strings.push_back('\0');
        return off;
    };
    std::uint32_t name = add("C_GUS_S01_M01"), normal = add("C_GUS_BD_S00_N.DDS"), diffuse = add("C_GUS_BD_S01_C.DDS"),
                  env = add("C_GUS_EVMP_S05_E.DDS");
    std::vector<std::byte> data;
    auto u32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) data.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xff));
    };
    for (char c : std::string("EQGL")) data.push_back(static_cast<std::byte>(c));
    u32(4);
    u32(static_cast<std::uint32_t>(strings.size()));
    u32(1);
    for (char c : strings) data.push_back(static_cast<std::byte>(c));
    for (std::uint32_t w : {name, normal, diffuse, env, 0xffffffffu, 0xffffffffu, 0x41400000u, 0u}) u32(w);
    auto layers = eqg_character::parse_layers(data);
    REQUIRE(layers.size() == 1);
    CHECK(layers[0].name == "C_GUS_S01_M01");
    CHECK(layers[0].diffuse == "C_GUS_BD_S01_C.DDS");
    CHECK(layers[0].normal == "C_GUS_BD_S00_N.DDS");
    CHECK(layers[0].environment == "C_GUS_EVMP_S05_E.DDS");
    REQUIRE(layers[0].shininess);
    REQUIRE(layers[0].env_strength);
    CHECK(*layers[0].shininess == 12.0f);
    CHECK(*layers[0].env_strength == 0.0f);
    auto version3 = data;
    version3[4] = std::byte{3};
    version3.resize(version3.size() - 4);
    auto v3 = eqg_character::parse_layers(version3);
    REQUIRE(v3.size() == 1);
    CHECK(v3[0].shininess == 12.0f);
    CHECK(v3[0].env_strength == 1.0f);
    auto truncated = data;
    truncated.pop_back();
    CHECK_THROWS(eqg_character::parse_layers(truncated));
    auto nonfinite = data;
    nonfinite[nonfinite.size() - 2] = std::byte{0x80};
    nonfinite[nonfinite.size() - 1] = std::byte{0x7f};
    CHECK_THROWS(eqg_character::parse_layers(nonfinite));
    data[4] = std::byte{9}; // unknown version
    CHECK_THROWS(eqg_character::parse_layers(data));
    // Material i (file order) takes layer M<i + 1>.
    CHECK(eqg_character::layer_name("gus", 1, 0) == "C_GUS_S01_M01");
    CHECK(eqg_character::layer_name("GUS", 4, 1) == "C_GUS_S04_M02");
}

TEST_CASE("EQG texture variants come from the model's .lay layers" * doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    auto lib = CharacterLibrary::load(game, "");
    auto gus = lib.model("GUS"); // race 549, the small goo
    if (!gus) return;            // an install without gus.eqg
    auto diffuse = [&](int texture) {
        game::Appearance a;
        a.texture = static_cast<std::uint8_t>(texture);
        auto m = lib.dress(*gus, a);
        std::map<std::string, std::string> out; // material name -> lower-case texture
        if (m)
            for (const auto& mat : m->materials)
                if (!mat.frames.empty()) {
                    std::string f = mat.frames.front();
                    for (char& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    out[mat.name] = f;
                }
        return out;
    };
    // Texture 1: the green body (C_GUS_S01_M01), the debris keeps c_gus_gb_s00 (M02).
    auto t1 = diffuse(1);
    CHECK(t1["GUS_m00"] == "c_gus_bd_s01_c.dds");
    CHECK(t1["GUS_m01"] == "c_gus_gb_s00_c.dds");
    // Texture 9 has no layer, no c_gus_*_s09 file: unchanged.
    CHECK(diffuse(9)["GUS_m00"] == "c_gus_bd_s00_c.dds");
    // Textures 4 and 5 are the reference folder's layers; a live install's dress them otherwise.
    if (!hailstone::test::pinned_values("GUS textures 4 and 5")) return;
    // Texture 4: the black set on body and debris, not c_gus_bd_s04_c.dds.
    auto t4 = diffuse(4);
    CHECK(t4["GUS_m00"] == "c_gus_bk_s04_c.dds");
    CHECK(t4["GUS_m01"] == "c_gus_bk_s04_c.dds");
    // Texture 5: mercury.
    CHECK(diffuse(5)["GUS_m00"] == "c_gus_ev_s05_c.dds");
}

TEST_CASE("dressing classic, Luclin and EQG models from the game files" * doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    auto lib = CharacterLibrary::load(game, "");
    auto hum = lib.model("HUM");
    REQUIRE(hum);
    CHECK_FALSE(hum->luclin);

    auto frames = [](const CharacterMesh& m) {
        std::vector<std::string> out;
        for (const auto& mat : m.materials)
            for (const auto& f : mat.frames) out.push_back(f);
        return out;
    };
    auto has = [](const std::vector<std::string>& v, const std::string& s) {
        return std::find(v.begin(), v.end(), s) != v.end();
    };

    // Plate (3) on every body slot: HUMCH0301 replaces HUMCH0001 ...
    game::Appearance plate;
    for (int s = 1; s <= 6; ++s) plate.material[static_cast<std::size_t>(s)] = 3;
    plate.tint[1] = 0xffff0000u;
    auto m = lib.dress(*hum, plate);
    REQUIRE(m);
    auto f = frames(*m);
    CHECK(has(f, "HUMCH0301.BMP"));
    CHECK_FALSE(has(f, "HUMCH0001.BMP"));
    // ... tinted, while the bare head stays untinted.
    for (std::size_t i = 0; i < m->materials.size(); ++i) {
        const auto& fr = m->materials[i].frames.front();
        if (fr.starts_with("HUMCH03")) {
            CHECK(m->tints[i] == 0xffff0000u);
            CHECK(m->materials[i].armor);
        }
        if (fr.starts_with("HUMHE00")) {
            CHECK(m->tints[i] == 0u);
            CHECK_FALSE(m->materials[i].armor);
        }
    }
    // The same appearance is cached.
    CHECK(lib.dress(*hum, plate) == m);

    // Face 1 is the tens digit of the head pieces: HUMHE0011.
    game::Appearance face;
    face.face = 1;
    CHECK(has(frames(*lib.dress(*hum, face)), "HUMHE0011.BMP"));

    // A robe swaps the body mesh for HUM01 and uses CLK textures.
    game::Appearance robe;
    robe.material[1] = 10;
    auto r = frames(*lib.dress(*hum, robe));
    CHECK(std::any_of(r.begin(), r.end(), [](const std::string& s) { return s.starts_with("CLK04"); }));

    // Held items hang off the hand bones: IT1 adds geometry bound to R_POINT.
    REQUIRE(lib.has_item(1));
    game::Appearance armed;
    armed.material[7] = 1;
    auto w = lib.dress(*hum, armed);
    REQUIRE(w);
    auto plain = lib.dress(*hum, game::Appearance{});
    CHECK(w->vertices.size() > plain->vertices.size());
    REQUIRE(w->materials.size() > plain->materials.size());
    for (std::size_t i = plain->materials.size(); i < w->materials.size(); ++i)
        CHECK_FALSE(w->materials[i].armor);
    int hand = hum->find_bone("R_POINT_TRACK");
    CHECK(hand >= 0);
    CHECK(w->vertices.back().bones[0] == hand);
    CHECK(hum->find_bone("HAIR_POINT_TRACK") != hand);

    // EQG: Qeynos guards (race 566 HNM) and rodents (415 RTN).
    auto hnm = lib.model("HNM");
    REQUIRE(hnm);
    CHECK(hnm->eqg);
    CHECK(hnm->inverse_bind.size() == hnm->bone_names.size());
    CHECK(hnm->clip("P01"));
    CHECK(hnm->clip("L01"));
    CHECK(hnm->animation_donor == "HUM");
    game::Appearance tex;
    tex.texture = 3;
    auto hf = frames(*lib.dress(*hnm, tex));
    CHECK(has(hf, "c_hnm_bd_s03_c.dds"));
    auto rtn = lib.model("RTN");
    REQUIRE(rtn);
    CHECK(rtn->clip("L01"));
    CHECK(rtn->bounds_min.z > -0.1f); // origin at the feet

    // Luclin humans: layered materials.
    auto luclin = CharacterLibrary::load(game, "", true);
    auto lhum = luclin.model("HUM");
    REQUIRE(lhum);
    CHECK(lhum->luclin);
    CHECK(lhum->clip("C01")); // aliased from C01A
    // Luclin humans: SwapBodyMaterial puts HUMCH0301_MDF on the chest, a
    // skin and an armour layer (SkinMeshLuclin's two textures), with the tint.
    auto ld = luclin.dress(*lhum, plate);
    REQUIRE(ld);
    bool chest = false;
    for (std::size_t i = 0; i < ld->materials.size(); ++i)
        if (ld->materials[i].name == "HUMCH0301_MDF") {
            chest = true;
            CHECK_FALSE(ld->materials[i].tint_layer.empty());
            CHECK(ld->materials[i].armor);
            CHECK(ld->tints[i] == 0xffff0000u);
        }
    CHECK(chest);
    // Luclin hair: IT1000 + style + the race offset, tinted from the 24-colour table.
    game::Appearance hair;
    hair.hair_style = 1;
    hair.hair_color = 10; // 0xfbff81
    auto lh = luclin.dress(*lhum, hair);
    REQUIRE(lh);
    CHECK(std::find(lh->tints.begin(), lh->tints.end(), 0xfffbff81u) != lh->tints.end());
    // Drakkin: the tattoo takes the heritage's BASE_COLOR (Atathus the Red, 0xc80000).
    if (auto dkm = luclin.model("DKM")) {
        game::Appearance d;
        d.drakkin_heritage = 0;
        d.drakkin_tattoo = 3;
        auto dd = luclin.dress(*dkm, d);
        REQUIRE(dd);
        CHECK(std::find(dd->tints.begin(), dd->tints.end(), 0xffc80000u) != dd->tints.end());
    }
}

TEST_CASE("armour tints a classic body slot only where the model has that variant's texture" *
          doctest::skip(!hailstone::test::game_dir())) {
    // SKE's chest variants differ between game folders (one has 00..04, a server's own files may have only 00 and
    // 01), so each of materials 1..9 is checked against what this folder's SKE has: a variant whose SKECH<vv>
    // texture is there takes the colour; one that is not makes ReplaceMaterial fail and the chest stays as it was,
    // untinted. (A skeleton spawn's armour colours are dropped before dressing: game::drawn_appearance.)
    auto lib = CharacterLibrary::load(*hailstone::test::game_dir(), "");
    auto ske = lib.model("SKE");
    REQUIRE(ske);
    REQUIRE_FALSE(ske->luclin);
    int present = 0, missing = 0;
    for (std::uint32_t v = 1; v <= 9; ++v) { // 10..16 are robes, which use other variants
        CAPTURE(v);
        game::Appearance a;
        a.material[game::kSlotChest] = v;
        a.tint[game::kSlotChest] = 0xffff0000u;
        auto m = lib.dress(*ske, a);
        REQUIRE(m);
        const std::string variant = std::format("SKECH{:02}", v);
        bool swapped = false;
        std::vector<std::uint32_t> tints;
        for (std::size_t i = 0; i < m->materials.size(); ++i) {
            const std::string& frame = m->materials[i].frames.front();
            if (!frame.starts_with("SKECH")) continue;
            tints.push_back(m->tints[i]);
            swapped = swapped || frame.starts_with(variant);
        }
        REQUIRE_FALSE(tints.empty());
        ++(swapped ? present : missing);
        for (auto t : tints) CHECK(t == (swapped ? 0xffff0000u : 0u));
    }
    CHECK(missing > 0); // no folder's SKE has chest variants up to 09
    MESSAGE("SKE chest variants 1..9 in this folder: ", present, " present, ", missing, " missing");
}

TEST_CASE("a Luclin robe's sleeves sit on the body's forearms" * doctest::skip(!hailstone::test::game_dir())) {
    // CHierarchicalActor::AttachToHostBones @0x10043e10: the robe's bones take the body bones' matrices of the same
    // names. IT4336's skeleton (the High Elf female's robe 10) holds its sleeve bones (FOROBEARML1..4) away from the
    // body's rest pose; posed by the robe's own rest pose, the sleeves hung detached about 1.4 units below the arms.
    auto lib = CharacterLibrary::load(*hailstone::test::game_dir(), "", true);
    auto hif = lib.model("HIF");
    REQUIRE(hif);
    REQUIRE(hif->luclin);
    game::Appearance robe;
    robe.material[1] = 10;
    auto mesh = lib.dress(*hif, robe);
    REQUIRE(mesh);
    std::vector<glm::mat4> world;
    hif->sample(*hif->clip(""), 0.0f, false, world);
    int forearm = -1, hand = -1;
    std::vector<int> sleeve;
    for (std::size_t i = 0; i < hif->bone_names.size(); ++i) {
        if (hif->bone_names[i] == "HIFFOFOREARML_TRACK") forearm = static_cast<int>(i);
        if (hif->bone_names[i] == "HIFFIHANDL_TRACK") hand = static_cast<int>(i);
        if (hif->bone_names[i].starts_with("HIFFOROBEARML")) sleeve.push_back(static_cast<int>(i));
    }
    REQUIRE(forearm >= 0);
    REQUIRE(hand >= 0);
    REQUIRE(sleeve.size() == 4);
    // Distance from the forearm: the segment from the elbow to the wrist.
    const glm::vec3 elbow(world[static_cast<std::size_t>(forearm)][3]);
    const glm::vec3 wrist(world[static_cast<std::size_t>(hand)][3]);
    std::size_t on_sleeve = 0;
    float farthest = 0.0f;
    for (const auto& v : mesh->vertices) {
        if (std::find(sleeve.begin(), sleeve.end(), static_cast<int>(v.bones[0])) == sleeve.end()) continue;
        ++on_sleeve;
        glm::vec3 p(world[v.bones[0]] * glm::vec4(v.position, 1.0f));
        float t = std::clamp(glm::dot(p - elbow, wrist - elbow) / glm::dot(wrist - elbow, wrist - elbow), 0.0f, 1.0f);
        farthest = std::max(farthest, glm::length(p - (elbow + t * (wrist - elbow))));
    }
    CHECK(on_sleeve > 0);
    CHECK(farthest < 0.6f); // the bell sleeve flares to 0.49; it hung 1.39 away
}

TEST_CASE("SwapHead's head materials 0xf0..0xff (0x40a5b0)") {
    using hailstone::game::head_model;
    using hailstone::game::map_head_material;
    CHECK(map_head_material(1, 0, 0xf0) == 0x273);
    CHECK(map_head_material(1, 1, 0xf0) == 0x26c);
    CHECK(map_head_material(2, 0, 0xf0) == 0x219); // Barbarian: the shared helm
    CHECK(map_head_material(2, 1, 0xf1) == 0x212);
    CHECK(map_head_material(10, 0, 0xf1) == 0x286);
    CHECK(map_head_material(6, 0, 0xf1) == 3);
    CHECK(map_head_material(75, 0, 0xf0) == 0xf0); // not a PC race
    // 0xf0 on a human: item IT627 on the head point, head HE00.
    auto h = head_model(1, 0, 0xf0);
    CHECK(h.item == 0x273);
    CHECK(h.variant == 0);
    // 0xf1: head 3; 7: head 2 (3 for Iksar).
    CHECK(head_model(1, 0, 0xf1).variant == 3);
    CHECK(head_model(1, 0, 7).variant == 2);
    CHECK(head_model(128, 0, 7).variant == 3);
    // A non-PC race's 0xf5 stays >= 0xf0: IT245 with HE00.
    h = head_model(75, 0, 0xf5);
    CHECK(h.item == 0xf5);
    // Vah Shir: helmets are items.
    CHECK(head_model(130, 0, 2).item == 0x29b);
    CHECK(head_model(130, 1, 0xf0).item == 0x297);
    CHECK(head_model(130, 0, 5).item == 0);
}

TEST_CASE("appearance tables: colour tables, NewArmorTagData, NewArmorAdjData") {
    auto t = hailstone::game::ColorTable::parse("[Data]\r\nNumber=3\r\nValue1=255\r\nValue3=0\r\n");
    REQUIRE(t.values.size() == 3);
    CHECK(t.values[0] == 0xff0000ffu);
    CHECK(t.values[1] == 0xffffffffu); // missing: 0xffffff
    CHECK(t.values[2] == 0xff000000u);
    CHECK(hailstone::game::npc_tint_entry(3, 3) == 2);
    CHECK_FALSE(hailstone::game::npc_tint_entry(4, 3));
    CHECK_FALSE(hailstone::game::npc_tint_entry(0, 3));
    // A forged Number fills no more than the client's bound.
    auto forged = hailstone::game::ColorTable::parse("[Data]\nNumber=9223372036854775807\nValue2=1\n");
    CHECK(forged.values.size() == static_cast<std::size_t>(hailstone::game::ColorTable::kMaxEntries));
    CHECK(forged.values[1] == 0xff000001u);
    CHECK(hailstone::game::ColorTable::parse("[Data]\nNumber=-5\n").values.empty());

    hailstone::game::NewArmorTables a;
    a.parse_tags("#ID\tTag\n2000\tL\t14100\t\t\t\t\t# Helm\r\n2000\tLF\t14179\t\t\t\t\t# female\r\n"
                 "2000\tN\t14162\t\t-1\t\t\r\n2005\tL\t14108\t\t\t\t1\r\n");
    CHECK(a.find_tag(2000, "HUM")->it_number == 14100);
    CHECK(a.find_tag(2000, "HUF")->it_number == 14179); // a later line replaces the record
    CHECK(a.find_tag(2000, "DKM")->ignore_adjustment);
    CHECK_FALSE(a.find_tag(2000, "GBN"));
    CHECK(a.find_tag(2005, "ELF")->hide_mesh);
    a.parse_adjustments("BAF,12,2.0,1.0,1.0,0.5,0.0,0.0,90.0,0.0,0.0\n");
    const auto* m = a.find_adjustment(12, 0, "BAF");
    REQUIRE(m);
    // Yaw 90 (about Y): row 0 = (cos, 0, -sin) * 2 -> column 0 = (0, 0, -2); translation (0.5, 0, 0).
    CHECK(m->matrix[0] == doctest::Approx(0.0f).epsilon(1e-5));
    CHECK(m->matrix[2] == doctest::Approx(-2.0f));
    CHECK(m->matrix[12] == doctest::Approx(0.5f));
}

namespace {

// A Luclin model's palette for the face and eye functions: material names by palette entry, the
// replace calls they make and which materials are "loaded".
struct FaceEnv : hailstone::game::ActorEnv {
    std::vector<std::string> palette;
    std::vector<std::string> calls;
    std::vector<std::pair<std::string, std::uint32_t>> attached;
    int generic_attachments = 0;
    int armor_attachments = 0;
    bool new_model() override { return false; }
    bool has_dag(std::int32_t) override { return true; }
    bool has_part(std::int32_t) override { return false; }
    std::optional<std::string> part_object(std::int32_t) override { return std::nullopt; }
    bool mesh_hidden(std::int32_t) override { return false; }
    bool attach(std::int32_t dag, const std::string& name, const hailstone::game::NewArmorAdjustment*) override {
        ++generic_attachments;
        attached.emplace_back(name, static_cast<std::uint32_t>(dag));
        return true;
    }
    bool attach_armor(std::int32_t dag, const std::string& name, const hailstone::game::NewArmorAdjustment*) override {
        ++armor_attachments;
        attached.emplace_back(name, static_cast<std::uint32_t>(dag));
        return true;
    }
    void tint_part(std::int32_t, std::uint32_t) override {}
    void overlay_part(std::int32_t, const std::string&) override {}
    bool replace_material(const std::string& from, const std::string& to, std::uint32_t color) override {
        calls.push_back(std::format("{}>{}#{:x}", from, to, color));
        for (auto& p : palette)
            if (p == from) {
                p = to;
                return true;
            }
        return false;
    }
    void show_part(std::int32_t, std::uint8_t, std::int32_t) override {}
    void robe_tint(std::int32_t, std::uint32_t) override {}
    void robe_off(const std::string&) override {}
    void robe_mesh(std::int32_t, const std::string&) override {}
    std::optional<hailstone::game::NewArmorTag> find_new_armor_tag(std::uint32_t, const std::string&) override {
        return std::nullopt;
    }
    const hailstone::game::NewArmorAdjustment* find_adjustment(std::int32_t, std::int32_t, const std::string&) override {
        return nullptr;
    }
    std::uint32_t customization_hair_color(const hailstone::game::ActorLook&, std::uint8_t) override { return 0; }
    void find_eye_materials(std::int32_t& left, std::int32_t& right, bool halfling_male, bool froglok) override {
        for (std::size_t i = 0; i < palette.size(); ++i) {
            std::string_view rest = std::string_view(palette[i]).substr(3);
            if (rest.starts_with("L_EYE")) left = static_cast<std::int32_t>(i);
            else if (rest.starts_with("R_EYE")) right = static_cast<std::int32_t>(i);
            else if (halfling_male && rest.starts_with("R_01")) right = static_cast<std::int32_t>(i);
            else if (froglok && std::string_view(palette[i]).substr(4).starts_with("EYE"))
                left = right = static_cast<std::int32_t>(i);
        }
    }
    bool set_eye_texture(std::uint32_t number, std::int32_t index) override {
        if (index < 0 || static_cast<std::size_t>(index) >= palette.size()) return false;
        palette[static_cast<std::size_t>(index)] = std::format("CHR_EYE{:03}_MDF", number);
        return true;
    }
};

hailstone::game::ActorLook luclin_look(std::int32_t race, std::uint8_t gender, const char* code) {
    hailstone::game::ActorLook look;
    look.race = race;
    look.gender = gender;
    look.code = code;
    look.luclin_model = true;
    return look;
}

} // namespace

namespace {

// A new-style model whose every part exists: UpdateNewArmorSlot's texture and overlay names.
struct ArmorEnv : FaceEnv {
    std::vector<std::string> overlays;
    bool new_model() override { return true; }
    bool has_part(std::int32_t) override { return true; }
    std::optional<std::string> part_object(std::int32_t) override { return std::string("CH"); }
    void overlay_part(std::int32_t, const std::string& name) override { overlays.push_back(name); }
};

} // namespace

TEST_CASE("armour record words 2 and 3 dress as the variation and the overlay material (ActorClient +0x8c)") {
    using namespace hailstone::game;
    hailstone::assets::CharacterModel model;
    model.code = "DRF";
    Appearance a;
    a.material[kSlotChest] = 2;
    a.material_variation[kSlotChest] = 3; // EQEmu Unknown1: ArmorProperties variation (+4)
    a.elite_material[kSlotChest] = 5;     // EQEmu EliteMaterial: ArmorProperties material (+8)
    a.new_armor_type[kSlotChest] = 9;     // newArmorType (+0x10)
    AppearanceData data;
    ActorLook look = hailstone::assets::detail::look_of(model, a, &data);
    CHECK(look.armor[kSlotChest].variation == 3);
    CHECK(look.armor[kSlotChest].material2 == 5);
    CHECK(look.armor[kSlotChest].new_armor_type == 9);
    ArmorEnv env;
    update_new_armor_slot(look, env, kSlotChest);
    REQUIRE_FALSE(env.attached.empty());
    CHECK(env.attached.front().first == "DRF_02_03_CH");
    REQUIRE(env.overlays.size() == 1);
    CHECK(env.overlays.front() == "A_DRF_02_03_S05");
    // Without the elite word there is no overlay, and variation 0 names the base texture.
    a.material_variation[kSlotChest] = 0;
    a.elite_material[kSlotChest] = 0;
    look = hailstone::assets::detail::look_of(model, a, &data);
    ArmorEnv bare;
    update_new_armor_slot(look, bare, kSlotChest);
    REQUIRE_FALSE(bare.attached.empty());
    CHECK(bare.attached.front().first == "DRF_02_00_CH");
    CHECK(bare.overlays.empty());
}

TEST_CASE("hero's forge attachment routing is scoped to resolved armor tags on both model families") {
    using namespace hailstone::game;
    struct TaggedEnv : ArmorEnv {
        bool modern = false;
        bool new_model() override { return modern; }
        std::optional<NewArmorTag> find_new_armor_tag(std::uint32_t id, const std::string&) override {
            if (id != 9) return std::nullopt;
            NewArmorTag tag;
            tag.it_number = 101;
            tag.it_pair = 102;
            return tag;
        }
    };
    for (bool modern : {false, true}) {
        for (bool filtered : {false, true}) {
            TaggedEnv env;
            env.modern = modern;
            ActorLook look = luclin_look(1, 0, "HUM");
            look.new_armor_filtered = filtered;
            look.armor[3].material = 1;
            look.armor[3].new_armor_id = 9;
            apply_armor_texture(look, env, 3);
            REQUIRE(env.attached.size() == 2);
            CHECK(env.armor_attachments == (filtered ? 0 : 2));
            CHECK(env.generic_attachments == (filtered ? 2 : 0));
            if (!filtered) {
                CHECK(env.attached[0].first == "IT101");
                CHECK(env.attached[1].first == "IT102");
            }
        }
        TaggedEnv normal;
        normal.modern = modern;
        ActorLook look = luclin_look(1, 0, "HUM");
        look.armor[3].material = 1;
        apply_armor_texture(look, normal, 3);
        CHECK(normal.armor_attachments == 0);
        CHECK(normal.generic_attachments == 2);
    }
}

TEST_CASE("Luclin Hero's Forge hides a paired body slot only when the requested meshes are built"
          * doctest::skip(!std::getenv("EQ_LIVE_DIR"))) {
    auto library = CharacterLibrary::load(GameDir(std::getenv("EQ_LIVE_DIR")), "", true);
    auto data = std::make_shared<game::AppearanceData>(*library.appearance_data());
    data->set_new_armor_filter(game::kNewArmorAllBits);
    const auto shoulders = data->new_armor.find_tag(10802, "DAF");
    REQUIRE(shoulders);
    REQUIRE(shoulders->it_number > 0);
    REQUIRE(shoulders->it_pair > 0);
    constexpr std::uint32_t incomplete = 1000000001;
    constexpr std::uint32_t complete = 1000000002;
    constexpr std::uint32_t unpaired = 1000000003;
    constexpr std::int32_t missing_model = 1000000004;
    const auto add_tag = [&](std::uint32_t id, std::int32_t pair) {
        data->new_armor.parse_tags(std::format("{}\tDAF\t{}\t{}\t-1\t\t1\n", id, shoulders->it_number, pair));
    };
    add_tag(incomplete, missing_model);
    add_tag(complete, shoulders->it_pair);
    add_tag(unpaired, 0);
    library.set_appearance_data(data);
    const auto model = library.model("DAF");
    REQUIRE(model);
    REQUIRE(model->luclin);

    game::Appearance appearance;
    appearance.material[game::kSlotArms] = 3;
    for (auto armor : {0u, incomplete, complete, unpaired}) {
        CAPTURE(armor);
        appearance.hero_forge[game::kSlotArms] = armor;
        const auto mesh = library.dress(*model, appearance);
        REQUIRE(mesh);
        const bool base_arms = std::ranges::any_of(mesh->parts, [&](const MeshPart& part) {
            return mesh->materials[part.material].name.starts_with("DAFUA");
        });
        CHECK(base_arms == (armor == 0 || armor == incomplete));
        CHECK(mesh->skin_bindings.empty() == (armor == 0));
    }
}

TEST_CASE("new-style armor falls back on the side where a hero's forge model is unavailable") {
    using namespace hailstone::game;
    struct MissingPartEnv : ArmorEnv {
        NewArmorTag tag{101, 102, true, true, false};
        std::vector<std::string> requested;
        std::map<std::int32_t, std::uint32_t> tints;
        bool armor_part_available(const std::string& name) override {
            requested.push_back(name);
            return name == "IT102";
        }
        std::optional<NewArmorTag> find_new_armor_tag(std::uint32_t, const std::string&) override { return tag; }
        void tint_part(std::int32_t dag, std::uint32_t color) override { tints[dag] = color; }
    };

    ActorLook look;
    look.code = "DRF";
    look.armor[kSlotWrists].new_armor_id = 9;
    look.armor[kSlotWrists].material = 2;
    look.armor[kSlotWrists].variation = 3;
    look.armor[kSlotWrists].material2 = 5;
    look.tint[kSlotWrists] = 0xff112233;
    MissingPartEnv fitted;
    update_new_armor_slot(look, fitted, kSlotWrists);
    REQUIRE(fitted.attached.size() == 2);
    CHECK(fitted.requested == std::vector<std::string>{"IT101", "IT102"});
    CHECK(fitted.attached[0].first == "DRF_02_03_CH");
    CHECK(fitted.attached[1].first == "IT102");
    CHECK(fitted.generic_attachments == 1);
    CHECK(fitted.armor_attachments == 1);
    CHECK(fitted.tints.at(13) == 0xff112233);
    CHECK(fitted.tints.at(12) == 0xff000000);
    CHECK(fitted.overlays == std::vector<std::string>{"A_DRF_02_03_S05", "A_DRF_02_03_S05"});

    MissingPartEnv unpaired;
    unpaired.tag.it_pair = 0;
    update_new_armor_slot(look, unpaired, kSlotWrists);
    REQUIRE(unpaired.attached.size() == 2);
    CHECK(unpaired.attached[1].first == "IT0");
    CHECK(unpaired.requested == std::vector<std::string>{"IT101"});

    look.armor[kSlotHead].new_armor_id = 9;
    look.armor[kSlotHead].material = 2;
    MissingPartEnv helm;
    update_new_armor_slot(look, helm, kSlotHead);
    REQUIRE(helm.attached.size() == 2);
    CHECK(helm.attached[0].first == "DRF_02_00_CH");
    CHECK(helm.attached[1].first.empty()); // the ordinary helm covers the hair
}

TEST_CASE("a robe-material chest with a hero's forge set still shows the forge arms and legs") {
    using namespace hailstone::game;
    // PlayerClient::HandleMaterialEx @0x594e50: a slot with a forge id, the filter clear, on a Luclin or new-style
    // model is drawn in the record's +0x10 new armour type (0 from EQEmu), and the robe test of ApplyArmorTexture
    // reads that recorded chest material. So a robe-material chest (16) under a forge chest is no robe and the
    // forge arms and legs show; with no forge chest the robe rules stand.
    struct ForgeEnv : ArmorEnv {
        bool modern = false;
        bool new_model() override { return modern; }
        std::optional<NewArmorTag> find_new_armor_tag(std::uint32_t id, const std::string&) override {
            if (id < 9700 || id > 9706) return std::nullopt;
            NewArmorTag tag;
            tag.it_number = static_cast<std::int32_t>(id);
            tag.it_pair = static_cast<std::int32_t>(id);
            return tag;
        }
    };
    auto attached = [](const ForgeEnv& env, const std::string& name) {
        for (const auto& a : env.attached)
            if (a.first == name) return true;
        return false;
    };
    for (bool modern : {false, true}) {
        for (bool forge_chest : {true, false}) {
            ForgeEnv env;
            env.modern = modern;
            ActorLook look = luclin_look(1, 0, "HUM"); // race 1, male
            look.armor[kSlotChest].material = 16;      // a robe material
            look.armor[kSlotChest].new_armor_id = forge_chest ? 9701 : 0;
            look.armor[kSlotArms].material = 1;
            look.armor[kSlotArms].new_armor_id = 9702;
            look.armor[kSlotLegs].material = 1;
            look.armor[kSlotLegs].new_armor_id = 9705;
            look.armor[kSlotFeet].material = 1;
            look.armor[kSlotFeet].new_armor_id = 9706;
            apply_armor_texture(look, env, -1);
            CHECK(attached(env, "IT9702") == forge_chest);
            CHECK(attached(env, "IT9705") == forge_chest);
            CHECK(attached(env, "IT9706") == forge_chest);
        }
        // The filter hiding the forge chest brings the robe rules back:
        // the robe is what is drawn then, and it covers arms and legs.
        ForgeEnv env;
        env.modern = modern;
        ActorLook look = luclin_look(1, 0, "HUM");
        look.new_armor_filtered = true;
        look.armor[kSlotChest].material = 16;
        look.armor[kSlotChest].new_armor_id = 9701;
        look.armor[kSlotArms].new_armor_id = 9702;
        look.armor[kSlotLegs].new_armor_id = 9705;
        apply_armor_texture(look, env, -1);
        CHECK_FALSE(attached(env, "IT9702"));
        CHECK_FALSE(attached(env, "IT9705"));
    }
    auto robe_set = [](ActorLook& look, std::uint32_t chest_id, std::uint32_t chest_type) {
        look.armor[kSlotChest].material = 16;
        look.armor[kSlotChest].new_armor_id = chest_id;
        look.armor[kSlotChest].new_armor_type = chest_type;
        look.armor[kSlotArms].material = 1;
        look.armor[kSlotArms].new_armor_id = 9702;
        look.armor[kSlotLegs].material = 1;
        look.armor[kSlotLegs].new_armor_id = 9705;
    };
    {
        // A forge chest id with no tag for the model still replaces the material: no robe, the arms show.
        ForgeEnv env;
        ActorLook look = luclin_look(1, 0, "HUM");
        robe_set(look, 99999, 0);
        apply_armor_texture(look, env, -1);
        CHECK(attached(env, "IT9702"));
        CHECK(attached(env, "IT9705"));
    }
    {
        // A forge chest whose +0x10 new armour type is itself a robe material (10..16) is worn as a robe.
        ForgeEnv env;
        ActorLook look = luclin_look(1, 0, "HUM");
        robe_set(look, 9701, 12);
        apply_armor_texture(look, env, -1);
        CHECK_FALSE(attached(env, "IT9702"));
        CHECK_FALSE(attached(env, "IT9705"));
    }
    {
        // On a model neither Luclin nor new-style the handler drops the forge id: the robe material stands.
        ForgeEnv env;
        ActorLook look = luclin_look(1, 0, "HUM");
        look.luclin_model = false;
        robe_set(look, 9701, 0);
        apply_armor_texture(look, env, -1);
        CHECK_FALSE(attached(env, "IT9702"));
        CHECK_FALSE(attached(env, "IT9705"));
    }
}

TEST_CASE("SwapFace names the Luclin head materials by face variant and index") {
    using namespace hailstone::game;
    FaceEnv env;
    env.palette = {"HUMHE0001_MDF", "HUMHE0004_MDF", "HUMHE0005_MDF", "HUML_EYE_MDF", "HUMR_EYE_MDF"};
    ActorLook look = luclin_look(1, 0, "HUM");
    // Face 13: variant 1, index 3; a human steps pieces 1, 4 and 5.
    CHECK(swap_face(look, env, 13, 0, 1) == 1);
    CHECK(env.palette[0] == "HUMHE0131_MDF");
    CHECK(env.palette[1] == "HUMHE0134_MDF");
    CHECK(env.palette[2] == "HUMHE0135_MDF");
    CHECK(look.face == 13);
    CHECK(look.face_variant == 3);
    // Back to face 2 from 13.
    env.calls.clear();
    CHECK(swap_face(look, env, 2, 13, 1) == 1);
    CHECK(env.palette[0] == "HUMHE0021_MDF");
    CHECK(env.calls.front() == "HUMHE0131_MDF>HUMHE0021_MDF#0");
    // Male elves and female dwarves: the beard colour tints pieces 1 and 3 of a variant face.
    FaceEnv dwarf;
    dwarf.palette = {"DWFHE0001_MDF", "DWFHE0003_MDF", "DWFHE0004_MDF", "DWFHE0005_MDF"};
    ActorLook d = luclin_look(8, 1, "DWF");
    d.beard_color = 4;
    CHECK(swap_face(d, dwarf, 11, 0, 1) == 1);
    CHECK(dwarf.calls[0] == std::format("DWFHE0001_MDF>DWFHE0111_MDF#{:x}", kLuclinHairColors[4]));
    CHECK(dwarf.calls[1] == std::format("DWFHE0003_MDF>DWFHE0113_MDF#{:x}", kLuclinHairColors[4]));
    CHECK(dwarf.calls[2] == "DWFHE0004_MDF>DWFHE0114_MDF#0");
    // A variant above 3 on those races is variant 0.
    FaceEnv elf;
    elf.palette = {"ELMHE0001_MDF"};
    ActorLook e = luclin_look(5, 0, "ELM");
    swap_face(e, elf, 42, 0, 1);
    CHECK(elf.palette[0] == "ELMHE0021_MDF");
}

TEST_CASE("Luclin hair and beards attach as features, never as armour (Armor Minimum Brightness)") {
    using namespace hailstone::game;
    // The classic Luclin hair and beards are IT<n> models like armour; attach_feature keeps them out of
    // assets::Material::armor.
    struct FeatureEnv : FaceEnv {
        std::vector<std::string> features;
        bool attach_feature(std::int32_t dag, const std::string& name, const NewArmorAdjustment* adjustment) override {
            features.push_back(name);
            return FaceEnv::attach(dag, name, adjustment);
        }
    };
    FeatureEnv env;
    ActorLook look = luclin_look(1, 0, "HUM"); // a human man: hair and a beard of the first kind
    CHECK(set_fheb(look, env, 2, 2, 0) == 1);
    CHECK(set_fheb(look, env, 1, 4, 0) == 1);
    REQUIRE(env.features.size() == 2);
    CHECK(env.features[0].starts_with("IT1"));
    CHECK(env.features[1].starts_with("IT2"));
    CHECK(env.armor_attachments == 0);
}

TEST_CASE("Luclin eyes: CHR_EYE<colour + race offset> on the eye palette entries, eye patches") {
    using namespace hailstone::game;
    FaceEnv env;
    env.palette = {"HUMHE0001_MDF", "HUML_EYE_MDF", "HUMR_EYE_MDF"};
    ActorLook look = luclin_look(1, 0, "HUM");
    find_eye_materials(look, env);
    CHECK(look.eye_left == 1);
    CHECK(look.eye_right == 2);
    look.eye_color = 5;
    CHECK(set_fheb(look, env, 5, 3, 0) == 1);
    CHECK(env.palette[1] == "CHR_EYE005_MDF");
    CHECK(env.palette[2] == "CHR_EYE005_MDF");
    // Face 3 of a male human (the eye patch) puts material 0xd1 on the right eye.
    look.face = 3;
    CHECK(set_luclin_eye(look, env, true, 5) == 1);
    CHECK(env.palette[2] == "CHR_EYE209_MDF");
    CHECK(look.eye_color2 == 0xd1);
    // Race offsets: an Ogre's colour 2 is CHR_EYE082.
    FaceEnv ogre;
    ogre.palette = {"OGML_EYE_MDF", "OGMR_EYE_MDF"};
    ActorLook o = luclin_look(10, 0, "OGM");
    find_eye_materials(o, ogre);
    CHECK(set_luclin_eye(o, ogre, false, 2) == 1);
    CHECK(ogre.palette[0] == "CHR_EYE082_MDF");
    // No right eye entry or colour 0xff: nothing.
    ActorLook none = luclin_look(1, 0, "HUM");
    CHECK(set_luclin_eye(none, ogre, false, 2) == 0);
    CHECK(set_luclin_eye(o, ogre, false, 0xff) == 0);
    // A male Halfling's right eye is its "R_01" entry; a Froglok's "?EYE" entry is both.
    FaceEnv halfling;
    halfling.palette = {"HAML_EYE_MDF", "HAMR_01_MDF"};
    ActorLook h = luclin_look(11, 0, "HAM");
    find_eye_materials(h, halfling);
    CHECK(h.eye_right == 1);
    FaceEnv frog;
    frog.palette = {"FRMHE0001_MDF", "FRMEEYE_MDF"};
    ActorLook f = luclin_look(330, 0, "FRM");
    find_eye_materials(f, frog);
    CHECK(f.eye_left == 1);
    CHECK(f.eye_right == 1);
}

TEST_CASE("the Options hero's forge choices are the original's nine ActorNewArmorFilter masks") {
    // kArmorFilters @0xb39298: each of the nine is its own choice, by an exact match first (FilterChoice).
    for (int i = 0; i < game::kHeroForgeArmorFilterCount; ++i)
        CHECK(game::hero_forge_armor_index(game::kHeroForgeArmorFilters[static_cast<std::size_t>(i)]) == i);
    CHECK(game::kHeroForgeArmorFilters[4] == 8u);
    CHECK(game::kHeroForgeArmorFilters[8] == 24u); // eqclient.ini's default 24 is All
    // Hailstone's extension: a mask that draws as a choice reads as it, among them the 15 and 31 an earlier
    // build saved for All PCs and All, and 2 alone (the local player's bits carry 2), as My Group.
    CHECK(game::hero_forge_armor_index(15) == 4);
    CHECK(game::hero_forge_armor_index(31) == 8);
    CHECK(game::hero_forge_armor_index(2) == 2);
    // A mask no choice draws as falls to the last, All, as FilterChoice does (never -1).
    CHECK(game::hero_forge_armor_index(0x10) == 8);
    CHECK(game::hero_forge_armor_index(4) == 8);
    // The chosen masks show the kinds their names promise (resolve_new_armor_filter's answer per kind).
    auto shown = [](std::uint32_t filter, std::uint8_t type, bool self, bool group, bool raid) {
        game::Appearance a;
        a.new_armor_bits = game::new_armor_bits(type, self, group, raid);
        game::resolve_new_armor_filter(a, filter);
        return a.new_armor_bits != 0;
    };
    const std::uint32_t me = game::kHeroForgeArmorFilters[1], group = game::kHeroForgeArmorFilters[2],
                        raid = game::kHeroForgeArmorFilters[3], pcs = game::kHeroForgeArmorFilters[4],
                        me_npcs = game::kHeroForgeArmorFilters[5];
    CHECK(shown(me, 0, true, false, false));
    CHECK_FALSE(shown(me, 0, false, true, false));
    CHECK(shown(group, 0, false, true, false));
    CHECK_FALSE(shown(group, 0, false, false, true));
    CHECK(shown(raid, 0, false, false, true));
    CHECK_FALSE(shown(raid, 0, false, false, false));
    CHECK(shown(pcs, 0, false, false, false));
    CHECK_FALSE(shown(pcs, 1, false, false, false));
    CHECK(shown(me_npcs, 1, false, false, false));
    CHECK_FALSE(shown(me_npcs, 0, false, true, false));
    CHECK_FALSE(shown(game::kHeroForgeArmorFilters[0], 0, true, true, true));
    CHECK(shown(game::kHeroForgeArmorFilters[8], 1, false, false, false));
}

TEST_CASE("a hero's forge slot the filter hides keeps its body tint (Luclin legs)" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    auto lib = CharacterLibrary::load(game, "", true);
    auto hum = lib.model("HUM");
    REQUIRE(hum);
    REQUIRE(hum->luclin);
    // The legs are the slot this bites: they have no classic armour piece to fall back on (there is no
    // IT<offset + 4020 + material> actor in the equipment archives), so the body material is the pants.
    auto legs_tints = [](const CharacterMesh& m) {
        std::vector<std::uint32_t> out;
        for (std::size_t i = 0; i < m.materials.size(); ++i)
            if (m.materials[i].name.starts_with("HUMLG")) out.push_back(i < m.tints.size() ? m.tints[i] : 0u);
        return out;
    };
    constexpr std::uint32_t kPink = 0xffb349bau;
    game::Appearance a;
    for (int s = 1; s <= 6; ++s) {
        a.material[static_cast<std::size_t>(s)] = 3; // plate
        a.tint[static_cast<std::size_t>(s)] = kPink;
        a.hero_forge[static_cast<std::size_t>(s)] = 6400 + static_cast<std::uint32_t>(s); // a hero's forge set
    }
    // Filtered out (ActorNewArmorFilter shows the piece for nobody here): the body legs take the dye.
    a.new_armor_bits = 0;
    auto filtered = lib.dress(*hum, a);
    REQUIRE(filtered);
    auto tints = legs_tints(*filtered);
    REQUIRE_FALSE(tints.empty());
    CHECK(std::find(tints.begin(), tints.end(), kPink) != tints.end());
    // Shown (the filter clear), the slot is untinted whether or not the id has a tag for the model:
    // HandleMaterialEx passes "no tint" for any id it keeps, and looks up no tag.
    a.new_armor_bits = game::kNewArmorAllBits;
    for (int s = 1; s <= 6; ++s) a.hero_forge[static_cast<std::size_t>(s)] = 999999;
    auto untagged = lib.dress(*hum, a);
    REQUIRE(untagged);
    tints = legs_tints(*untagged);
    CHECK(std::find(tints.begin(), tints.end(), kPink) == tints.end());
    // A variant piece with no Luclin material of its own (male Half Elf plate shins: HAMLG0303 is only a
    // classic definition in global_chr) still swaps and tints instead of leaving the shin bare.
    auto ham = lib.model("HAM");
    REQUIRE(ham);
    game::Appearance plate;
    for (int s = 1; s <= 6; ++s) {
        plate.material[static_cast<std::size_t>(s)] = 3;
        plate.tint[static_cast<std::size_t>(s)] = kPink;
    }
    auto legs = lib.dress(*ham, plate);
    REQUIRE(legs);
    bool shin = false;
    for (std::size_t i = 0; i < legs->materials.size(); ++i)
        if (legs->materials[i].name == "HAMLG0303_MDF") {
            shin = true;
            CHECK(legs->tints[i] == kPink);
        }
    CHECK(shin);
}

TEST_CASE("a resolved appearance keeps the hero's forge filter it was keyed by, whatever the filter is now") {
    // The renderer collapses new_armor_bits under the filter of its frame (resolve_new_armor_filter) and caches the
    // dressing by them; a worker that dresses it after the player changed the filter must not mix the two.
    assets::CharacterModel model;
    model.code = "HUM";
    game::AppearanceData data;
    data.set_new_armor_filter(0); // None, set after the frame resolved the bits below
    game::Appearance a;
    a.new_armor_bits = game::kNewArmorAllBits;
    CHECK_FALSE(assets::detail::look_of(model, a, &data).new_armor_filtered);
    a.new_armor_bits = 0;
    CHECK(assets::detail::look_of(model, a, &data).new_armor_filtered);
    // Unresolved (character select, previews): the filter in force decides.
    a.new_armor_bits = game::kNewArmorUnknownKind;
    CHECK(assets::detail::look_of(model, a, &data).new_armor_filtered);
    data.set_new_armor_filter(24);
    CHECK_FALSE(assets::detail::look_of(model, a, &data).new_armor_filtered);
}

TEST_CASE("held types: learned for a hand's model, a shield is none, a piercing attack tells a one-handed piercer") {
    using namespace hailstone::game;
    Spawn s;
    s.appearance.material[kSlotPrimary] = 10028;  // a held model
    s.appearance.material[kSlotSecondary] = 10533; // a shield (the stock list)
    HeldTypes h = held_types(s, nullptr);
    CHECK(h.primary == kHeldUnknown); // nothing learned: not known
    CHECK(h.secondary == kHeldNothing);

    // A slashing or blunt attack (C05) does not tell; a primary piercing one (C02) does.
    learn_held_type_from_attack(s, static_cast<std::uint8_t>(AnimationType::ThrowOrOneHandSlash));
    CHECK(held_types(s, nullptr).primary == kHeldUnknown);
    learn_held_type_from_attack(s, static_cast<std::uint8_t>(AnimationType::Piercing));
    CHECK(held_types(s, nullptr).primary == kHeldType1HP);

    // Known only for that model: another weapon in the hand is not known until it shows.
    s.appearance.material[kSlotPrimary] = 10750;
    CHECK(held_types(s, nullptr).primary == kHeldUnknown);
    s.appearance.material[kSlotPrimary] = 0;
    CHECK(held_types(s, nullptr).primary == kHeldNothing);
    learn_held_type_from_attack(s, static_cast<std::uint8_t>(AnimationType::Piercing)); // empty-handed: nothing
    s.appearance.material[kSlotPrimary] = 10750;
    CHECK(held_types(s, nullptr).primary == kHeldUnknown);

    // The local player's, from the inventory (GameConnection::refresh_held_types): any type, either hand.
    s.hand_item_type = {3, 0};
    s.hand_item_model = {10750, 10028};
    s.appearance.material[kSlotSecondary] = 10028;
    h = held_types(s, nullptr);
    CHECK(h.primary == 3);
    CHECK(h.secondary == 0);
}
