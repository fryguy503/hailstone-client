// Suggested add-ons (docs/addons.md "Suggested add-ons"): the add-on index (core/addon_index.h) with its signature,
// matching a login server's worlds, which suggestions the player sees (app/addon_suggest.h), a server's own
// hailstone.cfg [addons] suggest, and the add-on manager fetching and caching the index and holding a suggestion's
// install card to the index's name and key. Malformed and random input is refused without a crash.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <random>

#include "addon_test_util.h"
#include "app/addon_catalog_cache.h"
#include "app/addon_manager.h"
#include "app/addon_suggest.h"
#include "core/addon_index.h"
#include "core/atomic_file.h"
#include "plugin/policy.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::app;
using namespace hailstone::addon_test;
namespace fs = std::filesystem;

namespace {

const Keys kRelease(9); // the index's signer (the release key)
const Keys kAddonKey(5); // the add-on's own
const std::string kIndexUrl = "https://raw.githubusercontent.com/o/index/HEAD/hailstone-addon-index.txt";

std::string signed_index(const std::string& body, const Keys& key = kRelease) {
    return body + "signature " + hex_encode(ed25519_sign(key.secret, body)) + "\n";
}

std::string index_body(const Ed25519PublicKey& addon_key = kAddonKey.pub) {
    return "hailstone-addon-index 1\n"
           "# a comment\n"
           "addon autoloot owner/autoloot " + hex_encode(addon_key) + "\n"
           "world autoloot login.example.net Loot World\n"
           "world autoloot * Loot World Two\n"
           "future record\n";
}

std::string two_addons_index_body() {
    return "hailstone-addon-index 1\n"
           "addon autoloot owner/autoloot " + hex_encode(kAddonKey.pub) + "\n"
           "world autoloot * Loot World\n"
           "addon buff owner/buff " + hex_encode(kAddonKey.pub) + "\n";
}

void publish_signed(FakeGitHub& github, const std::string& repo, const std::string& name, const std::string& version,
                    const Keys& key = kAddonKey) {
    const std::string zip = zip_of({{"init.lua", "-- " + name + "\n"}});
    github.release(repo, key.sign(manifest_for(name, "script", version, "read", "any", zip, name + ".zip")),
                   name + ".zip", zip);
}

std::size_t manifest_requests(FakeGitHub& github) {
    std::lock_guard lock(github.mutex);
    return std::count_if(github.asked.begin(), github.asked.end(),
                         [](const std::string& url) { return url.ends_with("/hailstone-addon.txt"); });
}

std::unique_ptr<AddonManager> start_store(test::ScratchDir& dir, FakeGitHub& github, std::int64_t& clock,
                                          int check_hours = 6, AddonFetch fetch = {}) {
    AddonsEnv env;
    env.data_dir = dir.path();
    env.client_version = "0.2.0-alpha";
    env.platform = this_platform();
    env.fetch = fetch ? std::move(fetch) : github.fetch();
    env.index_url = kIndexUrl;
    env.index_key = kRelease.pub;
    env.now = [&clock] { return clock; };
    env.settings.check_hours = check_hours;
    auto m = std::make_unique<AddonManager>(std::move(env));
    m->refresh_index(false);
    m->wait_idle();
    return m;
}

AddonFetch holding_fetch(FakeGitHub& github, std::mutex& mutex, std::condition_variable& cv, bool& entered,
                         bool& release, std::string fragment = {}) {
    AddonFetch inner = github.fetch();
    return [&, inner = std::move(inner), fragment = std::move(fragment)](const std::string& url, const auto& allow,
                                                                         const auto& sink, const auto& keep_going) {
        if (url.ends_with("/hailstone-addon.txt") && (fragment.empty() || url.find(fragment) != std::string::npos)) {
            std::unique_lock lock(mutex);
            entered = true;
            cv.notify_all();
            cv.wait(lock, [&] { return release; });
        }
        return inner(url, allow, sink, keep_going);
    };
}

AddonFetch unreachable_fetch(FakeGitHub& github, std::string fragment) {
    AddonFetch inner = github.fetch();
    return [inner = std::move(inner), fragment = std::move(fragment)](
               const std::string& url, const auto& allow, const auto& sink, const auto& keep_going) {
        if (url.ends_with("/hailstone-addon.txt") && url.find(fragment) != std::string::npos) {
            platform::HttpGetResult r;
            r.ok = false;
            r.status = 0;
            r.error = "connection lost";
            return r;
        }
        return inner(url, allow, sink, keep_going);
    };
}

AddonFetch dropped_fetch(FakeGitHub& github, std::string fragment) {
    AddonFetch inner = github.fetch();
    return [inner = std::move(inner), fragment = std::move(fragment)](
               const std::string& url, const auto& allow, const auto& sink, const auto& keep_going) {
        if (url.ends_with("/hailstone-addon.txt") && url.find(fragment) != std::string::npos) {
            platform::HttpGetResult r;
            r.ok = false;
            r.status = 200; // headers came, the body dropped
            r.error = "connection reset";
            return r;
        }
        return inner(url, allow, sink, keep_going);
    };
}

AddonFetch oversized_fetch(FakeGitHub& github, std::string fragment) {
    AddonFetch inner = github.fetch();
    return [inner = std::move(inner), fragment = std::move(fragment)](
               const std::string& url, const auto& allow, const auto& sink, const auto& keep_going) {
        if (url.ends_with("/hailstone-addon.txt") && url.find(fragment) != std::string::npos) {
            const std::string body(70 * 1024, 'a');
            platform::HttpGetResult r;
            r.status = 200;
            if (!sink(std::as_bytes(std::span(body.data(), body.size())))) {
                r.ok = false;
                r.error = "cancelled";
            } else {
                r.ok = true;
            }
            return r;
        }
        return inner(url, allow, sink, keep_going);
    };
}

} // namespace

TEST_CASE("addon_index: a signed index reads") {
    std::string why;
    auto index = parse_addon_index(signed_index(index_body()), kRelease.pub, &why);
    REQUIRE_MESSAGE(index, why);
    REQUIRE(index->addons.size() == 1);
    CHECK(index->addons[0].name == "autoloot");
    CHECK(index->addons[0].source == "owner/autoloot");
    CHECK(index->addons[0].key == kAddonKey.pub);
    REQUIRE(index->worlds.size() == 2);
    CHECK(index->worlds[0].login == "login.example.net");
    CHECK(index->worlds[0].world == "Loot World");
    CHECK(index->worlds[1].login.empty());
    CHECK(index->worlds[1].world == "Loot World Two");
}

TEST_CASE("addon_index: what is refused") {
    std::string why;
    CHECK_FALSE(parse_addon_index(index_body(), kRelease.pub, &why)); // not signed
    CHECK(why.find("not signed") != std::string::npos);
    CHECK_FALSE(parse_addon_index(signed_index(index_body(), Keys(1)), kRelease.pub, &why)); // another key
    CHECK(why.find("release key") != std::string::npos);
    std::string tampered = signed_index(index_body());
    tampered.replace(tampered.find("Loot World"), 4, "Lost");
    CHECK_FALSE(parse_addon_index(tampered, kRelease.pub));
    CHECK_FALSE(parse_addon_index(signed_index(index_body()) + "addon x o/x " + hex_encode(kAddonKey.pub) + "\n",
                                  kRelease.pub)); // after the signature
    const std::string key = hex_encode(kAddonKey.pub);
    for (const std::string& bad : std::vector<std::string>{
             "hailstone-addon-index 2\n",
             "something-else 1\n",
             "hailstone-addon-index 1\naddon bad/name owner/r " + key + "\n",
             "hailstone-addon-index 1\naddon a not-a-link " + key + "\n",
             "hailstone-addon-index 1\naddon a owner/r@v1 " + key + "\n", // a tag: the index names a repository
             "hailstone-addon-index 1\naddon a owner/r 1234\n",
             "hailstone-addon-index 1\naddon a owner/r " + key + " extra\n",
             "hailstone-addon-index 1\naddon a owner/r " + key + "\naddon A owner/s " + key + "\n",
             "hailstone-addon-index 1\nworld a * Some World\n", // an add-on not listed above it
             "hailstone-addon-index 1\naddon a owner/r " + key + "\nworld a bad/host Some World\n",
             "hailstone-addon-index 1\naddon a owner/r " + key + "\nworld a *\n",
             "hailstone-addon-index 1\naddon a owner/r " + key + "\nworld a * " + std::string(65, 'w') + "\n",
         })
        CHECK_MESSAGE(!parse_addon_index(signed_index(bad), kRelease.pub), bad);
    CHECK_FALSE(parse_addon_index(std::string(70 * 1024, '#'), kRelease.pub));
}

// The serial lets the client refuse an older signed index served again (one that still lists an add-on taken out, or
// a key replaced since).
TEST_CASE("addon_index: the serial, and an older index refused") {
    auto with_serial = [](const std::string& line) {
        std::string body = index_body();
        return body.insert(body.find('\n') + 1, line);
    };
    auto index = parse_addon_index(signed_index(with_serial("serial 1762700000\n")), kRelease.pub);
    REQUIRE(index);
    CHECK(index->serial == 1762700000u);
    CHECK_FALSE(parse_addon_index(signed_index(index_body()), kRelease.pub)->serial);
    for (const char* bad : {"serial 0\n", "serial x\n", "serial\n", "serial 1 2\n", "serial -3\n",
                            "serial 5\nserial 6\n"})
        CHECK_MESSAGE(!parse_addon_index(signed_index(with_serial(bad)), kRelease.pub), bad);

    using S = std::optional<std::uint64_t>;
    CHECK(addon_index_older(S{}, S{}).empty());        // neither has one: as before the serial
    CHECK(addon_index_older(S{}, S{5}).empty());
    CHECK(addon_index_older(S{5}, S{5}).empty());      // the same index again
    CHECK(addon_index_older(S{5}, S{6}).empty());
    CHECK_FALSE(addon_index_older(S{6}, S{5}).empty());
    CHECK_FALSE(addon_index_older(S{6}, S{}).empty()); // once a serial was seen, one without is older
}

TEST_CASE("addon_index: random and cut-off input is refused without a crash") {
    std::mt19937 rng(4321);
    const std::string good = signed_index(index_body());
    for (std::size_t cut = 0; cut < good.size(); ++cut) (void)parse_addon_index(good.substr(0, cut), kRelease.pub);
    for (int i = 0; i < 2000; ++i) {
        std::string s = good;
        for (int j = 0; j < 4; ++j) s[rng() % s.size()] = static_cast<char>(rng() & 0xff);
        (void)parse_addon_index(s, kRelease.pub);
        std::string junk(rng() % 300, '\0');
        for (char& c : junk) c = static_cast<char>(rng() & 0xff);
        (void)parse_addon_index(junk, kRelease.pub);
        (void)parse_dismissed_suggestions(junk);
    }
}

TEST_CASE("addon_index: a login's worlds find their add-ons") {
    const auto index = parse_addon_index(signed_index(index_body()), kRelease.pub);
    REQUIRE(index);
    // the world on its own login server, in any case, with outer spaces; the first listed world it is for
    auto m = addon_index_matches(*index, "Login.Example.NET.", {"Other", " loot world ", "Loot World Two"});
    REQUIRE(m.size() == 1);
    CHECK(m[0].addon.name == "autoloot");
    CHECK(m[0].world == " loot world ");
    // on another login server only the world listed for any ("*")
    CHECK(addon_index_matches(*index, "elsewhere.net", {"Loot World"}).empty());
    m = addon_index_matches(*index, "elsewhere.net", {"Loot World Two"});
    REQUIRE(m.size() == 1);
    CHECK(m[0].world == "Loot World Two");
    // a name that only contains the world's is another world
    CHECK(addon_index_matches(*index, "login.example.net", {"Loot World [Test]", "Loot"}).empty());
}

TEST_CASE("addon_suggest: what the player is offered") {
    const auto index = parse_addon_index(signed_index(index_body()), kRelease.pub);
    REQUIRE(index);
    const std::vector<std::string> worlds{"Loot World"};
    auto s = addon_suggestions(&*index, "login.example.net", worlds, {}, {}, {});
    REQUIRE(s.size() == 1);
    CHECK(s[0].name == "autoloot");
    CHECK(s[0].source == "owner/autoloot");
    CHECK(s[0].world == "Loot World");
    CHECK(s[0].key == kAddonKey.pub);
    CHECK_FALSE(s[0].from_server);
    CHECK(addon_suggestion_text(s[0], "My server") ==
          "Loot World has a Hailstone add-on for its own features: autoloot (owner/autoloot).");

    // not when the player has it: installed from the repository (any tag), by name by hand, or the server's own
    CHECK(addon_suggestions(&*index, "login.example.net", worlds, {}, {{}, {"Owner/AutoLoot@v2"}}, {}).empty());
    CHECK(addon_suggestions(&*index, "login.example.net", worlds, {}, {{"AutoLoot"}, {}}, {}).empty());
    // nor once put away
    CHECK(addon_suggestions(&*index, "login.example.net", worlds, {}, {}, {"owner/autoloot"}).empty());
    // no index, no world: nothing
    CHECK(addon_suggestions(nullptr, "login.example.net", worlds, {}, {}, {}).empty());
    CHECK(addon_suggestions(&*index, "login.example.net", {"Elsewhere"}, {}, {}, {}).empty());

    // the server's own suggestion: by its source; one the index lists keeps the index's name and key, once
    s = addon_suggestions(&*index, "x.net", {}, {"owner/other", "OWNER/autoloot", "owner/other#dev", "bad"}, {}, {});
    REQUIRE(s.size() == 2);
    CHECK(s[0].name.empty());
    CHECK(s[0].source == "owner/other");
    CHECK_FALSE(s[0].key);
    CHECK(s[0].from_server);
    CHECK(addon_suggestion_text(s[0], "My server") == "My server suggests a Hailstone add-on: owner/other.");
    CHECK(s[1].name == "autoloot");
    CHECK(s[1].key == kAddonKey.pub);
    s = addon_suggestions(&*index, "login.example.net", worlds, {"owner/autoloot"}, {}, {});
    REQUIRE(s.size() == 1);
    CHECK_FALSE(s[0].from_server); // the index's, with its world
}

TEST_CASE("addon_suggest: the suggestions put away for good, as hailstone.ini keeps them") {
    CHECK(parse_dismissed_suggestions("Owner/A|owner/b@v1||not a link|owner/a") ==
          std::vector<std::string>{"owner/a", "owner/b"});
    CHECK(join_dismissed_suggestions({"owner/a", "owner/b"}) == "owner/a|owner/b");
    CHECK(parse_dismissed_suggestions("").empty());
    CHECK(addon_repo_key("https://github.com/Owner/Repo/tree/main") == "owner/repo");
    CHECK(addon_repo_key("nope").empty());
}

TEST_CASE("hailstone.cfg: [addons] suggest") {
    std::vector<std::string> warnings;
    auto r = plugin::parse_server_cfg("[addons]\nsuggest = owner/one, https://github.com/owner/two  not/a/link\n",
                                      &warnings);
    CHECK(r.suggest_addons == std::vector<std::string>{"owner/one", "owner/two"});
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].find("not/a/link") != std::string::npos);
    CHECK(plugin::parse_server_cfg("[scripts]\nplayer = on\n").suggest_addons.empty());
}

TEST_CASE("addon_manager: the add-on index is fetched, cached and checked") {
    test::ScratchDir dir{"addon_index"};
    FakeGitHub github;
    std::int64_t clock = 1'000'000;
    auto start = [&](std::optional<Ed25519PublicKey> key = kRelease.pub) {
        AddonsEnv env;
        env.data_dir = dir.path();
        env.client_version = "0.2.0-alpha";
        env.platform = this_platform();
        env.fetch = github.fetch();
        env.now = [&clock] { return clock; };
        env.index_url = kIndexUrl;
        env.index_key = key;
        auto m = std::make_unique<AddonManager>(std::move(env));
        m->refresh_index(false);
        m->wait_idle();
        return m;
    };
    auto asked = [&] {
        std::lock_guard lock(github.mutex);
        return std::count(github.asked.begin(), github.asked.end(), kIndexUrl);
    };

    SUBCASE("none there: no index, and nothing else goes wrong") {
        auto m = start();
        CHECK_FALSE(m->status().index);
    }
    SUBCASE("fetched once, then from the cache within addons.check_hours") {
        github.files[kIndexUrl] = signed_index(index_body());
        auto m = start();
        REQUIRE(m->status().index);
        CHECK(m->status().index->addons.size() == 1);
        CHECK(asked() == 1);
        m.reset();
        github.files.erase(kIndexUrl);
        m = start();
        CHECK(m->status().index); // the cached one
        CHECK(asked() == 1);
        // a changed cache file is checked again: not used
        write_file_atomic(addons_dir(dir.path()) / "index.txt", index_body() + "signature 00\n");
        m = start();
        CHECK_FALSE(m->status().index);
    }
    SUBCASE("one signed with another key is not used or kept") {
        github.files[kIndexUrl] = signed_index(index_body(), Keys(1));
        auto m = start();
        CHECK_FALSE(m->status().index);
        CHECK_FALSE(fs::exists(addons_dir(dir.path()) / "index.txt"));
    }
    SUBCASE("an older index than the one kept is not taken") {
        auto body = [](const std::string& serial, const std::string& name) {
            return "hailstone-addon-index 1\n" + serial + "addon " + name + " owner/" + name + " " +
                   hex_encode(kAddonKey.pub) + "\n";
        };
        github.files[kIndexUrl] = signed_index(body("serial 200\n", "newer"));
        auto m = start();
        REQUIRE(m->status().index);
        CHECK(m->status().index->serial == 200u);
        for (const std::string& stale : {body("serial 100\n", "older"), body("", "unnumbered")}) {
            github.files[kIndexUrl] = signed_index(stale);
            m->refresh_index(true);
            m->wait_idle();
            REQUIRE(m->status().index);
            CHECK(m->status().index->addons[0].name == "newer");
            m = start();
            REQUIRE(m->status().index);
            CHECK(m->status().index->addons[0].name == "newer"); // the cache kept the newer one
        }
        github.files[kIndexUrl] = signed_index(body("serial 300\n", "newest"));
        m->refresh_index(true);
        m->wait_idle();
        CHECK(m->status().index->addons[0].name == "newest");
    }
    SUBCASE("an index without a serial still replaces one without") {
        github.files[kIndexUrl] = signed_index(index_body());
        auto m = start();
        REQUIRE(m->status().index);
        std::string body = index_body();
        body += "addon second owner/second " + hex_encode(kAddonKey.pub) + "\n";
        github.files[kIndexUrl] = signed_index(body);
        m->refresh_index(true);
        m->wait_idle();
        CHECK(m->status().index->addons.size() == 2);
    }
    SUBCASE("without a key nothing is fetched") {
        github.files[kIndexUrl] = signed_index(index_body());
        auto m = start(std::nullopt);
        CHECK_FALSE(m->status().index);
        CHECK(asked() == 0);
    }
}

TEST_CASE("addon_manager: a suggestion's install card is held to the index's name and key") {
    test::ScratchDir dir{"addon_index_offer"};
    FakeGitHub github;
    AddonsEnv env;
    env.data_dir = dir.path();
    env.client_version = "0.2.0-alpha";
    env.platform = this_platform();
    env.fetch = github.fetch();
    AddonManager m(std::move(env));
    auto publish = [&](const std::string& name, const Keys* key) {
        const std::string zip = zip_of({{"init.lua", "-- x\n"}});
        std::string manifest = manifest_for(name, "script", "1.0.0", "read", "any", zip, name + ".zip");
        if (key) manifest = key->sign(manifest);
        github.release("owner/autoloot", manifest, name + ".zip", zip);
    };
    auto offer = [&](std::optional<AddonExpect> expect) {
        m.inspect("owner/autoloot", std::move(expect));
        m.wait_idle();
        const AddonsStatus s = m.status();
        REQUIRE_MESSAGE(s.offer, s.message);
        return *s.offer;
    };
    const AddonExpect expect{"autoloot", kAddonKey.pub};

    publish("autoloot", &kAddonKey);
    AddonOffer o = offer(expect);
    CHECK(o.blocked.empty());
    CHECK(o.suggested);
    CHECK_FALSE(offer(std::nullopt).suggested);

    publish("autoloot", nullptr); // unsigned
    CHECK(offer(expect).blocked.find("not signed with the key") != std::string::npos);
    CHECK(offer(std::nullopt).blocked.empty()); // pasted by the player: unsigned is allowed by default
    const Keys other(7);
    publish("autoloot", &other);
    CHECK(offer(expect).blocked.find("not signed with the key") != std::string::npos);
    publish("somethingelse", &kAddonKey);
    CHECK(offer(expect).blocked.find("not the autoloot") != std::string::npos);
}

TEST_CASE("addon_manager: the store lists the index's add-ons with their manifests") {
    test::ScratchDir dir{"addon_index_store"};
    FakeGitHub github;
    AddonsEnv env;
    env.data_dir = dir.path();
    env.client_version = "0.2.0-alpha";
    env.platform = this_platform();
    env.fetch = github.fetch();
    env.index_url = kIndexUrl;
    env.index_key = kRelease.pub;
    const Keys other(7);
    // autoloot (for two worlds), signed with the index's key; hud, signed with another; gone, with no repository;
    // newer, which needs a newer Hailstone
    github.files[kIndexUrl] = signed_index("hailstone-addon-index 1\n"
                                           "addon autoloot owner/autoloot " + hex_encode(kAddonKey.pub) + "\n"
                                           "world autoloot * Loot World\n"
                                           "world autoloot login.example.net Loot World Two\n"
                                           "world autoloot * Loot World\n"
                                           "addon hud owner/hud " + hex_encode(kAddonKey.pub) + "\n"
                                           "addon gone owner/gone " + hex_encode(kAddonKey.pub) + "\n"
                                           "addon newer owner/newer " + hex_encode(kAddonKey.pub) + "\n");
    const std::string zip = zip_of({{"init.lua", "-- x\n"}});
    std::string manifest = manifest_for("autoloot", "script", "1.3.0", "read", "any", zip, "autoloot.zip");
    github.release("owner/autoloot", kAddonKey.sign(manifest), "autoloot.zip", zip);
    github.release("owner/hud", other.sign(manifest_for("hud", "script", "1.0.0", "read", "any", zip, "hud.zip")),
                   "hud.zip", zip);
    const std::string needs =
        manifest_for("newer", "script", "1.0.0", "read", "any", zip, "newer.zip", "min_client 9.0.0\n");
    github.release("owner/newer", kAddonKey.sign(needs), "newer.zip", zip);

    AddonManager m(std::move(env));
    m.refresh_index(true);
    m.browse(false);
    m.wait_idle();
    AddonsStatus s = m.status();
    CHECK(s.browsed);
    CHECK_FALSE(s.browsing);
    CHECK(s.catalog_error.empty());
    REQUIRE(s.catalog.size() == 4);
    const AddonCatalogEntry& loot = s.catalog[0];
    CHECK(loot.addon.name == "autoloot");
    REQUIRE(loot.manifest);
    CHECK(loot.manifest->version_text == "1.3.0");
    CHECK(loot.problem.empty());
    CHECK(loot.worlds == std::vector<std::string>{"Loot World", "Loot World Two"}); // each once, in order
    CHECK_FALSE(s.catalog[1].manifest); // signed with another key than the index names
    CHECK(s.catalog[1].problem.find("not signed with the key") != std::string::npos);
    CHECK_FALSE(s.catalog[2].manifest);
    CHECK_FALSE(s.catalog[2].problem.empty());
    REQUIRE(s.catalog[3].manifest); // shown, but it cannot be installed here
    CHECK(s.catalog[3].problem.find("needs Hailstone 9.0.0") != std::string::npos);

    // once a run, unless asked again
    const std::size_t fetched = github.asked.size();
    m.browse(false);
    m.wait_idle();
    CHECK(github.asked.size() == fetched);
    m.browse(true);
    m.wait_idle();
    CHECK(github.asked.size() > fetched);
}

TEST_CASE("addon_manager: the store without an index says why it is empty") {
    test::ScratchDir dir{"addon_index_store_none"};
    FakeGitHub github;
    AddonsEnv env;
    env.data_dir = dir.path();
    env.client_version = "0.2.0-alpha";
    env.platform = this_platform();
    env.fetch = github.fetch();
    env.index_url = kIndexUrl; // nothing there
    env.index_key = kRelease.pub;
    AddonManager m(std::move(env));
    m.refresh_index(true);
    m.browse(false);
    m.wait_idle();
    const AddonsStatus s = m.status();
    CHECK(s.browsed);
    CHECK(s.catalog.empty());
    CHECK_FALSE(s.catalog_error.empty());
}

TEST_CASE("addon_manager: a dependency the index lists is offered from it, held to its name and key") {
    test::ScratchDir dir{"addon_index_dependency"};
    FakeGitHub github;
    github.files[kIndexUrl] = signed_index(index_body());
    AddonsEnv env;
    env.data_dir = dir.path();
    env.client_version = "0.2.0-alpha";
    env.platform = this_platform();
    env.fetch = github.fetch();
    env.index_url = kIndexUrl;
    env.index_key = kRelease.pub;
    AddonManager m(std::move(env));
    m.refresh_index(true);
    m.wait_idle();
    REQUIRE(m.status().index);
    auto publish = [&](const std::string& repo, const std::string& name, const Keys* key, const std::string& extra) {
        const std::string zip = zip_of({{"init.lua", "-- " + name + "\n"}});
        std::string manifest = manifest_for(name, "script", "1.0.0", "read", "any", zip, name + ".zip", extra);
        if (key) manifest = key->sign(manifest);
        github.release(repo, manifest, name + ".zip", zip);
    };
    // The record names a source of its own: the index's word wins.
    publish("owner/app", "app", nullptr, "requires autoloot owner/elsewhere\n");
    publish("owner/autoloot", "autoloot", &kAddonKey, "");

    m.inspect("owner/app");
    m.wait_idle();
    AddonsStatus s = m.status();
    REQUIRE(s.offer);
    REQUIRE(s.offer->needs.size() == 1);
    CHECK(s.offer->needs[0].link == "owner/autoloot");
    REQUIRE(s.offer->needs[0].expect);
    CHECK(s.offer->needs[0].expect->key == kAddonKey.pub);
    CHECK(s.offer->needs[0].text == "Needs autoloot: offered after this one, from Hailstone's add-on index.");
    m.install_offer();
    m.wait_idle();
    s = m.status();
    REQUIRE(s.offer);
    CHECK(s.offer->manifest.name == "autoloot");
    CHECK(s.offer->suggested); // held as a suggestion is
    CHECK(s.offer->blocked.empty());

    // Signed by someone else: its card comes up blocked.
    m.cancel_offer();
    m.wait_idle();
    REQUIRE(m.install_ready().size() == 1); // app, staged by the first yes
    const Keys other(7);
    publish("owner/autoloot", "autoloot", &other, "");
    m.inspect("owner/app");
    m.wait_idle();
    m.install_offer();
    m.wait_idle();
    s = m.status();
    REQUIRE(s.offer);
    CHECK(s.offer->blocked.find("not signed with the key") != std::string::npos);
}

TEST_CASE("addon_manager: the store keeps its manifests and shows them while the next fetch runs") {
    test::ScratchDir dir{"addon_index_kept"};
    FakeGitHub github;
    std::int64_t clock = 1'000'000;
    github.files[kIndexUrl] = signed_index(two_addons_index_body());
    publish_signed(github, "owner/autoloot", "autoloot", "1.3.0");
    publish_signed(github, "owner/buff", "buff", "1.0.0");
    auto m1 = start_store(dir, github, clock);
    m1->browse(false);
    m1->wait_idle();
    AddonsStatus s = m1->status();
    REQUIRE(s.catalog.size() == 2);
    REQUIRE(s.catalog[0].manifest);
    REQUIRE(s.catalog[1].manifest);
    CHECK(s.catalog[0].manifest->version_text == "1.3.0");
    CHECK(s.catalog[1].manifest->version_text == "1.0.0");
    CHECK(s.browsed);
    CHECK_FALSE(s.browsing);
    const fs::path catalog_file = addons_dir(dir.path()) / "catalog.txt";
    auto file = parse_addon_catalog(read_file(catalog_file));
    REQUIRE(file);
    CHECK(file->fetched == clock);
    CHECK(file->records.size() == 2);
    m1.reset();

    publish_signed(github, "owner/autoloot", "autoloot", "1.4.0");
    publish_signed(github, "owner/buff", "buff", "1.1.0");
    clock += 6 * 3600; // exactly addons.check_hours: old
    std::mutex m;
    std::condition_variable cv;
    bool entered = false, release = false;
    AddonFetch fetch = holding_fetch(github, m, cv, entered, release, "/owner/autoloot/");
    auto m2 = start_store(dir, github, clock, 6, std::move(fetch));
    m2->browse(false);
    {
        std::unique_lock lock(m);
        REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return entered; }));
    }
    // While the fetch is held back the kept list is shown, not as browsing.
    s = m2->status();
    CHECK(s.browsed);
    CHECK_FALSE(s.browsing);
    REQUIRE(s.catalog.size() == 2);
    REQUIRE(s.catalog[0].manifest);
    REQUIRE(s.catalog[1].manifest);
    CHECK(s.catalog[0].manifest->version_text == "1.3.0");
    CHECK(s.catalog[1].manifest->version_text == "1.0.0");
    {
        std::lock_guard lock(m);
        release = true;
    }
    cv.notify_all();
    m2->wait_idle();
    s = m2->status();
    REQUIRE(s.catalog.size() == 2);
    REQUIRE(s.catalog[0].manifest);
    REQUIRE(s.catalog[1].manifest);
    CHECK(s.catalog[0].manifest->version_text == "1.4.0");
    CHECK(s.catalog[1].manifest->version_text == "1.1.0");
    file = parse_addon_catalog(read_file(catalog_file));
    REQUIRE(file);
    CHECK(file->fetched == clock);
}

TEST_CASE("addon_manager: the store keeps an unreachable manifest, drops a 404 and ignores a changed one") {
    test::ScratchDir dir{"addon_index_cache_rules"};
    FakeGitHub github;
    std::int64_t clock = 1'000'000;
    github.files[kIndexUrl] = signed_index(two_addons_index_body());
    publish_signed(github, "owner/autoloot", "autoloot", "1.3.0");
    publish_signed(github, "owner/buff", "buff", "1.0.0");
    auto m1 = start_store(dir, github, clock);
    m1->browse(false);
    m1->wait_idle();
    REQUIRE(m1->status().catalog.size() == 2);
    const fs::path catalog_file = addons_dir(dir.path()) / "catalog.txt";

    SUBCASE("unreachable keeps the kept manifest, 404 drops it") {
        m1.reset();
        publish_signed(github, "owner/autoloot", "autoloot", "1.4.0");
        github.files.erase("https://github.com/owner/buff/releases/latest/download/hailstone-addon.txt");
        clock += 6 * 3600;
        auto m2 = start_store(dir, github, clock, 6, unreachable_fetch(github, "/owner/autoloot/"));
        m2->browse(false);
        m2->wait_idle();
        const AddonsStatus s = m2->status();
        REQUIRE(s.catalog.size() == 2);
        REQUIRE(s.catalog[0].manifest);
        CHECK(s.catalog[0].manifest->version_text == "1.3.0");
        CHECK(s.catalog[0].problem.empty());
        CHECK_FALSE(s.catalog[1].manifest);
        CHECK_FALSE(s.catalog[1].problem.empty());
        const auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        REQUIRE(file->records.size() == 1);
        CHECK(file->records[0].source == "owner/autoloot");
        CHECK(file->fetched == clock);
    }

    SUBCASE("with nothing reached the list keeps its age, and the next look fetches again") {
        m1.reset();
        const std::int64_t fetched_at = clock;
        clock += 6 * 3600;
        {
            auto m2 = start_store(dir, github, clock, 6, unreachable_fetch(github, "/releases/"));
            m2->browse(false);
            m2->wait_idle();
            REQUIRE(m2->status().catalog.size() == 2);
            CHECK(m2->status().catalog[0].manifest);
            const auto file = parse_addon_catalog(read_file(catalog_file));
            REQUIRE(file);
            CHECK(file->records.size() == 2);
            CHECK(file->fetched == fetched_at);
        }
        publish_signed(github, "owner/autoloot", "autoloot", "1.4.0");
        auto m3 = start_store(dir, github, clock, 6);
        m3->browse(false);
        m3->wait_idle();
        const AddonsStatus s = m3->status();
        REQUIRE(s.catalog.size() == 2);
        REQUIRE(s.catalog[0].manifest);
        CHECK(s.catalog[0].manifest->version_text == "1.4.0");
    }

    SUBCASE("a dropped body keeps the kept manifest, an answer over 64 KB drops it") {
        m1.reset();
        publish_signed(github, "owner/autoloot", "autoloot", "1.4.0");
        clock += 6 * 3600;
        {
            auto m2 = start_store(dir, github, clock, 6, dropped_fetch(github, "/owner/autoloot/"));
            m2->browse(false);
            m2->wait_idle();
            const AddonsStatus s = m2->status();
            REQUIRE(s.catalog.size() == 2);
            REQUIRE(s.catalog[0].manifest);
            CHECK(s.catalog[0].manifest->version_text == "1.3.0");
            CHECK(s.catalog[0].problem.empty());
            const auto file = parse_addon_catalog(read_file(catalog_file));
            REQUIRE(file);
            REQUIRE(file->records.size() == 2);
            CHECK(file->records[0].source == "owner/autoloot");
        }
        clock += 6 * 3600;
        {
            auto m3 = start_store(dir, github, clock, 6, oversized_fetch(github, "/owner/autoloot/"));
            m3->browse(false);
            m3->wait_idle();
            const AddonsStatus s = m3->status();
            REQUIRE(s.catalog.size() == 2);
            CHECK_FALSE(s.catalog[0].manifest);
            CHECK_FALSE(s.catalog[0].problem.empty());
            REQUIRE(s.catalog[1].manifest);
            CHECK(s.catalog[1].manifest->version_text == "1.0.0");
            const auto file = parse_addon_catalog(read_file(catalog_file));
            REQUIRE(file);
            REQUIRE(file->records.size() == 1);
            CHECK(file->records[0].source == "owner/buff");
        }
    }

    SUBCASE("a kept manifest changed on disk is not shown and is fetched as missing") {
        std::string text = read_file(catalog_file);
        const std::size_t at = text.find("A test add-on.");
        REQUIRE(at != std::string::npos);
        text[at] = 'B';
        put_file(catalog_file, text);
        publish_signed(github, "owner/autoloot", "autoloot", "1.4.0");
        m1.reset();
        clock += 3600;
        std::mutex m;
        std::condition_variable cv;
        bool entered = false, release = false;
        AddonFetch fetch = holding_fetch(github, m, cv, entered, release);
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 6, std::move(fetch));
        m2->browse(false);
        {
            std::unique_lock lock(m);
            REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return entered; }));
        }
        AddonsStatus s = m2->status();
        CHECK(s.browsed);
        CHECK_FALSE(s.browsing);
        REQUIRE(s.catalog.size() == 1);
        CHECK(s.catalog[0].addon.name == "buff");
        REQUIRE(s.catalog[0].manifest);
        CHECK(s.catalog[0].manifest->version_text == "1.0.0");
        m2->browse(true); // a second browse while the first job runs starts no second fetch
        {
            std::lock_guard lock(m);
            release = true;
        }
        cv.notify_all();
        m2->wait_idle();
        s = m2->status();
        REQUIRE(s.catalog.size() == 2);
        REQUIRE(s.catalog[0].manifest);
        CHECK(s.catalog[0].manifest->version_text == "1.4.0");
        CHECK(manifest_requests(github) == before + 1);
        const auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == 1'000'000); // the missing one fetched within check_hours keeps the old time
        CHECK(file->records.size() == 2);
    }

    SUBCASE("an add-on taken out of the index is not shown and leaves the file") {
        github.files[kIndexUrl] =
            signed_index("hailstone-addon-index 1\naddon buff owner/buff " + hex_encode(kAddonKey.pub) + "\n");
        m1->refresh_index(true);
        m1->wait_idle();
        m1.reset();
        clock += 3600;
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 6);
        m2->browse(false);
        m2->wait_idle();
        const AddonsStatus s = m2->status();
        REQUIRE(s.catalog.size() == 1);
        CHECK(s.catalog[0].addon.name == "buff");
        CHECK(manifest_requests(github) == before);
        const auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        REQUIRE(file->records.size() == 1);
        CHECK(file->records[0].source == "owner/buff");
        CHECK(file->fetched == 1'000'000);
    }

    SUBCASE("a click fetches fresh and updates the store entry and the file") {
        m1.reset();
        publish_signed(github, "owner/autoloot", "autoloot", "1.4.0");
        clock += 3600;
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 6);
        m2->browse(false);
        m2->wait_idle();
        CHECK(manifest_requests(github) == before);
        REQUIRE(m2->status().catalog.size() == 2);
        CHECK(m2->status().catalog[0].manifest->version_text == "1.3.0");
        m2->inspect("https://github.com/owner/autoloot");
        m2->wait_idle();
        const AddonsStatus s = m2->status();
        REQUIRE(s.offer);
        CHECK(s.offer->manifest.version_text == "1.4.0");
        REQUIRE(s.catalog.size() == 2);
        REQUIRE(s.catalog[0].manifest);
        CHECK(s.catalog[0].manifest->version_text == "1.4.0");
        CHECK(manifest_requests(github) == before + 1);
        auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == 1'000'000);
        bool updated = false;
        for (const auto& r : file->records)
            if (r.source == "owner/autoloot") updated = r.manifest.find("version 1.4.0") != std::string::npos;
        CHECK(updated);
        m2.reset();
        clock += 3600;
        const std::size_t restart_before = manifest_requests(github);
        auto m3 = start_store(dir, github, clock, 6);
        m3->browse(false);
        m3->wait_idle();
        CHECK(manifest_requests(github) == restart_before);
        REQUIRE(m3->status().catalog.size() == 2);
        REQUIRE(m3->status().catalog[0].manifest);
        CHECK(m3->status().catalog[0].manifest->version_text == "1.4.0");
    }

    SUBCASE("a click before the first browse updates the kept file") {
        m1.reset();
        publish_signed(github, "owner/autoloot", "autoloot", "1.4.0");
        clock += 3600;
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 6);
        m2->inspect("https://github.com/owner/autoloot");
        m2->wait_idle();
        REQUIRE(m2->status().offer);
        CHECK(m2->status().offer->manifest.version_text == "1.4.0");
        CHECK(manifest_requests(github) == before + 1);
        auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == 1'000'000);
        bool updated = false;
        for (const auto& r : file->records)
            if (r.source == "owner/autoloot") updated = r.manifest.find("version 1.4.0") != std::string::npos;
        CHECK(updated);
        m2->browse(false);
        m2->wait_idle();
        const AddonsStatus s = m2->status();
        REQUIRE(s.catalog.size() == 2);
        REQUIRE(s.catalog[0].manifest);
        CHECK(s.catalog[0].manifest->version_text == "1.4.0");
        CHECK(manifest_requests(github) == before + 1); // the first browse found every kept manifest usable
    }
}

TEST_CASE("addon_manager: the store fetches at addons.check_hours and only what is missing") {
    test::ScratchDir dir{"addon_index_fetch_age"};
    FakeGitHub github;
    std::int64_t clock = 1'000'000;
    github.files[kIndexUrl] = signed_index(two_addons_index_body());
    publish_signed(github, "owner/autoloot", "autoloot", "1.3.0");
    publish_signed(github, "owner/buff", "buff", "1.0.0");
    auto m1 = start_store(dir, github, clock);
    m1->browse(false);
    m1->wait_idle();
    REQUIRE(manifest_requests(github) == 2);
    const fs::path catalog_file = addons_dir(dir.path()) / "catalog.txt";
    const std::int64_t fetched_at = clock;
    m1.reset();

    SUBCASE("6 h - 1 s fetches nothing, exactly 6 h fetches all") {
        clock = fetched_at + 6 * 3600 - 1;
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 6);
        m2->browse(false);
        m2->wait_idle();
        CHECK(manifest_requests(github) == before);
        auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == fetched_at);
        CHECK(file->records.size() == 2);

        m2.reset();
        clock = fetched_at + 6 * 3600;
        const std::size_t before_old = manifest_requests(github);
        auto m3 = start_store(dir, github, clock, 6);
        m3->browse(false);
        m3->wait_idle();
        CHECK(manifest_requests(github) == before_old + 2);
        file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == clock);
    }

    SUBCASE("check_hours 0 fetches all") {
        clock = fetched_at + 3600;
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 0);
        m2->browse(false);
        m2->wait_idle();
        CHECK(manifest_requests(github) == before + 2);
        const auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == clock);
    }

    SUBCASE("one new add-on in the index fetches only it") {
        github.files[kIndexUrl] = signed_index(
            two_addons_index_body() + "addon third owner/third " + hex_encode(kAddonKey.pub) + "\n");
        publish_signed(github, "owner/third", "third", "1.0.0");
        m1 = start_store(dir, github, clock);
        m1->refresh_index(true);
        m1->wait_idle();
        m1.reset();
        clock = fetched_at + 3600;
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 6);
        m2->browse(false);
        m2->wait_idle();
        CHECK(manifest_requests(github) == before + 1);
        const AddonsStatus s = m2->status();
        REQUIRE(s.catalog.size() == 3);
        REQUIRE(s.catalog[2].manifest);
        CHECK(s.catalog[2].addon.name == "third");
        CHECK(s.catalog[2].manifest->version_text == "1.0.0");
        const auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == fetched_at);
        CHECK(file->records.size() == 3);
    }

    SUBCASE("Refresh fetches all") {
        clock = fetched_at + 3600;
        const std::size_t before = manifest_requests(github);
        auto m2 = start_store(dir, github, clock, 6);
        m2->browse(false);
        m2->wait_idle();
        CHECK(manifest_requests(github) == before);
        m2->browse(true);
        m2->wait_idle();
        CHECK(manifest_requests(github) == before + 2);
        const auto file = parse_addon_catalog(read_file(catalog_file));
        REQUIRE(file);
        CHECK(file->fetched == clock);
    }
}
