// hailstone_mock_server: the tests' mock EQEmu (mock_eqemu.h) as a program of its own, to check a box set and the
// display by hand without a real server (tests/mock_server/README.md, "The program"). One client at a time, on
// 127.0.0.1: a character stands in a zone with a few NPCs that wander, and chat lines come on a timer. Commands on
// its console move the character (as a GM's #goto) or send it to another zone. Never released: it is built beside
// hailstone_tests.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "assets/zone.h"
#include "core/game_dir.h"
#include "game/collision.h"
#include "game/spells.h"
#include "game/zone_names.h"
#include "mock_server/mock_eqemu.h"

using namespace hailstone;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
    std::uint16_t port = 15998;
    std::string zone = "poknowledge";
    std::optional<std::array<float, 3>> at; // server coordinates: x, y, z
    std::vector<std::string> characters{"Mockbox"};
    std::string game_dir;
    double chat_every = 5.0; // seconds; 0: none
    int npcs = 6;
    int class_ = 2; // a cleric: the profile memorizes Minor Healing in the first gem
    float wander = 40.0f; // how far an NPC goes from where it stands
    std::vector<std::string> doors; // --door: models of the zone's own objects placed as doors near the character
    // --spell: the book's spells and gems after Minor Healing (200) and Strike (14, a nuke: it needs its target in
    // sight, which a heal does not)
    std::vector<std::uint32_t> spells{200, 14};
};

void usage() {
    std::printf(
        "hailstone_mock_server [options]: a mock EQEmu on 127.0.0.1 for one client (a box, or a window)\n"
        "  --port N           the login server's port (default 15998); add a server at 127.0.0.1:N to log in\n"
        "  --zone NAME        the zone the character stands in (default poknowledge)\n"
        "  --at X,Y,Z         where, in the server's x, y, z (/loc prints y, x, z)\n"
        "                     (default: a floor near the zone's middle, from the game folder; else 0,0,0)\n"
        "  --character A,B    the characters on every account (default Mockbox)\n"
        "  --game-dir DIR     the game folder, for the default place (default EQ_GAME_DIR)\n"
        "  --chat-every S     a chat line every S seconds (default 5; 0 none)\n"
        "  --npcs N           NPCs wandering near the character (default 6)\n"
        "  --class N          the characters' class (default 2, cleric: the first gem's Minor Healing casts)\n"
        "  --spell ID         a spell for the book and the next gem, after Minor Healing (200) and Strike (14, which\n"
        "                     needs its target in sight); again for more, 12 gems at most\n"
        "  --door MODEL       a door of that model of the zone's objects, in a row 12 north of the character; again\n"
        "                     for more (North Qeynos has DOOR1 and DOOR2: --zone qeynos2 --door DOOR1 --door DOOR2).\n"
        "                     A click opens it, the next closes it\n"
        "Every account and password is let in. Commands while it runs: help.\n");
}

// What every character carries (made up for the mock, no server's items): starter gear worn (leather, a sword), a
// backpack and a small bag with a few things in each, food and drink in the general slots, so the inventory and bag
// windows (a box's too) have something to move about. Each has the icon and the model of the stock item of its name
// (as an EQEmu item database lists them), so it looks right with the game's files.
std::vector<net::Item> starter_inventory() {
    std::uint32_t next_id = 1001;
    const auto thing = [&](const char* name, std::int16_t slot, std::uint32_t icon, std::uint32_t stack = 1) {
        net::Item it = test::make_item(next_id++, name, slot, stack);
        it.icon = icon;
        it.equip_slots = 0;
        it.item_type = 11; // (misc)
        return it;
    };
    const auto worn = [&](const char* name, std::int16_t slot, std::uint32_t icon) {
        net::Item it = thing(name, slot, icon);
        it.equip_slots = 1u << slot;
        it.item_type = 10; // (armour)
        it.material = 1;   // leather
        it.ac = 2;
        return it;
    };
    const auto bag = [&](const char* name, std::int16_t slot, std::uint32_t icon, std::uint8_t slots,
                         std::vector<net::Item> inside) {
        net::Item b = thing(name, slot, icon);
        b.item_class = 1; // a container
        b.bag_slots = slots;
        b.bag_size = 3; // (large: holds anything up to large)
        for (std::size_t i = 0; i < inside.size() && i < slots; ++i) {
            inside[i].slot = net::ItemSlot::possessions(slot, static_cast<std::int16_t>(i));
            b.contents.push_back({static_cast<std::uint32_t>(i), std::move(inside[i])});
        }
        return b;
    };
    std::vector<net::Item> inv;
    net::Item sword = thing("Short Sword", net::kSlotPrimary, 580);
    sword.item_type = 0; // one-hand slashing
    sword.equip_slots = (1u << net::kSlotPrimary) | (1u << net::kSlotSecondary);
    sword.id_file = "IT10653"; // (IT63, the default, is the bag on the ground)
    sword.damage = 5;
    inv.push_back(std::move(sword));
    inv.push_back(worn("Leather Skullcap", net::kSlotHead, 640));
    inv.push_back(worn("Leather Tunic", net::kSlotChest, 632));
    inv.push_back(worn("Leather Sleeves", net::kSlotArms, 634));
    inv.push_back(worn("Leather Wristbands", net::kSlotWrist1, 637));
    inv.push_back(worn("Leather Gloves", net::kSlotHands, 636));
    inv.push_back(worn("Leather Leggings", net::kSlotLegs, 635));
    inv.push_back(worn("Leather Boots", net::kSlotFeet, 633));
    net::Item cloak = worn("Patchwork Cloak", net::kSlotBack, 660);
    cloak.material = 0; // (the back shows nothing on the model)
    inv.push_back(std::move(cloak));
    std::vector<net::Item> pack;
    pack.push_back(thing("Bone Chips", 0, 804, 12));
    pack.back().max_stack = 20;
    pack.push_back(thing("Spider Silk", 0, 782, 4));
    pack.back().max_stack = 20;
    pack.push_back(thing("Torch", 0, 547));
    pack.push_back(thing("Fishing Pole", 0, 749));
    pack.push_back(thing("Snake Scales", 0, 813, 3));
    pack.back().max_stack = 20;
    inv.push_back(bag("Backpack", net::kSlotGeneral1, 565, 8, std::move(pack)));
    std::vector<net::Item> small;
    small.push_back(thing("Gold Ring", 0, 615));
    small.push_back(thing("Bandages", 0, 812, 10));
    small.back().max_stack = 20;
    inv.push_back(bag("Small Bag", static_cast<std::int16_t>(net::kSlotGeneral1 + 1), 539, 4, std::move(small)));
    inv.push_back(thing("Ration", static_cast<std::int16_t>(net::kSlotGeneral1 + 2), 570, 5));
    inv.back().max_stack = 20;
    inv.push_back(thing("Water Flask", static_cast<std::int16_t>(net::kSlotGeneral1 + 3), 584, 5));
    inv.back().max_stack = 20;
    return inv;
}

std::optional<std::array<float, 3>> parse_xyz(std::string_view s) {
    std::array<float, 3> v{};
    std::istringstream in{std::string(s)};
    for (int i = 0; i < 3; ++i) {
        std::string part;
        if (!std::getline(in, part, ',')) return std::nullopt;
        try {
            v[static_cast<std::size_t>(i)] = std::stof(part);
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    return v;
}

std::vector<std::string> split_names(std::string_view s) {
    std::vector<std::string> out;
    std::istringstream in{std::string(s)};
    for (std::string part; std::getline(in, part, ',');)
        if (!part.empty()) out.push_back(part);
    return out;
}

// A floor near the zone's middle, in server coordinates: the zone's own collision from the game folder (the box
// stands on it), searched outward from the middle of its terrain. The safe point a real server sends is its database's
// (EQEmu's zone table), which no client file holds.
std::optional<std::array<float, 3>> floor_point(const std::string& game_dir, const std::string& zone) {
    if (game_dir.empty()) return std::nullopt;
    try {
        const GameDir game{std::filesystem::path(game_dir)};
        const assets::Zone z = assets::load_zone(game, zone);
        const game::CollisionMesh mesh = game::CollisionMesh::build(z);
        if (!mesh.bounds()) return std::nullopt;
        const auto [lo, hi] = *mesh.bounds();
        const glm::vec3 mid = (lo + hi) * 0.5f;
        const float step = 20.0f;
        const float reach = std::max(hi.x - lo.x, hi.y - lo.y) * 0.5f;
        for (float r = 0.0f; r <= reach; r += step) {
            const int around = r == 0.0f ? 1 : static_cast<int>(2.0f * 3.14159265f * r / step);
            for (int i = 0; i < around; ++i) {
                const float a = 2.0f * 3.14159265f * static_cast<float>(i) / static_cast<float>(around);
                // Down through the column's floors: the first inside the world (the zone's own in-world test, which
                // a roof, a wall's top or a collision-only surface above the town is not), with room to stand, out of
                // water, lava and zone lines (a harbour's floor, under the water); else the next column.
                glm::vec3 p{mid.x + r * std::cos(a), mid.y + r * std::sin(a), hi.z + 10.0f};
                for (int floors = 0; floors < 64; ++floors) {
                    const auto floor = mesh.floor_below(p, 0.0f);
                    if (!floor) break;
                    const glm::vec3 feet{p.x, p.y, *floor};
                    const auto ceiling = mesh.ceiling_above(feet + glm::vec3(0.0f, 0.0f, 0.5f));
                    const glm::vec3 body = feet + glm::vec3(0.0f, 0.0f, 3.0f);
                    const assets::RegionInfo region = z.regions.lookup(body);
                    if (z.regions.in_world(body) && !region.is_water() && !region.is_lava() && !region.is_zone_line() &&
                        (!ceiling || *ceiling - *floor >= 8.0f))
                        return std::array<float, 3>{p.y, p.x, *floor + 3.0f}; // (world x, y are the server's y, x)
                    p.z = *floor - 0.5f;
                }
            }
        }
    } catch (const std::exception& e) {
        std::printf("mock: the zone %s could not be read from %s (%s)\n", zone.c_str(), game_dir.c_str(), e.what());
    }
    return std::nullopt;
}

// The console's lines, read on a thread of their own.
struct Console {
    std::mutex mutex;
    std::deque<std::string> lines;
    std::atomic<bool> closed{false};
    std::thread thread;
    Console() {
        thread = std::thread([this] {
            for (std::string line; std::getline(std::cin, line);) {
                std::lock_guard g(mutex);
                lines.push_back(line);
            }
            closed = true;
        });
        thread.detach(); // (std::getline cannot be interrupted; it ends with the process)
    }
    std::optional<std::string> take() {
        std::lock_guard g(mutex);
        if (lines.empty()) return std::nullopt;
        std::string l = std::move(lines.front());
        lines.pop_front();
        return l;
    }
};

struct Npc {
    std::uint32_t id = 0;
    std::string name;
    float home_x = 0, home_y = 0, z = 0;
    float x = 0, y = 0, heading = 0;
    float to_x = 0, to_y = 0;
};

class Program {
public:
    explicit Program(Options o) : opt_(std::move(o)), rng_(std::random_device{}()) {}

    int run() {
        game_dir_ = opt_.game_dir;
        if (game_dir_.empty())
            if (const char* env = std::getenv("EQ_GAME_DIR")) game_dir_ = env;
        auto place = opt_.at;
        if (!place) {
            place = floor_point(game_dir_, opt_.zone);
            if (place)
                std::printf("mock: %s's place from its floor: %.1f, %.1f, %.1f (server x, y, z)\n", opt_.zone.c_str(),
                            (*place)[0], (*place)[1], (*place)[2]);
            else
                std::printf("mock: no floor found (no game folder?): the character stands at 0, 0, 0 (--at sets "
                            "it)\n");
        }
        test::MockConfig c;
        c.login_port = opt_.port;
        c.world_port = net::kWorldPort; // (where the client looks for it)
        c.any_login = true;
        c.keep_logs = false;
        // A cast ends after the spell's cast time from the game folder's spells_us.txt (the server's timer, without
        // the caster's focus and haste), else 3 s.
        auto spells = std::make_shared<game::SpellTable>();
        if (!game_dir_.empty()) {
            try {
                if (!spells->load(GameDir{std::filesystem::path(game_dir_)})) spells.reset();
            } catch (const std::exception&) {
                spells.reset();
            }
        } else {
            spells.reset();
        }
        std::printf(spells ? "mock: casts end after the spell's cast time (spells_us.txt)\n"
                           : "mock: no spell file (no game folder?): casts end after 3 s\n");
        c.cast_reply = [spells](std::uint32_t id) {
            const game::SpellData* s = spells ? spells->get(id) : nullptr;
            return std::optional(std::chrono::milliseconds(s ? s->cast_time : 3000u));
        };
        c.server_name = "Mock EQEmu";
        c.xtarget_slots = 5; // (the extended target window's slots: a list of five, answered by name)
        c.on_report = [](const std::string& text) { std::printf("mock: report: %s\n", text.c_str()); };
        const std::uint16_t zone_id = zone_id_of(opt_.zone);
        if (!zone_id) {
            std::printf("mock: %s is no zone the client knows\n", opt_.zone.c_str());
            return 2;
        }
        for (const auto& name : opt_.characters) {
            test::MockCharacter ch;
            ch.name = name;
            ch.zone_id = zone_id;
            ch.class_ = static_cast<std::uint8_t>(opt_.class_);
            ch.inventory = starter_inventory();
            ch.spells = opt_.spells; // (the first 12 memorized; the book holds them all)
            c.characters.push_back(ch);
        }
        c.zones[zone_id] = make_zone(zone_id, place.value_or(std::array<float, 3>{0, 0, 0}));
        try {
            server_.emplace(std::move(c));
        } catch (const std::exception& e) {
            std::printf("mock: %s (is port %u or %u in use? A server on this machine, or another mock)\n", e.what(),
                        static_cast<unsigned>(opt_.port), static_cast<unsigned>(net::kWorldPort));
            return 1;
        }
        std::printf("mock: login server on 127.0.0.1:%u, world on %u; characters:",
                    static_cast<unsigned>(server_->login.port()), static_cast<unsigned>(server_->world.port()));
        for (const auto& n : opt_.characters) std::printf(" %s", n.c_str());
        std::printf("; zone %s. Type help for the commands.\n", opt_.zone.c_str());
        std::fflush(stdout);

        Console console;
        auto chat_at = Clock::now() + seconds(opt_.chat_every);
        auto wander_at = Clock::now();
        auto resend_at = Clock::now();
        bool was_in = false;
        while (!quit_) {
            server_->poll();
            const auto now = Clock::now();
            const bool in = in_zone();
            if (in != was_in) {
                std::printf(in ? "mock: a client entered the zone\n" : "mock: no client in the zone now\n");
                chat_at = now + seconds(opt_.chat_every);
                std::fflush(stdout);
                was_in = in;
            }
            while (auto line = console.take()) command(*line);
            if (in && opt_.chat_every > 0 && now >= chat_at) {
                send_chat();
                chat_at = now + seconds(opt_.chat_every);
            }
            if (in && now >= wander_at) {
                wander();
                wander_at = now + 250ms;
            }
            if (now >= resend_at) {
                // (the mock resends only when asked: a datagram lost on the way would wait forever)
                for (auto* e : {&server_->login, &server_->world, &server_->zone}) e->resend_unacked();
                resend_at = now + 1s;
            }
            std::this_thread::sleep_for(2ms);
        }
        return 0;
    }

private:
    Options opt_;
    std::string game_dir_; // --game-dir, else EQ_GAME_DIR
    std::optional<test::MockEqServer> server_;
    std::mt19937 rng_;
    std::vector<Npc> npcs_;
    std::uint32_t next_id_ = 1000;
    int lines_sent_ = 0;
    bool quit_ = false;

    static Clock::duration seconds(double s) {
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s));
    }

    static std::uint16_t zone_id_of(const std::string& name) {
        return static_cast<std::uint16_t>(game::zone_id_by_short_name(name));
    }

    // In the zone: its zone-in done (a line sent before it would reach a character with no profile yet, and its
    // languages unknown: garbled).
    bool in_zone() const {
        return server_->zone.connected() && !server_->zone.client_disconnected() && server_->client_ready;
    }

    float uniform(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng_); }

    test::MockZone make_zone(std::uint16_t id, const std::array<float, 3>& at) {
        test::MockZone z;
        z.id = id;
        z.short_name = game::zone_short_name(id);
        z.long_name = game::zone_long_name(id);
        z.start_x = at[0];
        z.start_y = at[1];
        z.start_z = at[2];
        z.start_heading = 0.0f;
        npcs_.clear();
        static const char* const kNames[] = {"Mock_Guard", "Mock_Merchant", "Mock_Wanderer", "Mock_Scholar",
                                             "Mock_Herald", "Mock_Gnome", "Mock_Ranger", "Mock_Sage"};
        for (int i = 0; i < opt_.npcs; ++i) {
            Npc n;
            n.id = next_id_++;
            n.name = std::string(kNames[i % 8]) + std::to_string(i / 8 + 1);
            const float a = 2.0f * 3.14159265f * static_cast<float>(i) / static_cast<float>(std::max(1, opt_.npcs));
            n.home_x = n.x = n.to_x = at[0] + 15.0f * std::cos(a);
            n.home_y = n.y = n.to_y = at[1] + 15.0f * std::sin(a);
            n.z = at[2];
            z.spawns.push_back(test::make_spawn(n.name, n.id, 1, 1, n.x, n.y, n.z, 0.0f));
            npcs_.push_back(n);
        }
        // The doors (--door): a row across the character's north, 8 apart, closed, plain (no lock, key or script).
        for (std::size_t i = 0; i < opt_.doors.size() && i < 255; ++i) {
            net::DoorRecord d;
            d.name = opt_.doors[i];
            d.door_id = static_cast<std::uint8_t>(i + 1);
            d.x = at[0] + 8.0f * (static_cast<float>(i) - static_cast<float>(opt_.doors.size() - 1) / 2.0f);
            d.y = at[1] + 12.0f;
            d.z = at[2];
            z.doors.push_back(d);
        }
        return z;
    }

    // Each NPC walks toward a point near its home, then picks another: a step every 250 ms (positions only, no
    // velocity: the client moves it in steps).
    void wander() {
        for (auto& n : npcs_) {
            const float dx = n.to_x - n.x, dy = n.to_y - n.y;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d < 1.0f) {
                n.to_x = n.home_x + uniform(-opt_.wander, opt_.wander);
                n.to_y = n.home_y + uniform(-opt_.wander, opt_.wander);
                continue;
            }
            const float step = std::min(d, 2.0f);
            n.x += dx / d * step;
            n.y += dy / d * step;
            // Heading in 512ths, 0 north (the server's +y), clockwise: east is +x... as atan2(x, y).
            n.heading = std::fmod(std::atan2(dx, dy) * 256.0f / 3.14159265f + 512.0f, 512.0f);
            net::Motion m;
            m.x = n.x;
            m.y = n.y;
            m.z = n.z;
            m.heading = n.heading;
            server_->move_spawn(n.id, m);
        }
    }

    std::string character() const {
        const auto* c = server_->character(server_->config.characters.front().name);
        return c ? c->name : std::string();
    }

    // A line on one of the channels in turn: say (an NPC's), ooc, shout, auction, a tell, group.
    void send_chat() {
        const int n = ++lines_sent_;
        const std::string speaker =
            npcs_.empty() ? std::string("Mock_Voice") : npcs_[static_cast<std::size_t>(n) % npcs_.size()].name;
        const std::string text = "mock line " + std::to_string(n);
        switch (n % 6) {
        case 0: server_->chat(speaker, 8, text + " (say)"); break;
        case 1: server_->chat("Mock_Player", 5, text + " (ooc)"); break;
        case 2: server_->chat("Mock_Player", 3, text + " (shout)"); break;
        case 3: server_->chat("Mock_Trader", 4, text + " (auction)"); break;
        case 4: server_->chat("Mock_Friend", 7, text + " (tell)", character()); break;
        default: server_->chat("Mock_Groupie", 2, text + " (group)"); break;
        }
    }

    void command(const std::string& line) {
        std::istringstream in(line);
        std::string verb;
        in >> verb;
        if (verb.empty()) return;
        if (verb == "help") {
            std::printf(
                "  goto X Y Z      move the character there in this zone, as #goto\n"
                "                  (the server's x, y, z; /loc prints y, x, z)\n"
                "  zone NAME [X Y Z]  send it to another zone (the NPCs follow)\n"
                "  where           where the client says it is\n"
                "  say TEXT        a line said by an NPC; tell TEXT, ooc TEXT likewise\n"
                "  chat S          a chat line every S seconds (0: none)\n"
                "  quit            stop\n");
        } else if (verb == "quit" || verb == "exit") {
            quit_ = true;
        } else if (verb == "where") {
            if (const auto& u = server_->last_client_update)
                std::printf("mock: x %.1f, y %.1f, z %.1f, heading %.0f\n", u->motion.x, u->motion.y, u->motion.z,
                            u->motion.heading);
            else
                std::printf("mock: the client has sent no position yet\n");
        } else if (verb == "goto") {
            float x = 0, y = 0, z = 0;
            if (!(in >> x >> y >> z)) {
                std::printf("mock: goto X Y Z\n");
            } else if (!in_zone()) {
                std::printf("mock: no client in the zone\n");
            } else {
                server_->request_zone_change(server_->current_zone(), x, y, z);
            }
        } else if (verb == "zone") {
            std::string name;
            in >> name;
            const std::uint16_t id = zone_id_of(name);
            if (!id) {
                std::printf("mock: %s is no zone the client knows\n", name.c_str());
            } else if (!in_zone()) {
                std::printf("mock: no client in the zone\n");
            } else {
                std::array<float, 3> at{0, 0, 0};
                if (!(in >> at[0] >> at[1] >> at[2])) {
                    std::string dir = opt_.game_dir;
                    if (dir.empty())
                        if (const char* env = std::getenv("EQ_GAME_DIR")) dir = env;
                    at = floor_point(dir, name).value_or(at);
                }
                server_->config.zones[id] = make_zone(id, at);
                server_->request_zone_change(id, at[0], at[1], at[2]);
            }
        } else if (verb == "say" || verb == "tell" || verb == "ooc") {
            std::string text;
            std::getline(in, text);
            if (!text.empty() && text.front() == ' ') text.erase(0, 1);
            if (verb == "say") server_->chat(npcs_.empty() ? "Mock_Voice" : npcs_.front().name, 8, text);
            else if (verb == "tell") server_->chat("Mock_Friend", 7, text, character());
            else server_->chat("Mock_Player", 5, text);
        } else if (verb == "chat") {
            double s = 0;
            if (in >> s) opt_.chat_every = std::max(0.0, s);
        } else {
            std::printf("mock: %s? (help lists the commands)\n", verb.c_str());
        }
        std::fflush(stdout);
    }
};

} // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        const auto value = [&]() -> std::string_view {
            if (i + 1 >= argc) {
                usage();
                std::exit(2);
            }
            return argv[++i];
        };
        try {
            if (a == "--port") o.port = static_cast<std::uint16_t>(std::stoul(std::string(value())));
            else if (a == "--zone") o.zone = std::string(value());
            else if (a == "--at") {
                o.at = parse_xyz(value());
                if (!o.at) {
                    usage();
                    return 2;
                }
            } else if (a == "--character") o.characters = split_names(value());
            else if (a == "--game-dir") o.game_dir = std::string(value());
            else if (a == "--chat-every") o.chat_every = std::stod(std::string(value()));
            else if (a == "--npcs") o.npcs = std::stoi(std::string(value()));
            else if (a == "--class") o.class_ = std::clamp(std::stoi(std::string(value())), 1, 16);
            else if (a == "--door") o.doors.emplace_back(value());
            else if (a == "--spell") o.spells.push_back(static_cast<std::uint32_t>(std::stoul(std::string(value()))));
            else {
                usage();
                return a == "--help" || a == "-h" ? 0 : 2;
            }
        } catch (const std::exception&) {
            usage();
            return 2;
        }
    }
    if (o.characters.empty()) o.characters = {"Mockbox"};
    return Program(std::move(o)).run();
}
