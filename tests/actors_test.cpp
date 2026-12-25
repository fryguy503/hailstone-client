// The actors (docs/plugins.md "Actors"): the post office (net/actor_bus.h), its payloads (mq/actor_value.h), the
// scripts' require('actors') (mq/lua_mq_actors.cpp) in one host and between hosts, and the mesh between clients
// (net/actor_mesh.h): its presence files and locks and, when this build has ZeroMQ, its loopback sockets.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <lua.hpp>

#include "core/loop_wake.h"
#include "mq/actor_value.h"
#include "mq/lua_mq.h"
#include "mq_test_world.h"
#include "net/actor_bus.h"
#include "net/actor_mesh.h"
#include "platform/process.h"
#include "platform/zmq_pubsub.h"
#include "plugin/hooks.h"
#include "plugin/policy.h"
#include "scratch_dir.h"

using namespace hailstone;
namespace fs = std::filesystem;
namespace actors = net::actors;

namespace {

// A network of post offices in one process: what one sends is in the others' receive() at once.
struct Hub;
struct Loop final : actors::Network {
    Hub& hub;
    actors::Identity self;
    std::deque<std::vector<std::byte>> in;
    bool present = true; // false: the others no longer see it (a client gone)
    explicit Loop(Hub& h);
    ~Loop() override;
    void announce(const actors::Identity& id) override { self = id; }
    void tick() override {}
    std::vector<actors::Identity> peers() const override;
    void send(const std::string& uuid, std::vector<std::byte> bytes) override;
    std::vector<std::vector<std::byte>> receive() override {
        std::vector<std::vector<std::byte>> out(std::make_move_iterator(in.begin()), std::make_move_iterator(in.end()));
        in.clear();
        return out;
    }
};

struct Hub {
    std::vector<Loop*> nets;
};

Loop::Loop(Hub& h) : hub(h) { hub.nets.push_back(this); }
Loop::~Loop() { std::erase(hub.nets, this); }

std::vector<actors::Identity> Loop::peers() const {
    std::vector<actors::Identity> out;
    for (const Loop* n : hub.nets)
        if (n != this && n->present && !n->self.uuid.empty()) out.push_back(n->self);
    return out;
}

void Loop::send(const std::string& uuid, std::vector<std::byte> bytes) {
    for (Loop* n : hub.nets)
        if (n != this && n->present && (uuid.empty() || n->self.uuid == uuid)) n->in.push_back(bytes);
}

std::unique_ptr<actors::Bus> bus_on(Hub& hub, Loop** loop, std::string character) {
    auto net = std::make_unique<Loop>(hub);
    if (loop) *loop = net.get();
    auto bus = std::make_unique<actors::Bus>(actors::new_uuid(), 100, std::move(net));
    bus->set_client("acct", "Server", std::move(character));
    return bus;
}

actors::Address to_mailbox(std::string mailbox) {
    actors::Address a;
    a.mailbox = std::move(mailbox);
    return a;
}

// A script host over the test world, its scripts allowed everything, with `bus` as its post office (null: its own).
struct ScriptBox {
    mq_test::World world;
    fs::path lua_dir = world.dir / "lua";
    plugin::Hooks hooks;
    plugin::Policy policy;
    mq::Registry reg;
    mq::Context ctx;
    std::vector<std::string> printed;
    std::int64_t clock = 0;
    std::unique_ptr<mq::ScriptHost> scripts;

    explicit ScriptBox(actors::Bus* bus = nullptr) : world("hailstone_actors_test") {
        fs::create_directories(lua_dir);
        mq::register_game_tlos(reg);
        ctx.registry = &reg;
        ctx.conn = world.conn.get();
        plugin::Rules r;
        r.configured = true;
        r.player_script_caps = plugin::kCapAll;
        r.social_mode = plugin::ButtonMode::Off;
        policy.set(r);
        mq::ScriptEnv se;
        se.hooks = &hooks;
        se.policy = &policy;
        se.registry = &reg;
        se.context = [this]() -> const mq::Context& { return ctx; };
        se.print = [this](const std::string& t) { printed.push_back(t); };
        se.run = [](const std::string&) {};
        se.dirs = {lua_dir};
        se.config_dir = world.dir / "config";
        se.now_ms = [this] { return clock; };
        se.actors = bus;
        scripts = std::make_unique<mq::ScriptHost>(se);
    }
    ~ScriptBox() { scripts.reset(); }

    void write(const std::string& name, const std::string& text) {
        std::ofstream(lua_dir / (name + ".lua"), std::ios::binary) << text;
    }
    void run(const std::string& name) {
        std::string why;
        REQUIRE_MESSAGE(scripts->run(name, {}, &why), why);
    }
    void pulses(int n) {
        for (int i = 0; i < n; ++i) {
            clock += 10;
            scripts->pulse();
        }
    }
    bool said(const std::string& text) const {
        return std::find(printed.begin(), printed.end(), text) != printed.end();
    }
    std::string all() const {
        std::string out;
        for (const auto& p : printed) out += p + "\n";
        return out;
    }
};

// Runs `code` in a plain Lua state with encode/push bound as round(v) (the value through the payload's bytes).
int lua_round(lua_State* L) {
    std::string bytes, why;
    if (!mq::encode_actor_value(L, 1, bytes, why)) {
        lua_pushnil(L);
        lua_pushstring(L, why.c_str());
        return 2;
    }
    mq::push_actor_value(L, bytes);
    return 1;
}

std::string run_lua(const char* code) {
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_register(L, "round", lua_round);
    std::string error;
    if (luaL_dostring(L, code) != LUA_OK) error = lua_tostring(L, -1);
    lua_close(L);
    return error;
}

} // namespace

TEST_CASE("Actors: an envelope goes through its bytes whole, and no prefix or junk of them decodes") {
    actors::Envelope e;
    e.mode = actors::Mode::Call;
    e.status = -3;
    e.sequence = 77;
    e.to.mailbox = "lua:recv";
    e.to.character = "Bob";
    e.to.pid = 12;
    e.from.uuid = "00ff";
    e.from.account = "acct";
    e.from.server = "Server";
    e.payload = std::string("\x03\x02\x00\x00\x00hi", 7);
    const auto bytes = actors::encode(e);
    auto back = actors::decode(bytes);
    REQUIRE(back);
    CHECK(*back == e);
    for (std::size_t n = 0; n < bytes.size(); ++n)
        CHECK_FALSE(actors::decode(std::span(bytes.data(), n)));
    auto longer = bytes;
    longer.push_back(std::byte{0});
    CHECK_FALSE(actors::decode(longer));
    auto bad_mode = bytes;
    bad_mode[1] = std::byte{9};
    CHECK_FALSE(actors::decode(bad_mode));
    std::vector<std::byte> junk(bytes.size());
    for (std::size_t i = 0; i < 2000; ++i) { // (only "no crash" for these: a few may happen to be envelopes)
        for (std::size_t j = 0; j < junk.size(); ++j) junk[j] = static_cast<std::byte>((i * 131 + j * 17) & 0xff);
        (void)actors::decode(junk);
    }
}

TEST_CASE("Actors: an address matches the clients whose given fields agree, any case; a name matches none") {
    actors::Identity id{"abc", 7, "Acct", "Server", "Bob"};
    actors::Address a;
    CHECK(actors::is_recipient(a, id));
    a.character = "bob";
    CHECK(actors::is_recipient(a, id));
    a.server = "SERVER";
    CHECK(actors::is_recipient(a, id));
    a.account = "other";
    CHECK_FALSE(actors::is_recipient(a, id));
    a = {};
    a.uuid = "abd";
    CHECK_FALSE(actors::is_recipient(a, id));
    a.uuid = "abc";
    a.pid = 8;
    CHECK_FALSE(actors::is_recipient(a, id));
    a = {};
    a.name = "launcher";
    CHECK_FALSE(actors::is_recipient(a, id));
    CHECK(actors::ci_ends_with("lua:Recv:a", "RECV:A"));
    CHECK_FALSE(actors::ci_ends_with("a", "lua:a"));
}

TEST_CASE("Actors: payloads carry MQ's values, whole numbers as integers, and an empty table as {}") {
    CHECK(run_lua(R"lua(
local v = round({text='hi', n=3, f=1.5, yes=true, no=false, empty={}, list={10, 20, [0]='zero'},
                 nested={deep={deeper={x=1}}}, [7]='seven', [-1]='negative', [2.5]='fractional',
                 [true]='boolean key', fn=print})
assert(v.text == 'hi' and v.n == 3 and math.type(v.n) == 'integer' and tostring(v.n) == '3', 'as LuaJIT reads it')
assert(v.f == 1.5 and math.type(v.f) == 'float' and math.type(round(2^60)) == 'float' and round(-4) == -4)
assert(v.yes == true and v.no == false)
assert(type(v.empty) == 'table' and next(v.empty) == nil, 'an empty table arrives as {}')
assert(v.list[1] == 10 and v.list[2] == 20 and v.list[0] == 'zero')
assert(v.nested.deep.deeper.x == 1 and v[7] == 'seven')
assert(v[-1] == nil and v[2.5] == nil and v[true] == nil and v.fn == nil)
assert(round('plain') == 'plain' and round(4) == 4 and round(nil) == nil and round(print) == nil)
local t = {} t.self = t
local ok, why = round(t)
assert(ok == nil and why:find('holds itself'), why)
local deep = {} local d = deep for i = 1, 40 do d.x = {} d = d.x end
ok, why = round(deep)
assert(ok == nil and why:find('too deep'), why)
)lua") == "");
    // A payload's prefixes are not payloads.
    lua_State* L = luaL_newstate();
    luaL_dostring(L, "return {a={1,2,3}, b='text'}");
    std::string bytes, why;
    REQUIRE(mq::encode_actor_value(L, -1, bytes, why));
    lua_close(L);
    CHECK(mq::valid_actor_value(bytes));
    for (std::size_t n = 0; n < bytes.size(); ++n) CHECK_FALSE(mq::valid_actor_value(std::string_view(bytes).substr(0, n)));
}

TEST_CASE("Actors: a post office delivers to the exact mailbox, answers calls, and says why a call has no reply") {
    actors::Bus bus(actors::new_uuid(), 1);
    bus.set_client("acct", "Server", "Bob");
    std::vector<std::string> got;
    REQUIRE(bus.add_mailbox("lua:recv", [&](const actors::Envelope& e) {
        got.push_back(e.payload.value_or(""));
        bus.reply("lua:recv", e, "answer:" + e.payload.value_or(""));
    }));
    CHECK_FALSE(bus.add_mailbox("LUA:RECV", [](const actors::Envelope&) {})); // taken, in any case
    REQUIRE(bus.add_mailbox("lua:send", [](const actors::Envelope&) {}));

    bus.post("lua:send", to_mailbox("lua:recv"), "one");
    CHECK(got.empty()); // never from inside post()
    bus.process();
    CHECK(got == std::vector<std::string>{"one"});

    std::vector<std::pair<int, std::string>> replies;
    auto on_reply = [&](int status, const actors::Envelope& e) { replies.emplace_back(status, e.payload.value_or("")); };
    bus.post("lua:send", to_mailbox("lua:recv"), "two", on_reply);
    bus.process(); // delivered; its reply queued
    bus.process(); // the reply
    REQUIRE(replies.size() == 1);
    CHECK(replies[0] == std::pair<int, std::string>{0, "answer:two"});

    replies.clear();
    bus.post("lua:send", to_mailbox("lua:nobody"), "x", on_reply);
    bus.post("", to_mailbox("lua:recv"), "x", on_reply); // a call from no mailbox (MQ's actors.send)
    actors::Address other_client = to_mailbox("lua:recv");
    other_client.character = "Alice";
    bus.post("lua:send", other_client, "x", on_reply);
    // Two mailboxes end with "recv": a call to it is ambiguous (and none is named that exactly).
    REQUIRE(bus.add_mailbox("lua:other:recv", [](const actors::Envelope&) {}));
    actors::Address suffix = to_mailbox("recv");
    bus.post("lua:send", suffix, "x", on_reply);
    bus.process();
    bus.process();
    CHECK(std::count(replies.begin(), replies.end(), std::pair<int, std::string>{actors::kRoutingFailed, ""}) == 3);
    CHECK(std::count(replies.begin(), replies.end(), std::pair<int, std::string>{actors::kAmbiguousRecipient, ""}) == 1);

    // A forgotten call's callback is not called; a removed mailbox gets nothing.
    replies.clear();
    bus.post("lua:send", to_mailbox("lua:recv"), "three", on_reply, 42);
    bus.forget_calls(42);
    bus.remove_mailbox("lua:recv");
    got.clear();
    bus.post("lua:send", to_mailbox("lua:recv"), "four");
    bus.process();
    bus.process();
    CHECK(replies.empty());
    CHECK(got.empty());
    CHECK(bus.pending_calls() == 0);
}

TEST_CASE("Actors: between post offices a message reaches every client its address matches, a call one") {
    Hub hub;
    Loop* bob_net = nullptr;
    auto bob = bus_on(hub, &bob_net, "Bob");
    auto alice = bus_on(hub, nullptr, "Alice");
    auto carol = bus_on(hub, nullptr, "Carol");
    std::vector<std::string> got;
    for (auto* b : {bob.get(), alice.get(), carol.get()}) {
        const std::string who = b->self().character;
        REQUIRE(b->add_mailbox("lua:recv", [&got, who, b](const actors::Envelope& e) {
            got.push_back(who + ":" + e.payload.value_or(""));
            b->reply("lua:recv", e, who);
        }));
    }
    auto pump = [&] {
        for (int i = 0; i < 3; ++i)
            for (auto* b : {bob.get(), alice.get(), carol.get()}) b->process();
    };

    bob->post("lua:recv", to_mailbox("lua:recv"), "all"); // every client, Bob too
    pump();
    std::sort(got.begin(), got.end());
    CHECK(got == std::vector<std::string>{"Alice:all", "Bob:all", "Carol:all"});

    got.clear();
    actors::Address to_carol = to_mailbox("lua:recv");
    to_carol.character = "carol";
    bob->post("lua:recv", to_carol, "only");
    pump();
    CHECK(got == std::vector<std::string>{"Carol:only"});

    std::vector<std::pair<int, std::string>> replies;
    auto on_reply = [&](int status, const actors::Envelope& e) { replies.emplace_back(status, e.payload.value_or("")); };
    bob->post("lua:recv", to_carol, "call", on_reply);
    bob->post("lua:recv", to_mailbox("lua:recv"), "call all", on_reply); // three clients: ambiguous
    pump();
    REQUIRE(replies.size() == 2);
    CHECK(std::count(replies.begin(), replies.end(), std::pair<int, std::string>{0, "Carol"}) == 1);
    CHECK(std::count(replies.begin(), replies.end(),
                     std::pair<int, std::string>{actors::kAmbiguousRecipient, ""}) == 1);

    // A call to a client that goes before it replies: ConnectionClosed.
    replies.clear();
    actors::Address to_bob = to_mailbox("lua:recv");
    to_bob.character = "Bob";
    alice->post("lua:recv", to_bob, "late", on_reply);
    bob_net->present = false;
    bob_net->in.clear();
    alice->process();
    REQUIRE(replies.size() == 1);
    CHECK(replies[0].first == actors::kConnectionClosed);
}

TEST_CASE("Actors: scripts in one client talk through require('actors') as MQ's do") {
    ScriptBox box;
    box.write("recv", R"lua(
local actors = require('actors')
assert(actors.ResponseStatus.RoutingFailed == -3 and actors.ResponseStatus.AmbiguousRecipient == -4)
local mine = actors.register(function(msg)
    local c = msg()
    if c.wait then mq.delay(10) end
    if c.boom then error('boom') end
    assert(msg.sender.mailbox == 'lua:send' and msg.sender.absolute_mailbox == true, 'the sender')
    print(('recv %s %s %s'):format(tostring(c.text), math.type(c.n), type(c.empty)))
    if c.n == 21 then msg:reply({answer = c.n * 2}) end
    if c.back then msg:send({id = 'back'}) end
end)
assert(tostring(mine) == 'dropbox lua:recv')
assert(actors.register(function() end) == nil, 'a second dropbox of the same name')
while true do mq.delay(10) end
)lua");
    box.write("send", R"lua(
local actors = require('actors')
local box = actors.register(function(msg)
    print('send got ' .. msg.content.id)
end)
box:send({script = 'recv'}, {text = 'hi', n = 3, empty = {}})
box:send({script = 'recv'}, {n = 21}, function(status, msg) print('reply ' .. status .. ' ' .. tostring(msg().answer)) end)
box:send({script = 'nobody'}, {n = 1}, function(status) print('nobody ' .. status) end)
actors.send({script = 'recv'}, {n = 1}, function(status) print('anonymous ' .. status) end)
box:send({script = 'recv'}, {back = true, text = 'b', n = 1})
box:send({script = 'recv'}, {wait = true})
box:send({script = 'recv'}, {boom = true})
local t = {} t.t = t
assert(not pcall(box.send, box, {script = 'recv'}, t), 'a table that holds itself')
local n = 0
for d in actors.iter() do n = n + 1 assert(d == box) end
assert(n == 1)
while true do mq.delay(10) end
)lua");
    box.run("recv");
    box.pulses(1); // recv registers
    box.run("send");
    box.pulses(6);
    INFO(box.all());
    CHECK(box.said("recv hi integer table"));
    CHECK(box.said("reply 0 42"));
    CHECK(box.said("nobody -3"));
    CHECK(box.said("anonymous -3"));
    CHECK(box.said("send got back"));
    CHECK(std::any_of(box.printed.begin(), box.printed.end(), [](const std::string& p) {
        return p.find("actor message") != std::string::npos && p.find("an actor handler cannot wait") != std::string::npos;
    }));
    CHECK(std::any_of(box.printed.begin(), box.printed.end(),
                      [](const std::string& p) { return p.find("actor message") != std::string::npos && p.find("boom") != std::string::npos; }));
    CHECK(box.scripts->running("recv")); // a handler's error leaves its script running (as MQ's)

    // A stopped script's mailbox goes: started again, it registers the same name.
    REQUIRE(box.scripts->stop("recv"));
    box.pulses(1);
    box.printed.clear();
    box.run("recv");
    box.pulses(2);
    // (Had its mailbox stayed, the first register would be nil, and the script's tostring assert would end it.)
    CHECK_FALSE(std::any_of(box.printed.begin(), box.printed.end(),
                            [](const std::string& p) { return p.find("recv ended with an error") != std::string::npos; }));
    CHECK(box.scripts->running("recv"));
}

TEST_CASE("Actors: a dropbox unregistered gets no more messages; a handler's mq.exit ends its script") {
    ScriptBox box;
    box.write("recv", R"lua(
local actors = require('actors')
local d
d = actors.register(function(msg)
    print('recv ' .. msg().n)
    if msg().n == 1 then d:unregister() end
    if msg().n == 9 then mq.exit() end
end)
actors.register('named', function(msg) print('named ' .. msg().n) if msg().n == 9 then mq.exit() end end)
while true do mq.delay(10) end
)lua");
    box.write("send", R"lua(
local actors = require('actors')
actors.send({script = 'recv'}, {n = 1})
mq.delay(50)
actors.send({script = 'recv'}, {n = 2})
actors.send({script = 'recv', mailbox = 'named'}, {n = 3})
mq.delay(50)
actors.send({mailbox = 'lua:recv:named', absolute_mailbox = true}, {n = 9})
mq.delay(1000)
)lua");
    box.run("recv");
    box.pulses(1);
    box.run("send");
    box.pulses(20);
    INFO(box.all());
    CHECK(box.said("recv 1"));
    CHECK_FALSE(box.said("recv 2"));
    CHECK(box.said("named 3"));
    CHECK(box.said("named 9"));
    CHECK_FALSE(box.scripts->running("recv"));
}

TEST_CASE("Actors: scripts of two clients reach each other by character") {
    Hub hub;
    auto bob_bus = bus_on(hub, nullptr, "Bob");
    auto alice_bus = bus_on(hub, nullptr, "Alice");
    ScriptBox bob(bob_bus.get()), alice(alice_bus.get());
    const char* peer = R"lua(
local actors = require('actors')
local me = ...
local box = actors.register(function(msg)
    local c = msg()
    print(('%s got %s from %s'):format(me, c.text, msg.sender.character))
    if c.ask then msg:reply(me) end
end)
while true do mq.delay(10) end
)lua";
    bob.write("peer", peer);
    alice.write("peer", peer);
    bob.write("ask", R"lua(
local actors = require('actors')
local box = actors.register(function() end)
box:send({script = 'peer', character = 'Alice'}, {text = 'hello'})
box:send({script = 'peer', character = 'Alice'}, {text = 'question', ask = true},
         function(status, msg) print('answer ' .. status .. ' ' .. tostring(msg())) end)
box:send({script = 'peer'}, {text = 'everyone'})
while true do mq.delay(10) end
)lua");
    std::string why;
    REQUIRE(bob.scripts->run("peer", {"bob"}, &why));
    REQUIRE(alice.scripts->run("peer", {"alice"}, &why));
    bob.pulses(1);
    alice.pulses(1);
    bob.run("ask");
    for (int i = 0; i < 6; ++i) {
        bob.pulses(1);
        alice.pulses(1);
    }
    const std::string both = bob.all() + alice.all();
    INFO(both);
    CHECK(alice.said("alice got hello from Bob"));
    CHECK(alice.said("alice got question from Bob"));
    CHECK(alice.said("alice got everyone from Bob"));
    CHECK(bob.said("bob got everyone from Bob"));
    CHECK_FALSE(bob.said("bob got hello from Bob"));
    CHECK(bob.said("answer 0 alice"));
}

TEST_CASE("Actors: a presence file says who a client is, and junk says nothing") {
    actors::Presence p{{"0123abcd", 4321, "acct", "Server Name", "Bob"}, 51234};
    const std::string text = actors::presence_text(p);
    auto back = actors::parse_presence(text);
    REQUIRE(back);
    CHECK(*back == p);
    CHECK_FALSE(actors::parse_presence(""));
    CHECK_FALSE(actors::parse_presence("uuid=0123\nport=1\n"));                     // not the format
    CHECK_FALSE(actors::parse_presence("hailstone-actors 1\nuuid=0123\n"));         // no port
    CHECK_FALSE(actors::parse_presence("hailstone-actors 1\nuuid=../x\nport=5\n")); // not a uuid
    CHECK_FALSE(actors::parse_presence("hailstone-actors 1\nuuid=ab\nport=0\n"));   // no port
    CHECK(actors::parse_presence("hailstone-actors 1\r\nuuid=ab\r\nport=5\r\n"));   // (Windows line ends)
    actors::Presence odd = p;
    odd.id.character = "Bob\nport=1";
    CHECK(actors::parse_presence(actors::presence_text(odd))->port == 51234); // a line break cannot add a field
}

TEST_CASE("Actors: a held lock file is held until let go, for this process too") {
    test::ScratchDir dir("hailstone_actors_lock");
    const fs::path file = dir.path() / "x.lock";
    CHECK_FALSE(platform::lock_file_held(file)); // missing
    platform::HeldLock lock;
    std::string why;
    REQUIRE_MESSAGE(lock.take(file, why), why);
    CHECK(platform::lock_file_held(file));
    platform::HeldLock second;
    CHECK_FALSE(second.take(file, why));
    lock.release();
    CHECK_FALSE(platform::lock_file_held(file));
    CHECK_FALSE(fs::exists(file));
    std::ofstream(file) << "left by a crash"; // a file no one holds
    CHECK_FALSE(platform::lock_file_held(file));
}

TEST_CASE("Actors: the mesh finds the clients by their presence files and carries messages between them") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the mesh is not tested");
        return;
    }
    test::ScratchDir dir("hailstone_actors_mesh");
    const fs::path folder = dir.path() / "actors";
    auto options = [&] {
        actors::MeshOptions o;
        o.dir = folder;
        o.scan_every = std::chrono::hours(1); // (scans come from scan_now: the test decides when)
        return o;
    };
    std::string error;
    core::LoopWake wake_b; // b's owner's loop (a box's), told when a message is queued
    auto a = actors::MeshNetwork::open(options(), error);
    REQUIRE_MESSAGE(a, error);
    actors::MeshOptions ob = options();
    ob.wake = &wake_b;
    auto b = actors::MeshNetwork::open(std::move(ob), error);
    REQUIRE_MESSAGE(b, error);
    const actors::Identity ida{actors::new_uuid(), 1, "acct", "Server", "Alice"};
    const actors::Identity idb{actors::new_uuid(), 2, "acct", "Server", "Bob"};
    a->announce(ida);
    b->announce(idb);
    // Each writes its file on its own thread: a scan right after may not see the other's yet.
    auto sees = [](actors::MeshNetwork& m, std::size_t count) {
        for (int i = 0; i < 100; ++i) {
            REQUIRE(m.scan_now());
            if (m.peers().size() == count) return true;
            m.wait(10);
        }
        return false;
    };
    REQUIRE(sees(*a, 1));
    REQUIRE(sees(*b, 1));
    REQUIRE(a->peers().size() == 1);
    CHECK(a->peers()[0] == idb);
    REQUIRE(b->peers().size() == 1);
    CHECK(b->peers()[0] == ida);

    // A subscriber's connection is made in the background (ZeroMQ's slow joiner): sent again until one arrives.
    auto deliver = [&](actors::MeshNetwork& from, actors::MeshNetwork& to, const std::string& uuid) {
        const std::vector<std::byte> body{std::byte{1}, std::byte{2}, std::byte{3}};
        for (int i = 0; i < 100; ++i) {
            from.send(uuid, body);
            to.wait(20);
            auto got = to.receive();
            if (!got.empty()) return got.front() == body;
        }
        return false;
    };
    CHECK(deliver(*a, *b, idb.uuid));
    // The network's thread queues the message first and tells the loop after: it may have been read in between.
    for (int i = 0; i < 100 && wake_b.notifies() == 0; ++i) b->wait(10);
    CHECK(wake_b.notifies() > 0);
    CHECK(deliver(*b, *a, {}));

    // A new character is written to the file, and the others read it at their next scan.
    actors::Identity renamed = idb;
    renamed.character = "Robert";
    b->announce(renamed);
    bool seen = false;
    for (int i = 0; i < 50 && !seen; ++i) { // (b writes it on its own thread)
        REQUIRE(a->scan_now());
        seen = a->peers().size() == 1 && a->peers()[0] == renamed;
        if (!seen) a->wait(10);
    }
    CHECK(seen);

    // A client that ends removes its files; one that crashed (its .peer left, its .lock held by no one) is removed
    // by the first scan that sees it, while one whose lock is held stays.
    const fs::path b_peer = folder / (idb.uuid + ".peer");
    CHECK(fs::exists(b_peer));
    b.reset();
    CHECK_FALSE(fs::exists(b_peer));
    CHECK_FALSE(fs::exists(folder / (idb.uuid + ".lock")));
    REQUIRE(a->scan_now());
    CHECK(a->peers().empty());

    const std::string crashed = actors::new_uuid(), held = actors::new_uuid();
    std::ofstream(folder / (crashed + ".peer")) << actors::presence_text({{crashed, 3, "", "", "Gone"}, 1});
    std::ofstream(folder / (crashed + ".lock")) << "";
    platform::HeldLock held_lock;
    std::string why;
    REQUIRE(held_lock.take(folder / (held + ".lock"), why));
    std::ofstream(folder / (held + ".peer")) << actors::presence_text({{held, 4, "", "", "Here"}, 1});
    REQUIRE(a->scan_now());
    CHECK_FALSE(fs::exists(folder / (crashed + ".peer")));
    CHECK_FALSE(fs::exists(folder / (crashed + ".lock")));
    REQUIRE(a->peers().size() == 1);
    CHECK(a->peers()[0].character == "Here");
}
