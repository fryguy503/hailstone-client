// Hailstone's multiclass and multi-pet support in the core (net/game_connection.h): the class masks and the pet
// list a server's extension sets, on a connection with the stock extension.

#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

#include "core/byte_io.h"
#include "core/game_dir.h"
#include "game/pet_buttons.h"
#include "net/game_connection.h"
#include "net/packet_io.h"
#include "net/spell_packets.h"
#include "net/zone_packets.h"

using namespace hailstone;

TEST_CASE("multiclass: the class masks an extension sets") {
    GameDir game;
    net::ConnectionOptions opts;
    net::GameConnection c(game, opts);

    // Character select: by name, 0 = the character's own class only.
    CHECK(c.classes_mask("Bob") == 0);
    CHECK(c.characters_serial() == 0);
    c.set_character_classes("Bob", 0x3);
    CHECK(c.classes_mask("Bob") == 0x3);
    // A change of a mask changes the character list's serial (the character select's rows are built again), the
    // same mask again does not.
    const std::uint32_t serial = c.characters_serial();
    CHECK(serial != 0);
    c.set_character_classes("Bob", 0x3);
    CHECK(c.characters_serial() == serial);
    c.set_character_classes("Bob", 0);
    CHECK(c.classes_mask("Bob") == 0);
    CHECK(c.characters_serial() != serial);
    c.set_character_classes("Bob", 0x5);
    const std::uint32_t before_clear = c.characters_serial();
    c.clear_character_classes();
    CHECK(c.classes_mask("Bob") == 0);
    CHECK(c.characters_serial() != before_clear);

    // The player: the mask set, else the profile's class.
    net::PlayerProfile p;
    p.class_ = 2;
    c.set_profile_for_test(p);
    CHECK(c.server_class_mask() == 0);
    CHECK(c.player_class_mask() == 0x2);
    c.set_player_classes(0x1 | 0x800);
    CHECK(c.server_class_mask() == 0x801);
    CHECK(c.player_class_mask() == 0x801);
    c.set_player_classes(0);
    CHECK(c.player_class_mask() == 0x2);

    // The guild column on a stock server: the class's short name.
    CHECK(c.guild_member_class(2) == "CLR");
    CHECK(c.guild_member_class(0).empty());
}

TEST_CASE("multi-pet: the pet list keeps the focused pet while it is listed") {
    GameDir game;
    net::ConnectionOptions opts;
    net::GameConnection c(game, opts);
    CHECK_FALSE(c.pets().have_list);

    c.set_pet_list({{10, 13}, {11, 13}});
    CHECK(c.pets().have_list);
    REQUIRE(c.pets().list.size() == 2);
    CHECK(c.pets().focused == 10); // none focused: the first

    c.set_pet_list({{11, 13}, {10, 13}});
    CHECK(c.pets().focused == 10); // still listed

    c.set_pet_list({{11, 13}});
    CHECK(c.pets().focused == 11); // gone: the first

    c.set_pet_list({});
    CHECK(c.pets().have_list);
    CHECK(c.pets().focused == 0);
}

namespace {

// A connection with the pet window linked and taunt on, and what the pet packets a server sends do to it.
struct PetRig {
    GameDir dir;
    net::GameConnection c{dir, {}};
    std::vector<std::uint32_t> reissued; // the commands ReissueToggledPetCommands asked about

    PetRig() {
        net::GameConnection::PetWindowLink link;
        link.usable = [this](std::uint32_t command) {
            reissued.push_back(command);
            return true;
        };
        link.saved = [](int, bool) {};
        c.link_pet_window(link);
        game::PetToggleStates taunt{};
        game::set_pet_toggle(taunt, 9, true);
        c.load_pet_toggles(taunt);
        auto& world = c.world_for_test();
        world.player_id = 10;
        world.spawns[10].id = 10;
    }
    // The pet's spawn arrives (here by OP_Charm, as in pet_hot_buttons_test.cpp).
    void spawn(std::uint32_t pet) {
        c.world_for_test().spawns[pet].id = pet;
        charm(pet, true);
    }
    void charm(std::uint32_t pet, bool on) {
        ByteWriter b;
        b.le<std::uint32_t>(10);
        b.le<std::uint32_t>(pet);
        b.le<std::uint32_t>(on ? 1u : 0u);
        c.receive_zone_packet_for_test(net::make_packet(net::Op::Charm, std::move(b)));
    }
    void remove(std::uint32_t pet) {
        ByteWriter b;
        b.le<std::uint32_t>(pet);
        b.le<std::uint8_t>(0);
        c.receive_zone_packet_for_test(net::make_packet(net::Op::DeleteSpawn, std::move(b)));
    }
    void buffs(std::uint32_t pet, std::uint32_t spell) {
        net::BuffIcons icons;
        icons.entity_id = pet;
        icons.all_buffs = 1;
        icons.entries.push_back({0, spell, 10, 0, "Caster"});
        net::AppPacket p = net::encode(icons, false);
        p.opcode = net::to_wire(net::Op::PetBuffWindow);
        c.receive_zone_packet_for_test(p);
    }
    std::vector<std::uint32_t> shown() const {
        std::vector<std::uint32_t> out;
        for (const auto& [slot, buff] : c.pet_buffs()) out.push_back(buff.spell);
        return out;
    }
};

} // namespace

TEST_CASE("Pet window: a charm break clears the pet, its target and its buffs while the NPC stays") {
    PetRig rig;
    auto& c = rig.c;
    rig.spawn(20);
    auto& world = c.world_for_test();
    world.spawns.at(20).is_npc = true;
    world.target_id = 20;
    rig.buffs(20, 100);
    ByteWriter target;
    target.le<std::uint32_t>(30);
    c.receive_zone_packet_for_test(net::make_packet(net::Op::PetHoTT, std::move(target)));
    REQUIRE(c.pets().focused == 20);
    REQUIRE(c.pets().pet_target == 30);
    REQUIRE(rig.shown() == std::vector<std::uint32_t>{100});

    const auto clear_owner = net::encode(net::SpawnAppearance{20, net::kAppearancePet, 0});
    SUBCASE("the server clears MasterID before OP_Charm") {
        c.receive_zone_packet_for_test(clear_owner);
        CHECK(c.pets().focused == 0);
        rig.charm(20, false);
    }
    SUBCASE("OP_Charm arrives first") {
        rig.charm(20, false);
        c.receive_zone_packet_for_test(clear_owner);
    }
    CHECK(c.pets().focused == 0);
    CHECK(c.pets().pet_target == 0);
    CHECK(c.pet_buffs().empty());
    CHECK(world.spawns.at(20).pet_owner_id == 0);
    CHECK(world.target_id == 20);
}

TEST_CASE("multi-pet: a listed pet's new spawn sends no toggles again, and another pet's buffs leave the window") {
    PetRig rig;
    auto& c = rig.c;
    rig.spawn(20);
    CHECK(rig.reissued == std::vector<std::uint32_t>{0xc}); // taunt, to the first pet
    rig.reissued.clear();
    rig.spawn(21);
    c.set_pet_list({{20, 13}, {21, 13}});
    CHECK(c.pets().focused == 21);

    // The server sends each pet's buffs: the window keeps its pet and that pet's buffs.
    rig.buffs(21, 100);
    CHECK(rig.shown() == std::vector<std::uint32_t>{100});
    rig.buffs(20, 200);
    CHECK(c.pets().focused == 21);
    CHECK(rig.shown() == std::vector<std::uint32_t>{100});
    rig.buffs(21, 101);
    CHECK(rig.shown() == std::vector<std::uint32_t>{101});

    // The server replaces the focused pet's spawn: the same pet, so its taunt is not toggled a second time.
    rig.remove(21);
    CHECK(c.pets().focused == 21);
    rig.buffs(20, 200); // the window's pet is not here: the packet's pet takes it, as without a list
    CHECK(c.pets().focused == 20);
    rig.spawn(21);
    CHECK(c.pets().focused == 21);
    CHECK(rig.reissued.empty());

    // Another pet's spawn moves the window (the server's focus), without toggles; its buffs then show.
    rig.remove(20);
    rig.spawn(20);
    CHECK(c.pets().focused == 20);
    CHECK(rig.shown().empty());
    rig.buffs(20, 200);
    CHECK(rig.shown() == std::vector<std::uint32_t>{200});
    CHECK(rig.reissued.empty());

    // The list without the pets: none is there, and the next one gets the toggles.
    rig.remove(20);
    rig.remove(21);
    c.set_pet_list({});
    CHECK(c.pets().focused == 0);
    rig.spawn(22);
    CHECK(rig.reissued == std::vector<std::uint32_t>{0xc});
}

TEST_CASE("multi-pet: a listed pet gets the toggles when its spawn comes, and so does a new pet after it") {
    PetRig rig;
    auto& c = rig.c;
    // The list before the spawn: the pet is not there yet.
    c.set_pet_list({{30, 13}});
    CHECK(c.pets().focused == 30);
    CHECK(rig.reissued.empty());
    rig.spawn(30);
    CHECK(rig.reissued == std::vector<std::uint32_t>{0xc});
    rig.reissued.clear();

    // It goes and no list follows: a pet the list does not have is a new one.
    rig.remove(30);
    CHECK(c.pets().focused == 30);
    rig.spawn(31);
    CHECK(c.pets().focused == 31);
    CHECK(rig.reissued == std::vector<std::uint32_t>{0xc});
}

TEST_CASE("multi-pet: without a pet list the pet window follows the original") {
    PetRig rig;
    auto& c = rig.c;
    rig.spawn(20);
    CHECK(rig.reissued == std::vector<std::uint32_t>{0xc});
    rig.reissued.clear();
    rig.buffs(20, 100);

    // OP_PetBuffWindow names the window's pet.
    c.world_for_test().spawns[21].id = 21;
    rig.buffs(21, 200);
    CHECK(c.pets().focused == 21);
    CHECK(rig.shown() == std::vector<std::uint32_t>{200});
    CHECK(rig.reissued.empty());

    // The pet goes and one comes: the toggles that are on are sent to it.
    rig.remove(21);
    rig.remove(20);
    CHECK(c.pets().focused == 0);
    rig.spawn(20);
    CHECK(rig.reissued == std::vector<std::uint32_t>{0xc});
}
