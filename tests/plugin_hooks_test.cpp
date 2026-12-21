// plugin/hooks.h: the hook bus's order, dropping, commands and owner removal.
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "plugin/addon_bus.h"
#include "plugin/hooks.h"
#include "core/frame_sections.h"

using namespace hailstone;
using plugin::Direction;
using plugin::Flow;
using plugin::Hooks;
using plugin::Stream;

TEST_CASE("hooks: packet hooks filter by stream, direction and opcode, change and drop") {
    Hooks h;
    auto a = h.new_owner("a");
    std::vector<int> seen;
    h.on_packet(a, Stream::Zone, Direction::In, 0x1234, [&](net::AppPacket& p) {
        seen.push_back(1);
        p.data.push_back(std::byte{7});
        return Flow::Continue;
    });
    h.on_packet(a, Stream::Zone, Direction::In, 0, [&](net::AppPacket& p) {
        seen.push_back(2);
        return p.opcode == 0x9999 ? Flow::Drop : Flow::Continue;
    });
    CHECK(h.has_packet_hooks(Stream::Zone, Direction::In));
    CHECK_FALSE(h.has_packet_hooks(Stream::Zone, Direction::Out));
    CHECK_FALSE(h.has_packet_hooks(Stream::World, Direction::In));
    net::AppPacket p(0x1234);
    CHECK(h.packet(Stream::Zone, Direction::In, p) == Flow::Continue);
    CHECK(p.data.size() == 1);
    CHECK(seen == std::vector<int>{1, 2});
    net::AppPacket q(0x9999);
    CHECK(h.packet(Stream::Zone, Direction::In, q) == Flow::Drop);
    net::AppPacket w(0x1234);
    CHECK(h.packet(Stream::World, Direction::In, w) == Flow::Continue);
    CHECK(w.data.empty());
}

TEST_CASE("hooks: UCS messages are separate from chat and subscriptions may change during delivery") {
    Hooks h;
    auto a = h.new_guest("lua:heals"), b = h.new_guest("plugin:buffs");
    int first = 0, second = 0, chats = 0;
    h.on_chat(a, [&](plugin::ChatLine&) { ++chats; return Flow::Continue; });
    CHECK_FALSE(h.has_ucs_hooks());
    h.on_ucs(a, [&](std::string_view sender, std::string_view topic, std::string_view payload) {
        ++first;
        CHECK(sender == "Alyx");
        CHECK(topic == "test");
        CHECK(payload == "hello");
        h.remove_ucs(a);
        CHECK_FALSE(h.has_ucs_hooks());
        h.on_ucs(b, [&](std::string_view, std::string_view, std::string_view) { ++second; });
    });
    CHECK(h.has_ucs_hooks());
    h.ucs("Alyx", "test", "hello");
    CHECK(first == 1);
    CHECK(second == 0);
    h.ucs("Alyx", "test", "again");
    CHECK(first == 1);
    CHECK(second == 1);
    CHECK(chats == 0);
    h.remove(b);
    CHECK_FALSE(h.has_ucs_hooks());
    plugin::ChatLine line;
    h.chat(line);
    CHECK(chats == 1);
}

TEST_CASE("hooks: commands are case-insensitive, the latest wins, removal brings back the one before") {
    Hooks h;
    auto a = h.new_owner("a"), b = h.new_owner("b");
    std::string got;
    h.add_command(a, "/Hello", [&](std::string_view args) { got = "a:" + std::string(args); });
    std::string line = "/hello  there world";
    CHECK(h.command(line));
    CHECK(got == "a:there world");
    h.add_command(b, "hello", [&](std::string_view args) { got = "b:" + std::string(args); });
    line = "/HELLO x";
    CHECK(h.command(line));
    CHECK(got == "b:x");
    h.remove(b);
    line = "/hello y";
    CHECK(h.command(line));
    CHECK(got == "a:y");
    line = "/other";
    CHECK_FALSE(h.command(line));
    CHECK(h.commands() == std::vector<std::string>{"/hello"});
}

TEST_CASE("hooks: the command catalog changes when add-on commands come and go") {
    Hooks hooks;
    auto guest = hooks.new_guest("addon");
    auto serial = hooks.command_catalog_serial();
    auto run = [](std::string_view) {};
    CHECK_FALSE(hooks.add_command(guest, "/say", run));
    CHECK(hooks.command_catalog_serial() == serial);
    REQUIRE(hooks.add_command(guest, "/ExampleAddon", run));
    CHECK(hooks.command_catalog_serial() != serial);
    CHECK(hooks.commands() == std::vector<std::string>{"/exampleaddon"});
    serial = hooks.command_catalog_serial();
    hooks.remove_command(guest, "unknown");
    CHECK(hooks.command_catalog_serial() == serial);
    hooks.remove_command(guest, "EXAMPLEADDON");
    CHECK(hooks.command_catalog_serial() != serial);
    CHECK(hooks.commands().empty());
    REQUIRE(hooks.add_command(guest, "exampleaddon", run));
    serial = hooks.command_catalog_serial();
    hooks.remove(guest);
    CHECK(hooks.command_catalog_serial() != serial);
    CHECK(hooks.commands().empty());
}

TEST_CASE("hooks: /gems belongs to the plugin only while loaded") {
    Hooks h;
    auto owner = h.new_guest("plugin:gems");
    std::string line = "/GeMs";
    CHECK_FALSE(h.reserved_command(line));
    CHECK_FALSE(h.command(line));
    int calls = 0;
    REQUIRE(h.add_command(owner, "/gems", [&](std::string_view) { ++calls; }));
    CHECK(h.command(line));
    CHECK(calls == 1);
    h.remove(owner);
    CHECK_FALSE(h.command(line));
}

TEST_CASE("hooks: a plugin's or script's owner cannot take the client's own commands") {
    Hooks h;
    auto client = h.new_owner("lua"), g1 = h.new_guest("plugin:a"), g2 = h.new_guest("lua:b");
    std::string got;
    h.add_command(client, "/lua", [&](std::string_view) { got = "client"; });
    for (const char* name : {"/say", "/tell", "/g", "/gu", "/r", "/LUA", "lua", "/", "/who"}) {
        INFO(name);
        CHECK(h.reserved_command(name));
        CHECK_FALSE(h.add_command(g1, name, [&](std::string_view) { got = "guest"; }));
    }
    std::string line = "/lua run x";
    CHECK(h.command(line));
    CHECK(got == "client");
    line = "/g hello";
    CHECK_FALSE(h.command(line)); // left for the game's /gsay
    // A new name is the guest's; another guest may take it over (MQ's latest wins), and give it back.
    CHECK_FALSE(h.reserved_command("/mytool"));
    CHECK(h.add_command(g1, "/mytool", [&](std::string_view) { got = "a"; }));
    CHECK_FALSE(h.reserved_command("/mytool"));
    CHECK(h.add_command(g2, "/mytool", [&](std::string_view) { got = "b"; }));
    line = "/mytool";
    CHECK(h.command(line));
    CHECK(got == "b");
    h.remove(g2);
    line = "/mytool";
    CHECK(h.command(line));
    CHECK(got == "a");
    // The client's own owners are not held to it.
    CHECK(h.add_command(client, "/who", [&](std::string_view) {}));
}

TEST_CASE("hooks: line filters rewrite or take a line before the commands") {
    Hooks h;
    auto a = h.new_owner("a");
    h.on_command_line(a, [](std::string& line) {
        if (line == "/secret") return Flow::Drop;
        if (auto at = line.find("${Me}"); at != std::string::npos) line.replace(at, 5, "Soandso");
        return Flow::Continue;
    });
    std::string line = "/tell ${Me} hi";
    CHECK_FALSE(h.command(line));
    CHECK(line == "/tell Soandso hi");
    line = "/secret";
    CHECK(h.command(line));
}

TEST_CASE("hooks: chat lines change or drop; a hook removing its owner mid-event stops the rest") {
    Hooks h;
    auto a = h.new_owner("a"), b = h.new_owner("b");
    int b_calls = 0;
    h.on_chat(a, [&](plugin::ChatLine& l) {
        if (l.text == "spam") return Flow::Drop;
        l.text += "!";
        if (l.text == "bye!") h.remove(b);
        return Flow::Continue;
    });
    h.on_chat(b, [&](plugin::ChatLine&) {
        ++b_calls;
        return Flow::Continue;
    });
    plugin::ChatLine l{"hi", 0, 0};
    CHECK(h.chat(l) == Flow::Continue);
    CHECK(l.text == "hi!");
    CHECK(b_calls == 1);
    plugin::ChatLine spam{"spam", 0, 0};
    CHECK(h.chat(spam) == Flow::Drop);
    CHECK(b_calls == 1);
    plugin::ChatLine bye{"bye", 0, 0};
    h.chat(bye);
    CHECK(b_calls == 1);
}

TEST_CASE("hooks: events reach every owner; packets sent from packet hooks stop nesting") {
    Hooks h;
    auto a = h.new_owner("a");
    int pulses = 0, states = 0, zones = 0, spawns = 0;
    h.on_pulse(a, [&] { ++pulses; });
    h.on_game_state(a, [&](int s) { states += s; });
    h.on_zone(a, [&](plugin::ZonePhase) { ++zones; });
    h.on_spawn(a, [&](std::uint32_t id, bool added) { spawns += added ? static_cast<int>(id) : -1; });
    h.pulse();
    h.game_state(plugin::kGameStateInGame);
    h.zone(plugin::ZonePhase::Zoned);
    CHECK(h.has_spawn_hooks());
    h.spawn(5, true);
    h.spawn(5, false);
    CHECK(pulses == 1);
    CHECK(states == 5);
    CHECK(zones == 1);
    CHECK(spawns == 4);
    int depth = 0;
    h.on_packet(a, Stream::Zone, Direction::Out, 0, [&](net::AppPacket& p) {
        ++depth;
        net::AppPacket again(p.opcode);
        h.packet(Stream::Zone, Direction::Out, again); // a plugin sending from its own hook
        return Flow::Continue;
    });
    net::AppPacket p(1);
    h.packet(Stream::Zone, Direction::Out, p);
    CHECK(depth == 8);
    h.remove(a);
    CHECK_FALSE(h.has_spawn_hooks());
    h.pulse();
    CHECK(pulses == 1);
}

TEST_CASE("hooks: a command that runs itself stops nesting instead of overflowing the stack") {
    plugin::Hooks h;
    auto o = h.new_owner("p");
    int runs = 0;
    h.add_command(o, "/again", [&](std::string_view) {
        ++runs;
        std::string line = "/again";
        CHECK(h.command(line)); // past the limit: taken (dropped), not run
    });
    std::string line = "/again";
    CHECK(h.command(line));
    CHECK(runs == 64);
    // The depth comes back: the next line runs again.
    runs = 0;
    line = "/again";
    CHECK(h.command(line));
    CHECK(runs == 64);
}

TEST_CASE("hooks: hooks added or removed while an event runs keep the event's own list") {
    Hooks h;
    auto a = h.new_owner("a"), b = h.new_owner("b"), c = h.new_owner("c");
    std::vector<std::string> seen;
    int added_runs = 0;
    bool first = true;
    h.on_pulse(a, [&] {
        seen.push_back("a");
        if (!first) return;
        first = false;
        h.remove(b); // a later hook removed mid-event: it does not run, now or later
        // Enough new hooks that the list grows its storage while it is being walked: none runs this event.
        for (int i = 0; i < 64; ++i) h.on_pulse(c, [&] { ++added_runs; });
        // A nested event walks the list with the new hooks in it.
        h.pulse();
    });
    h.on_pulse(b, [&] { seen.push_back("b"); });
    h.on_pulse(c, [&] { seen.push_back("c"); });
    h.pulse();
    // The outer event: a, (nested: a, c, 64 added), c. The added hooks ran only in the nested event.
    CHECK(seen == std::vector<std::string>{"a", "a", "c", "c"});
    CHECK(added_runs == 64);
    seen.clear();
    h.pulse();
    CHECK(seen == std::vector<std::string>{"a", "c"});
    CHECK(added_runs == 128);
    h.remove(c);
    h.pulse();
    CHECK(added_runs == 128);
}

TEST_CASE("hooks: each owner's pulse and imgui hooks are timed into its performance window row") {
    namespace fsec = core::frame_sections;
    Hooks h;
    auto plugin_owner = h.new_guest("plugin:alpha");
    auto script_owner = h.new_guest("lua:beta");
    auto client_owner = h.new_owner("mq");
    int calls = 0;
    h.on_pulse(plugin_owner, [&] { ++calls; });
    h.on_pulse(plugin_owner, [&] { ++calls; }); // the same row: its times add up
    h.on_imgui(plugin_owner, [&] { ++calls; });
    h.on_pulse(script_owner, [&] { ++calls; });
    h.on_pulse(client_owner, [&] { ++calls; });
    (void)fsec::take();
    h.pulse();
    h.imgui();
    CHECK(calls == 5);
    std::vector<std::string> names;
    for (const auto& [name, ms] : fsec::take()) {
        names.emplace_back(name);
        CHECK(ms >= 0.0f);
    }
    CHECK(names == std::vector<std::string>{"Plugin alpha pulse", "Script beta pulse", "Hooks mq pulse",
                                            "Plugin alpha imgui"});
    CHECK(fsec::kind_of("Plugin alpha pulse") == fsec::Kind::Plugin);
    CHECK(fsec::kind_of("Script beta pulse") == fsec::Kind::Script);
    CHECK(fsec::kind_of("Hooks mq pulse") == fsec::Kind::Client);
}

TEST_CASE("hooks: bounded event subscriptions filter, isolate owners and discard paused traffic") {
    Hooks h;
    const auto a = h.new_guest("a"), b = h.new_guest("b");
    auto& bus = h.addons();
    using Bus = plugin::AddonBus;
    CHECK_FALSE(bus.subscribe(a, "unknown", Bus::any));
    const auto added = bus.subscribe(a, "spawn.add", 42);
    REQUIRE(added);
    CHECK(h.has_spawn_hooks());
    h.spawn(41, true);
    h.spawn(42, false);
    CHECK_FALSE(bus.poll(a, added));
    h.spawn(42, true);
    CHECK_FALSE(bus.poll(b, added));
    CHECK_FALSE(bus.unsubscribe(b, added));
    auto event = bus.poll(a, added);
    REQUIRE(event);
    CHECK(event->value == 42);
    CHECK(bus.unsubscribe(a, added));
    CHECK_FALSE(h.has_spawn_hooks());

    const auto chat = bus.subscribe(a, "chat", 2);
    plugin::ChatLine line{"hello", 0, 2, true};
    h.chat(line);
    CHECK_FALSE(bus.poll(a, chat));
    line.from_code = false;
    h.chat(line);
    event = bus.poll(a, chat);
    REQUIRE(event);
    CHECK(event->text == "hello");
    auto state = bus.subscribe(a, "state", Bus::any);
    for (int i = 0; i < 70; ++i) h.game_state(i);
    event = bus.poll(a, state);
    REQUIRE(event);
    CHECK(event->value == 6);
    CHECK(event->dropped == 6);
    bus.suspend(a, true);
    h.game_state(100);
    bus.suspend(a, false);
    CHECK_FALSE(bus.poll(a, state));
    h.game_state(5);
    h.remove(a);
    CHECK_FALSE(bus.poll(a, state));
}

TEST_CASE("hooks: published services isolate versions, retire on unload and permit withdrawal inside calls") {
    Hooks h;
    const auto a = h.new_guest("a"), b = h.new_guest("b");
    auto& bus = h.addons();
    auto echo = [](std::string_view text) { return std::string(text); };
    CHECK_FALSE(bus.publish(a, "bad name", 1, echo));
    CHECK_FALSE(bus.publish(a, "echo", 0, echo));
    REQUIRE(bus.publish(a, "echo", 1, echo));
    CHECK_FALSE(bus.publish(b, "echo", 1, echo));
    CHECK_FALSE(bus.withdraw(b, "echo", 1));
    REQUIRE(bus.publish(b, "echo", 2, [&](std::string_view text) {
        CHECK(bus.withdraw(b, "echo", 2));
        return std::string(text);
    }));
    CHECK(bus.call("echo", 2, "test") == "test");
    CHECK_FALSE(bus.call("echo", 2, "again"));
    CHECK_FALSE(bus.call("echo", 1, std::string(4097, 'a')));
    CHECK_FALSE(bus.call("echo", 1, std::string("x\0y", 3)));
    CHECK(bus.call("echo", 1, "") == "");
    h.remove(a);
    CHECK_FALSE(bus.call("echo", 1, "test"));
    CHECK(bus.publish(b, "echo", 1, echo));
    CHECK(bus.provider("echo", 1) == b);
    REQUIRE(bus.publish(b, "cycle", 1, [&](std::string_view text) { return bus.call("cycle", 1, text); }));
    CHECK_FALSE(bus.call("cycle", 1, "loop"));
    CHECK(bus.call("echo", 1, "after") == "after");
}
