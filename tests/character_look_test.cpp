// Character looks (core/character_look.h, app/character_look_model.h): the server.ini text, what it refuses, keeping
// it with the saved characters, and dressing a model from a character select row.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/character_look_model.h"
#include "core/character_look.h"
#include "core/file_writer.h"
#include "core/server_profile.h"
#include "fuzz_support.h"
#include "game/world_state.h"
#include "net/world_packets.h"
#include "scratch_dir.h"

namespace fs = std::filesystem;
using namespace hailstone;
using hailstone::test::ScratchDir;

namespace {

CharacterLook sample_look() {
    CharacterLook look;
    look.race = 1;
    look.class_id = 1;
    look.deity = 396;
    look.face = 3;
    look.hair_style = 2;
    look.hair_color = 1;
    look.texture = 255;
    look.helm = 255;
    look.equip[1].material = 17;
    look.equip[1].tint = 4278190335u;
    return look;
}

// The example from the plan, written out by hand.
constexpr std::string_view kSampleText =
    "1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1:17,0,0,0,0,4278190335";

void rejects(std::string_view text) { CHECK_FALSE(parse_look(text)); }

std::string read_file(const fs::path& file) {
    core::file_writer().flush(file); // note_account_characters saves on the file thread
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

void write_file(const fs::path& file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

} // namespace

TEST_CASE("character look: text round trip") {
    CHECK(look_text(sample_look()) == kSampleText);
    const auto parsed = parse_look(kSampleText);
    REQUIRE(parsed);
    CHECK(*parsed == sample_look());

    // The empty look writes the defaults and no slot.
    CHECK(look_text(CharacterLook{}) == "1 0 0 0 0 0 0 0 0 0 0 0 255 255 0 0 0 0 0");

    // Every field and all nine slots come back as they went in.
    CharacterLook full;
    full.race = 65535;
    full.class_id = 255;
    full.deity = 4294967295u;
    full.gender = 1;
    full.face = 2;
    full.hair_style = 3;
    full.hair_color = 4;
    full.beard = 5;
    full.beard_color = 6;
    full.eye_color1 = 7;
    full.eye_color2 = 8;
    full.texture = 9;
    full.helm = 10;
    full.drakkin_heritage = 11;
    full.drakkin_tattoo = 12;
    full.drakkin_details = 13;
    full.primary_id_file = 14;
    full.secondary_id_file = 15;
    for (std::size_t s = 0; s < full.equip.size(); ++s) {
        full.equip[s].material = static_cast<std::uint32_t>(100 + s);
        full.equip[s].variation = static_cast<std::uint32_t>(200 + s);
        full.equip[s].elite_material = static_cast<std::uint32_t>(300 + s);
        full.equip[s].hero_forge = static_cast<std::uint32_t>(400 + s);
        full.equip[s].new_armor_type = static_cast<std::uint32_t>(500 + s);
        full.equip[s].tint = static_cast<std::uint32_t>(600 + s);
    }
    const std::string text = look_text(full);
    const auto back = parse_look(text);
    REQUIRE(back);
    CHECK(*back == full);
}

TEST_CASE("character look: parse refuses bad text") {
    // Another version.
    rejects("2 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0");
    // Too few and too many header fields.
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 0");
    // Not a number.
    rejects("1 x 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1:x,0,0,0,0,0");
    // Above a u8: 255 is allowed, 256 is not.
    rejects("1 1 256 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0");
    CHECK(parse_look("1 1 255 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0"));
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 256 255 0 0 0 0 0");
    // Above a race: 65535 is allowed, 65536 is not; race 0 is refused.
    rejects("1 65536 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0");
    CHECK(parse_look("1 65535 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0"));
    rejects("1 0 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0");
    // Above a u32: 4294967295 is allowed, 4294967296 is not.
    rejects("1 1 1 4294967296 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0");
    CHECK(parse_look("1 1 1 4294967295 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0"));
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1:1,2,3,4,5,4294967296");
    // Slots: 8 is allowed, 9 is not; a slot twice is refused; wrong field counts and numbers too.
    CHECK(parse_look("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |8:1,2,3,4,5,6"));
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |9:1,2,3,4,5,6");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |19:1,2,3,4,5,6");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |89:1,2,3,4,5,6");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1:1,2,3,4,5,6 |1:7,0,0,0,0,0");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1:1,2,3,4,5");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1:1,2,3,4,5,6,7");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1:1,2,3,4,5,");
    rejects("1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0 |1");
    // Text up to 1024 characters; one more is refused.
    const std::string suffix = " 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0";
    const std::size_t base = std::string("1 1").size() + suffix.size();
    const std::string at_max = "1 " + std::string(1024 - base, '0') + "1" + suffix;
    REQUIRE(at_max.size() == 1024);
    const auto long_ok = parse_look(at_max);
    REQUIRE(long_ok);
    CHECK(long_ok->race == 1);
    rejects(at_max + " ");
}

TEST_CASE("character look: saved with the saved characters") {
    ScratchDir scratch{"charlook"};
    const fs::path servers = scratch.path() / "servers";
    ServerProfile profile;
    profile.id = "box";
    profile.name = "Box";
    profile.host = "play.example.org";
    SavedAccount account;
    account.username = "alt";
    profile.accounts.push_back(account);
    REQUIRE(save_profile(profile, servers));

    const std::string first = look_text(sample_look());
    CharacterLook other = sample_look();
    other.face = 4;
    const std::string second = look_text(other);

    std::vector<SavedCharacter> list{{"Altchar", "", 12, "WAR", first}};
    CHECK(note_account_characters("box", "alt", "World A", list, servers));
    auto loaded = load_profile("box", servers);
    REQUIRE(loaded);
    REQUIRE(loaded->accounts.size() == 1);
    REQUIRE(loaded->accounts[0].characters.size() == 1);
    CHECK(loaded->accounts[0].characters[0].look == first);
    const std::string ini = read_file(profile_ini("box", servers));
    CHECK(ini.find("char:Altchar@World A=12 WAR") != std::string::npos);
    CHECK(ini.find("look:Altchar@World A=" + first) != std::string::npos);
    CHECK(ini.find("char:Altchar") < ini.find("look:Altchar")); // written after char:

    // The same list again changes nothing; another look is saved.
    CHECK_FALSE(note_account_characters("box", "alt", "World A", list, servers));
    list[0].look = second;
    CHECK(note_account_characters("box", "alt", "World A", list, servers));
    loaded = load_profile("box", servers);
    REQUIRE(loaded);
    REQUIRE(loaded->accounts[0].characters.size() == 1);
    CHECK(loaded->accounts[0].characters[0].look == second);

    // Another world's characters and looks stay when this world's list changes.
    const std::vector<SavedCharacter> other_world{{"Faraway", "", 50, "WIZ", first}};
    CHECK(note_account_characters("box", "alt", "World B", other_world, servers));
    CHECK(note_account_characters("box", "alt", "World A", {}, servers));
    loaded = load_profile("box", servers);
    REQUIRE(loaded);
    REQUIRE(loaded->accounts[0].characters.size() == 1);
    CHECK(loaded->accounts[0].characters[0].name == "Faraway");
    CHECK(loaded->accounts[0].characters[0].world == "World B");
    CHECK(loaded->accounts[0].characters[0].look == first);
    const std::string after = read_file(profile_ini("box", servers));
    CHECK(after.find("Altchar") == std::string::npos);
    CHECK(after.find("look:Faraway@World B=" + first) != std::string::npos);

    // A removed character's look leaves server.ini too.
    CHECK(note_account_characters("box", "alt", "World B", {}, servers));
    CHECK(read_file(profile_ini("box", servers)).find("look:") == std::string::npos);
}

TEST_CASE("character look: a profile without a look, or with a broken one, still reads") {
    ScratchDir scratch{"charlookraw"};
    const fs::path servers = scratch.path() / "servers";
    write_file(profile_ini("raw", servers),
               "[Server]\nname=Raw\nhost=play.example.org\nport=5997\n"
               "[Account:alt]\n"
               "char:Plain@World A=10 WAR\n"
               "char:Broken@World A=11 CLR\n"
               "look:Broken@World A=not a look\n"
               "look:Ghost@World A=1 1 1 396 0 3 2 1 0 0 0 0 255 255 0 0 0 0 0\n");
    const auto loaded = load_profile("raw", servers);
    REQUIRE(loaded);
    REQUIRE(loaded->accounts.size() == 1);
    REQUIRE(loaded->accounts[0].characters.size() == 2);
    CHECK(loaded->accounts[0].characters[0].name == "Plain");
    CHECK(loaded->accounts[0].characters[0].look.empty());
    CHECK(loaded->accounts[0].characters[1].name == "Broken");
    CHECK(loaded->accounts[0].characters[1].look.empty()); // a broken look counts as none
}

TEST_CASE("character look: from a character select row and onto a model") {
    net::CharacterSelectEntry e;
    e.name = "Shrouded";
    e.class_ = 1;
    e.race = 4;
    e.level = 50;
    e.shroud_class = 3;
    e.shroud_race = 128;
    e.gender = 1;
    e.face = 5;
    e.hair_style = 2;
    e.hair_color = 7;
    e.beard = 0;
    e.beard_color = 9;
    e.eye_color1 = 10;
    e.eye_color2 = 11;
    e.deity = 396;
    e.unknown15 = 4; // texture
    e.unknown19 = 2; // helm
    e.drakkin_heritage = 12;
    e.drakkin_tattoo = 13;
    e.drakkin_details = 14;
    e.primary_id_file = 102;
    e.secondary_id_file = 555;
    for (std::size_t s = 0; s < e.equip.size(); ++s) {
        e.equip[s].material = static_cast<std::uint32_t>(20 + s);
        e.equip[s].unknown1 = static_cast<std::uint32_t>(30 + s);
        e.equip[s].elite_material = static_cast<std::uint32_t>(40 + s);
        e.equip[s].hero_forge_model = static_cast<std::uint32_t>(50 + s);
        e.equip[s].material2 = static_cast<std::uint32_t>(60 + s);
        e.equip[s].color = 0xff000000u | static_cast<std::uint32_t>(s);
    }

    const CharacterLook look = app::look_of(e);
    CHECK(look.race == 128); // the shroud's
    CHECK(look.class_id == 3);
    CHECK(look.deity == 396);
    CHECK(look.gender == 1);
    CHECK(look.face == 5);
    CHECK(look.hair_style == 2);
    CHECK(look.hair_color == 7);
    CHECK(look.beard == 0);
    CHECK(look.beard_color == 9);
    CHECK(look.eye_color1 == 10);
    CHECK(look.eye_color2 == 11);
    CHECK(look.texture == 4);
    CHECK(look.helm == 2);
    CHECK(look.drakkin_heritage == 12);
    CHECK(look.drakkin_tattoo == 13);
    CHECK(look.drakkin_details == 14);
    CHECK(look.primary_id_file == 102);
    CHECK(look.secondary_id_file == 555);
    for (std::size_t s = 0; s < 7; ++s) {
        CHECK(look.equip[s].material == 20 + s);
        CHECK(look.equip[s].variation == 30 + s);
        CHECK(look.equip[s].elite_material == 40 + s);
        CHECK(look.equip[s].hero_forge == 50 + s);
        CHECK(look.equip[s].new_armor_type == 60 + s);
        CHECK(look.equip[s].tint == (0xff000000u | static_cast<std::uint32_t>(s)));
    }
    CHECK(look.equip[7].material == 102); // the held weapon, not the slot's own material
    CHECK(look.equip[8].material == 555);
    CHECK(look.equip[7].variation == 37);
    CHECK(look.equip[8].tint == (0xff000000u | 8u));
    const auto parsed = parse_look(look_text(look));
    REQUIRE(parsed);
    CHECK(*parsed == look);

    // Without a shroud or a weapon the row's own race and class stay, and an empty held slot is 0.
    net::CharacterSelectEntry plain;
    plain.race = 4;
    plain.class_ = 2;
    plain.equip[7].material = 99;
    plain.primary_id_file = 0;
    plain.secondary_id_file = 0;
    const CharacterLook plain_look = app::look_of(plain);
    CHECK(plain_look.race == 4);
    CHECK(plain_look.class_id == 2);
    CHECK(plain_look.equip[7].material == 0);
    CHECK(plain_look.equip[8].material == 0);

    game::Spawn spawn;
    app::dress_model_player(spawn, look, "Shrouded", 50);
    CHECK(spawn.name == "Shrouded");
    CHECK(spawn.class_id == 3);
    CHECK(spawn.level == 50);
    CHECK(spawn.deity == 396);
    CHECK(spawn.race == 128);
    CHECK(spawn.gender == 1);
    const game::Appearance& a = spawn.appearance;
    CHECK(a.face == 5);
    CHECK(a.beard == 0);
    CHECK(a.beard_color == 9);
    CHECK(a.hair_style == 2);
    CHECK(a.hair_color == 7);
    CHECK(a.eye_color1 == 10);
    CHECK(a.eye_color2 == 11);
    CHECK(a.helm == 2);
    CHECK(a.drakkin_heritage == 12);
    CHECK(a.drakkin_tattoo == 13);
    CHECK(a.drakkin_details == 14);
    CHECK(a.class_id == 3);
    // normalize_appearance: race 128 is a PC-model race, so the body texture goes to slots 1-6 and becomes none.
    CHECK(a.texture == 0xff);
    CHECK(a.material[0] == 20);
    for (std::size_t s = 1; s <= 6; ++s) CHECK(a.material[s] == 4);
    CHECK(a.material[7] == 102);
    CHECK(a.material[8] == 555);
    CHECK(a.material_variation[2] == 32);
    CHECK(a.elite_material[3] == 43);
    CHECK(a.hero_forge[4] == 54);
    CHECK(a.new_armor_type[5] == 65);
    CHECK(a.tint[7] == (0xff000000u | 7u));
}

TEST_CASE("character look: truncated, mutated and random text never throws and accepted looks round trip") {
    const auto raw = std::as_bytes(std::span(kSampleText));
    const fuzz::Bytes seed(raw.begin(), raw.end());
    fuzz::Rng rng(0x100c1a55);
    auto run = [](std::span<const std::byte> input) {
        std::string text;
        for (std::byte b : input) text.push_back(static_cast<char>(b));
        const auto parsed = parse_look(text);
        if (!parsed) return;
        const std::string written = look_text(*parsed);
        const auto again = parse_look(written);
        CHECK(again.has_value());
        if (!again) return;
        CHECK(*again == *parsed);
        CHECK(look_text(*again) == written);
    };
    for (std::size_t size = 0; size <= seed.size(); ++size)
        fuzz::run_case("truncated look", fuzz::Bytes(seed.begin(), seed.begin() + static_cast<std::ptrdiff_t>(size)),
                       fuzz::Throws::Never, run);
    for (int i = 0; i < 300; ++i)
        fuzz::run_case("mutated look", fuzz::mutate(seed, rng), fuzz::Throws::Never, run);
    for (int i = 0; i < 300; ++i)
        fuzz::run_case("random look bytes", fuzz::random_bytes(rng, rng.below(1100)), fuzz::Throws::Never, run);
}
