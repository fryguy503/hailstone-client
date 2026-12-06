// Find servers (docs/server-index.md): the server index (core/server_index.h) with its signature, its servers against
// the player's saved servers and add-ons (app/server_finder.h), a saved server's index id, and the add-on manager
// fetching and caching the index and offering a server's required add-ons one card after another. Malformed and
// random input is refused without a crash.

#include <doctest/doctest.h>

#include <algorithm>
#include <random>

#include "addon_test_util.h"
#include "app/addon_manager.h"
#include "app/server_finder.h"
#include "core/atomic_file.h"
#include "core/server_index.h"
#include "core/server_profile.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::app;
using namespace hailstone::addon_test;
namespace fs = std::filesystem;

namespace {

const Keys kRelease(9);  // the index's signer (the release key)
const Keys kAddonKey(5); // an add-on's own
const std::string kServerIndexUrl =
    "https://raw.githubusercontent.com/o/servers/HEAD/hailstone-server-index.txt";
const std::string kAddonIndexUrl = "https://raw.githubusercontent.com/o/index/HEAD/hailstone-addon-index.txt";

std::string signed_text(const std::string& body, const Keys& key = kRelease) {
    return body + "signature " + hex_encode(ed25519_sign(key.secret, body)) + "\n";
}

std::string index_body() {
    return "hailstone-server-index 1\n"
           "# a comment\n"
           "server zeta login.zeta.example 5999\n"
           "name zeta Zeta Classic\n"
           "desc zeta Classic progression, boxing allowed\n"
           "server alpha login.alpha.example 5998\n"
           "name   alpha   alpha custom  \n"
           "desc alpha Custom content \xC3\xA9t\xC3\xA9\n"
           "discord alpha https://discord.gg/abc\n"
           "web alpha https://alpha.example\n"
           "addon alpha alphaui required\n"
           "addon alpha meter recommended\n"
           "future alpha record\n";
}

ServerIndex parsed(const std::string& body) {
    std::string why;
    auto index = parse_server_index(signed_text(body), kRelease.pub, &why);
    REQUIRE_MESSAGE(index, why);
    return *index;
}

} // namespace

TEST_CASE("server_index: a signed index reads, sorted by name") {
    const ServerIndex index = parsed(index_body());
    CHECK_FALSE(index.serial);
    REQUIRE(index.servers.size() == 2);
    const ServerIndexEntry& a = index.servers[0];
    CHECK(a.id == "alpha"); // "alpha custom" before "Zeta Classic", in any case
    CHECK(a.host == "login.alpha.example");
    CHECK(a.port == 5998);
    CHECK(a.name == "alpha custom");
    CHECK(a.description == "Custom content \xC3\xA9t\xC3\xA9");
    CHECK(a.discord == "https://discord.gg/abc");
    CHECK(a.website == "https://alpha.example");
    REQUIRE(a.addons.size() == 2);
    CHECK(a.addons[0].name == "alphaui");
    CHECK(a.addons[0].required);
    CHECK(a.addons[1].name == "meter");
    CHECK_FALSE(a.addons[1].required);
    const ServerIndexEntry& z = index.servers[1];
    CHECK(z.id == "zeta");
    CHECK(z.discord.empty());
    CHECK(z.website.empty());
    CHECK(z.addons.empty());
    CHECK(parsed("hailstone-server-index 1\r\nserial 42\r\n").serial == 42u);
    CHECK(parsed("hailstone-server-index 1\n").servers.empty());
}

TEST_CASE("server_index: what is refused") {
    std::string why;
    CHECK_FALSE(parse_server_index(index_body(), kRelease.pub, &why)); // not signed
    CHECK(why.find("not signed") != std::string::npos);
    CHECK_FALSE(parse_server_index(signed_text(index_body(), Keys(1)), kRelease.pub, &why)); // another key
    CHECK(why.find("release key") != std::string::npos);
    std::string tampered = signed_text(index_body());
    tampered.replace(tampered.find("5999"), 4, "5997");
    CHECK_FALSE(parse_server_index(tampered, kRelease.pub));
    CHECK_FALSE(parse_server_index(signed_text(index_body()) + "server x h 1\n", kRelease.pub)); // after it

    const std::string head = "hailstone-server-index 1\nserver s h.example 5999\n";
    const std::string ok = "name s S\ndesc s D\n";
    const std::string desc200(200, 'x');
    std::string desc200_multibyte;
    for (int i = 0; i < 200; ++i) desc200_multibyte += "\xC3\xA9";
    CHECK(parse_server_index(signed_text(head + "name s S\ndesc s " + desc200 + "\n"), kRelease.pub));
    CHECK(parse_server_index(signed_text(head + "name s S\ndesc s " + desc200_multibyte + "\n"), kRelease.pub));
    CHECK(parse_server_index(signed_text(head + "name s " + std::string(64, 'n') + "\ndesc s D\n"), kRelease.pub));
    for (const std::string& bad : std::vector<std::string>{
             "hailstone-server-index 2\n",
             "something-else 1\n",
             "hailstone-server-index 1 extra\n",
             "hailstone-server-index 1\nserver Bad h.example 1\nname Bad B\ndesc Bad D\n", // upper case id
             "hailstone-server-index 1\nserver -s h.example 1\nname -s B\ndesc -s D\n",
             "hailstone-server-index 1\nserver s h_x 1\n" + ok,
             "hailstone-server-index 1\nserver s h.example 0\n" + ok,
             "hailstone-server-index 1\nserver s h.example 65536\n" + ok,
             "hailstone-server-index 1\nserver s h.example 59x\n" + ok,
             "hailstone-server-index 1\nserver s h.example\n" + ok,
             "hailstone-server-index 1\nserver s h.example 1 extra\n" + ok,
             head + ok + "server s other.example 1\n",       // a repeated id
             "hailstone-server-index 1\nname s S\nserver s h.example 1\ndesc s D\n", // before its server
             head + "desc s D\n",                             // no name
             head + "name s S\n",                             // no description
             head + ok + "desc s again\n",
             head + ok + "name s again\n",
             head + "name s " + std::string(65, 'n') + "\ndesc s D\n",
             head + "name s S\ndesc s " + desc200 + "x\n",
             head + "name s S\ndesc s with\x01control\n",
             head + "name s \ndesc s D\n",
             head + ok + "discord s http://discord.gg/x\n",
             head + ok + "web s https://\n",
             head + ok + "web s https://a.example extra\n",
             head + ok + "web s https://a.example\nweb s https://b.example\n",
             head + ok + "web s https://" + std::string(200, 'a') + "\n",
             head + ok + "addon s ui needed\n",
             head + ok + "addon s bad/name required\n",
             head + ok + "addon s ui required extra\n",
             head + ok + "addon s ui required\naddon s UI recommended\n",
             head + ok + "serial 0\n",
             head + ok + "serial 1\nserial 2\n",
         }) {
        CHECK_MESSAGE(!parse_server_index(signed_text(bad), kRelease.pub), bad);
    }
    std::string many = head + ok;
    for (int i = 0; i < 17; ++i) many += "addon s a" + std::to_string(i) + " recommended\n";
    CHECK_FALSE(parse_server_index(signed_text(many), kRelease.pub));
}

TEST_CASE("server_index: random and cut-off input is refused without a crash") {
    const std::string good = signed_text(index_body());
    for (std::size_t n = 0; n < good.size(); n += 7) (void)parse_server_index(good.substr(0, n), kRelease.pub);
    std::mt19937 rng(12345);
    for (int round = 0; round < 300; ++round) {
        std::string text = good;
        const int flips = 1 + static_cast<int>(rng() % 8);
        for (int i = 0; i < flips; ++i)
            text[rng() % text.size()] = static_cast<char>(rng() % 256);
        (void)parse_server_index(text, kRelease.pub);
        std::string body = index_body();
        for (int i = 0; i < flips; ++i) body[rng() % body.size()] = static_cast<char>(rng() % 128);
        (void)parse_server_index(signed_text(body), kRelease.pub); // signed: the parser itself sees it
    }
    CHECK_FALSE(parse_server_index(std::string(kMaxServerIndexBytes + 1, 'x'), kRelease.pub));
}

TEST_CASE("server_finder: the index against the saved servers and add-ons") {
    const ServerIndex index = parsed(index_body());
    AddonIndex addons;
    addons.addons.push_back({"alphaui", "owner/alphaui", kAddonKey.pub});
    addons.addons.push_back({"meter", "owner/meter", kAddonKey.pub});

    SUBCASE("nothing saved, nothing installed") {
        auto list = server_finder_entries(index, &addons, {}, {});
        REQUIRE(list.size() == 2);
        CHECK(list[0].server.id == "alpha");
        CHECK(list[0].profile.empty());
        CHECK_FALSE(list[0].moved);
        REQUIRE(list[0].addons.size() == 2);
        CHECK(list[0].addons[0].state == ServerFinderAddon::State::Missing);
        CHECK(list[0].addons[0].source == "owner/alphaui");
        CHECK(list[0].addons[0].key == kAddonKey.pub);
        auto missing = server_finder_missing_required(list[0]);
        REQUIRE(missing.size() == 1); // the recommended one is not offered by Add
        CHECK(missing[0]->name == "alphaui");
    }
    SUBCASE("an add-on the add-on index does not list has nothing to install from") {
        auto list = server_finder_entries(index, nullptr, {}, {});
        CHECK(list[0].addons[0].state == ServerFinderAddon::State::Unlisted);
        CHECK(server_finder_missing_required(list[0]).empty());
    }
    SUBCASE("installed by name or by repository") {
        AddonsHad had;
        had.names = {"AlphaUI"};
        had.sources = {"owner/meter@v2"};
        auto list = server_finder_entries(index, &addons, {}, had);
        CHECK(list[0].addons[0].state == ServerFinderAddon::State::Installed);
        CHECK(list[0].addons[1].state == ServerFinderAddon::State::Installed);
        CHECK(server_finder_missing_required(list[0]).empty());
    }
    SUBCASE("a saved server is the listing's by its index id, else by its address") {
        ServerProfile by_id;
        by_id.id = "mine";
        by_id.host = "login.alpha.example";
        by_id.port = 5998;
        by_id.index_id = "alpha";
        ServerProfile by_hand;
        by_hand.id = "zeta-by-hand";
        by_hand.host = "LOGIN.ZETA.EXAMPLE.";
        by_hand.port = 5999;
        auto list = server_finder_entries(index, &addons, {by_hand, by_id}, {});
        CHECK(list[0].profile == "mine");
        CHECK_FALSE(list[0].moved);
        CHECK(list[1].profile == "zeta-by-hand");
        CHECK_FALSE(list[1].moved);
    }
    SUBCASE("a listing that moved: its saved server is offered the new address") {
        ServerProfile old;
        old.id = "alpha";
        old.host = "old.alpha.example";
        old.port = 5998;
        old.index_id = "alpha";
        auto list = server_finder_entries(index, &addons, {old}, {});
        CHECK(list[0].profile == "alpha");
        CHECK(list[0].moved);
        // The same address on another port is a move too; a server added by hand at another address is not this one.
        old.host = "login.alpha.example";
        old.port = 5997;
        CHECK(server_finder_entries(index, &addons, {old}, {})[0].moved);
        old.index_id.clear();
        CHECK(server_finder_entries(index, &addons, {old}, {})[0].profile.empty());
    }
}

TEST_CASE("server_finder: Add's saved server keeps the index id") {
    test::ScratchDir dir{"server_finder_profile"};
    const ServerIndex index = parsed(index_body());
    ServerProfile p = server_finder_profile(index.servers[0], dir.path());
    CHECK(p.id == "alpha-custom");
    CHECK(p.name == "alpha custom");
    CHECK(p.host == "login.alpha.example");
    CHECK(p.port == 5998);
    CHECK(p.index_id == "alpha");
    REQUIRE(save_profile(p, dir.path()));
    auto back = load_profile(p.id, dir.path());
    REQUIRE(back);
    CHECK(back->index_id == "alpha");
    CHECK(server_finder_profile(index.servers[0], dir.path()).id == "alpha-custom-2"); // its folder is taken
    // Cleared, the key goes.
    back->index_id.clear();
    REQUIRE(save_profile(*back, dir.path()));
    CHECK(load_profile(p.id, dir.path())->index_id.empty());
}

TEST_CASE("addon_manager: the server index is fetched, cached and checked") {
    test::ScratchDir dir{"server_index"};
    FakeGitHub github;
    std::int64_t clock = 1'000'000;
    auto start = [&](std::optional<Ed25519PublicKey> key = kRelease.pub) {
        AddonsEnv env;
        env.data_dir = dir.path();
        env.client_version = "0.2.0-alpha";
        env.platform = this_platform();
        env.fetch = github.fetch();
        env.now = [&clock] { return clock; };
        env.server_index_url = kServerIndexUrl;
        env.index_key = key;
        auto m = std::make_unique<AddonManager>(std::move(env));
        m->refresh_server_index(false);
        m->wait_idle();
        return m;
    };
    auto asked = [&] {
        std::lock_guard lock(github.mutex);
        return std::count(github.asked.begin(), github.asked.end(), kServerIndexUrl);
    };

    SUBCASE("none there: no index, and the list says why") {
        auto m = start();
        CHECK_FALSE(m->status().server_index);
        CHECK_FALSE(m->status().server_index_fetching);
        CHECK(m->status().server_index_error.find("could not be fetched") != std::string::npos);
    }
    SUBCASE("fetched once, then from the cache within addons.check_hours") {
        github.files[kServerIndexUrl] = signed_text(index_body());
        auto m = start();
        REQUIRE(m->status().server_index);
        CHECK(m->status().server_index->servers.size() == 2);
        CHECK(m->status().server_index_error.empty());
        CHECK(asked() == 1);
        m.reset();
        github.files.erase(kServerIndexUrl);
        m = start();
        CHECK(m->status().server_index); // the cached one
        CHECK(m->status().server_index_error.empty());
        CHECK(asked() == 1);
        // Past the interval it is fetched again; failing, the cached one stays.
        clock += 25 * 3600;
        m = start();
        CHECK(m->status().server_index);
        CHECK(asked() == 2);
        // A changed cache file is checked again: not used.
        write_file_atomic(dir.path() / "server-index.txt", index_body() + "signature 00\n");
        m = start();
        CHECK_FALSE(m->status().server_index);
    }
    SUBCASE("one signed with another key is not used or kept") {
        github.files[kServerIndexUrl] = signed_text(index_body(), Keys(1));
        auto m = start();
        CHECK_FALSE(m->status().server_index);
        CHECK(m->status().server_index_error.find("not valid") != std::string::npos);
        CHECK_FALSE(fs::exists(dir.path() / "server-index.txt"));
    }
    SUBCASE("an older index than the one kept is not taken") {
        auto body = [](const std::string& serial, const std::string& id) {
            return "hailstone-server-index 1\n" + serial + "server " + id + " h.example 1\nname " + id +
                   " N\ndesc " + id + " D\n";
        };
        github.files[kServerIndexUrl] = signed_text(body("serial 200\n", "newer"));
        auto m = start();
        REQUIRE(m->status().server_index);
        for (const std::string& stale : {body("serial 100\n", "older"), body("", "unnumbered")}) {
            github.files[kServerIndexUrl] = signed_text(stale);
            m->refresh_server_index(true);
            m->wait_idle();
            REQUIRE(m->status().server_index);
            CHECK(m->status().server_index->servers[0].id == "newer");
        }
        github.files[kServerIndexUrl] = signed_text(body("serial 300\n", "newest"));
        m->refresh_server_index(true);
        m->wait_idle();
        CHECK(m->status().server_index->servers[0].id == "newest");
    }
    SUBCASE("larger than a manifest may be") {
        std::string body = "hailstone-server-index 1\n";
        for (int i = 0; body.size() < 100 * 1024; ++i) {
            const std::string id = "s" + std::to_string(i);
            body += "server " + id + " h" + std::to_string(i) + ".example 5999\nname " + id + " Server " +
                    std::to_string(i) + "\ndesc " + id + " " + std::string(150, 'd') + "\n";
        }
        github.files[kServerIndexUrl] = signed_text(body);
        auto m = start();
        REQUIRE(m->status().server_index);
        CHECK(m->status().server_index->servers.size() > 300);
    }
    SUBCASE("without a key nothing is fetched") {
        github.files[kServerIndexUrl] = signed_text(index_body());
        auto m = start(std::nullopt);
        CHECK_FALSE(m->status().server_index);
        CHECK(asked() == 0);
    }
}

TEST_CASE("addon_manager: a server's required add-ons are offered one card after another") {
    test::ScratchDir dir{"server_index_cards"};
    FakeGitHub github;
    AddonsEnv env;
    env.data_dir = dir.path();
    env.client_version = "0.2.0-alpha";
    env.platform = this_platform();
    env.fetch = github.fetch();
    env.index_key = kRelease.pub;
    AddonManager m(std::move(env));
    auto publish = [&](const std::string& repo, const std::string& name, const Keys& key) {
        const std::string zip = zip_of({{"init.lua", "-- " + name + "\n"}});
        github.release(repo, key.sign(manifest_for(name, "script", "1.0.0", "read", "any", zip, name + ".zip")),
                       name + ".zip", zip);
    };
    publish("owner/first", "first", kAddonKey);
    publish("owner/second", "second", Keys(7)); // not the key the index names

    m.inspect_for("Alpha Custom", {{"owner/first", {"first", kAddonKey.pub}},
                                   {"owner/second", {"second", kAddonKey.pub}},
                                   {"owner/first", {"first", kAddonKey.pub}}}); // once each
    m.wait_idle();
    AddonsStatus s = m.status();
    REQUIRE(s.offer);
    CHECK(s.offer->manifest.name == "first");
    CHECK(s.offer->needed_by == "Alpha Custom");
    CHECK(s.offer->for_server); // the card says the server requires it
    CHECK(s.message.find("which Alpha Custom requires") != std::string::npos);
    CHECK(s.offer->suggested); // held to the index's name and key
    CHECK(s.offer->blocked.empty());
    m.install_offer(); // the player's yes to this one: the next card follows
    m.wait_idle();
    s = m.status();
    REQUIRE(s.offer);
    CHECK(s.offer->manifest.name == "second");
    CHECK(s.offer->blocked.find("not signed with the key") != std::string::npos);
    m.cancel_offer(); // put away: the chain ends
    m.wait_idle();
    CHECK_FALSE(m.status().offer);
    CHECK(m.install_ready().size() == 1); // only the one said yes to

    // Install all: a recommended add-on's card says the server names it, not that it requires it.
    publish("owner/third", "third", kAddonKey);
    m.inspect_for("Alpha Custom", {{"owner/third", {"third", kAddonKey.pub}, false}});
    m.wait_idle();
    s = m.status();
    REQUIRE(s.offer);
    CHECK(s.offer->manifest.name == "third");
    CHECK_FALSE(s.offer->for_server);
    CHECK(s.message.find("which Alpha Custom names") != std::string::npos);
    m.cancel_offer();
    m.wait_idle();
}
