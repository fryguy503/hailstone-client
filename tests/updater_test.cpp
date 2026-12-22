// The updater (docs/updater.md): core/version.h's order, core/ed25519.h against RFC 8032, core/update_manifest.h's
// checks, and app/updater.h with app/update_install.h over a fake feed in a scratch folder: check, download,
// install, the start count, the rollback of a cut-off install and of a version that does not start.

#include <doctest/doctest.h>

#include <ctime>
#include <fstream>
#include <map>

#include "app/addon_install.h"
#include "app/update_install.h"
#include "app/updater.h"
#include "core/atomic_file.h"
#include "core/config.h"
#include "core/ed25519.h"
#include "core/path_utf8.h"
#include "core/sha256.h"
#include "core/update_manifest.h"
#include "core/version.h"
#include "core/zip_write.h"
#include "platform/durable_file.h"
#include "platform/executable_path.h"
#include "platform/helper_process.h"
#include "platform/shared_file.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::app;
namespace fs = std::filesystem;

namespace {

int cmp(const char* a, const char* b) { return compare_versions(*parse_version(a), *parse_version(b)); }

struct Keys {
    Ed25519SecretKey secret{};
    Ed25519PublicKey pub{};
    Keys() {
        std::array<std::uint8_t, 32> seed{};
        for (std::size_t i = 0; i < seed.size(); ++i) seed[i] = static_cast<std::uint8_t>(i * 7 + 1);
        ed25519_key_pair(seed, secret, pub);
    }
};

std::string sign(const Keys& k, const std::string& body) {
    return body + "signature " + hex_encode(ed25519_sign(k.secret, body)) + "\n";
}

std::string zip_of(const std::map<std::string, std::string>& files) {
    ZipWriter z;
    std::tm when{};
    when.tm_year = 120;
    when.tm_mday = 1;
    for (const auto& [name, text] : files) REQUIRE(z.add(name, text, when));
    const auto& bytes = z.finish();
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string get(const fs::path& path) { return read_text_file(path).value_or("<missing>"); }

// A feed held in memory: address -> body.
struct Feed {
    std::map<std::string, std::string> files;
    int fetches = 0;
    UpdateFetch fetch() {
        return [this](const std::string& url, const std::function<bool(std::span<const std::byte>)>& sink,
                      const std::function<bool(std::uint64_t, std::uint64_t)>& progress,
                      const std::function<bool()>&) {
            ++fetches;
            platform::HttpGetResult r;
            auto it = files.find(url);
            if (it == files.end()) {
                r.status = 404;
                r.error = "404";
                return r;
            }
            r.status = 200;
            const auto bytes = std::as_bytes(std::span(it->second.data(), it->second.size()));
            if (!sink(bytes) || (progress && !progress(bytes.size(), bytes.size()))) {
                r.error = "cancelled";
                return r;
            }
            r.ok = true;
            return r;
        };
    }
};

constexpr const char* kFeed = "https://example.invalid/latest/download/hailstone-update.txt";
constexpr const char* kBase = "https://example.invalid/latest/download/";

std::string package_line(const std::string& component, const std::string& file, const std::string& zip,
                         const std::string& needs = "") {
    return "package test-x64 " + component + " " + std::to_string(zip.size()) + " " + to_hex(sha256(zip)) + " " +
           file + (needs.empty() ? "" : " " + needs) + "\n";
}

UpdaterEnv env_for(const fs::path& dir, Feed& feed, const Keys& k, const std::string& running = "0.1.0-alpha") {
    UpdaterEnv env;
    env.install_dir = dir;
    env.feed = kFeed;
    env.version = running;
    env.platform = "test-x64";
    env.key = k.pub;
    env.fetch = feed.fetch();
    env.auto_download = true; // update.download switched on: most cases test the download itself
    return env;
}

} // namespace

TEST_CASE("versions: SemVer precedence") {
    CHECK(cmp("0.1.0-alpha", "0.1.0") < 0);
    CHECK(cmp("0.1.0", "0.1.0-alpha") > 0);
    CHECK(cmp("0.1.0-alpha", "0.1.0-beta") < 0);
    CHECK(cmp("1.0.0-alpha.2", "1.0.0-alpha.10") < 0);
    CHECK(cmp("1.0.0-alpha.1", "1.0.0-alpha.beta") < 0);
    CHECK(cmp("1.0.0-alpha", "1.0.0-alpha.1") < 0);
    CHECK(cmp("0.2.0-alpha", "0.1.9") > 0);
    CHECK(cmp("v0.1.0-alpha", "0.1.0-alpha") == 0);
    CHECK(cmp("0.1.0+abc", "0.1.0") == 0);
    CHECK(cmp("0.1.0-rc.1+build.007.x-y", "0.1.0-rc.1") == 0);
    CHECK(cmp("0.10.0", "0.9.0") > 0);
    // A nightly (HAILSTONE_NIGHTLY_LABEL, tools/nightly.sh) is past its own version's beta, so that beta is never
    // offered to it, and before the next release, which is; a later night is past an earlier one.
    CHECK(cmp("0.7.3-nightly.20261126", "0.7.3-beta") > 0);
    CHECK(cmp("0.7.3-nightly.20261126", "0.7.4-beta") < 0);
    CHECK(cmp("0.7.3-nightly.20261126", "0.7.3-nightly.20261127") < 0);
    CHECK(parse_version("0.1.0-alpha")->to_string() == "0.1.0-alpha");
    for (const char* bad : {"", "1", "1.2", "1.2.3.4", "01.2.3", "1.2.3-", "1.2.3-a..b", "1.2.3-01", "a.b.c",
                            "1.2.3-é", "1.2.3+", "99999999999.0.0", "1.2.3+a..b", "1.2.3+a.", "1.2.3+.a",
                            "1.2.3+a\x1b[2J", "1.2.3+a b", "1.2.3+\xc3\xa9", "1.2.3+a+b", "1.2.3+a\n"})
        CHECK_MESSAGE(!parse_version(bad), bad);
}

TEST_CASE("ed25519: RFC 8032 test 1 and a changed message") {
    auto pub = hex_decode<32>("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    auto sig = hex_decode<64>("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e3970"
                              "1cf9b46bd25bf5f0595bbe24655141438e7a100b");
    REQUIRE(pub);
    REQUIRE(sig);
    CHECK(ed25519_verify(*sig, *pub, std::string_view()));
    CHECK(!ed25519_verify(*sig, *pub, std::string_view("x")));

    auto seed = hex_decode<32>("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    Ed25519SecretKey secret{};
    Ed25519PublicKey made{};
    ed25519_key_pair(*seed, secret, made);
    CHECK(made == *pub);
    CHECK(ed25519_sign(secret, "") == *sig);
    CHECK(!hex_decode<32>("zz"));
}

TEST_CASE("update manifest: signature, records and refusals") {
    Keys k;
    const std::string body = "hailstone-update 1\nversion 0.2.0-alpha\nnotes https://example.invalid/r\n"
                             "# a comment\nfuture-record whatever\n" +
                             package_line("core", "core.zip", "abc") +
                             package_line("plugin-nms", "nms.zip", "de", "plugins/nms");
    std::string error;
    auto m = parse_update_manifest(sign(k, body), k.pub, &error);
    REQUIRE_MESSAGE(m, error);
    CHECK(m->version_text == "0.2.0-alpha");
    CHECK(m->notes == "https://example.invalid/r");
    REQUIRE(m->packages.size() == 2);
    CHECK_FALSE(m->bastion_setup);
    CHECK(m->packages[1].needs == "plugins/nms");
    CHECK(packages_for(*m, "test-x64").size() == 2);
    CHECK(packages_for(*m, "other").empty());

    // One byte changed, a different key, no signature, lines after it.
    std::string changed = sign(k, body);
    changed[30] = '9';
    CHECK(!parse_update_manifest(changed, k.pub));
    Keys other;
    other.pub[0] ^= 1;
    CHECK(!parse_update_manifest(sign(k, body), other.pub));
    CHECK(!parse_update_manifest(body, k.pub, &error));
    CHECK(error.find("not signed") != std::string::npos);
    CHECK(!parse_update_manifest(sign(k, body) + "version 9.9.9\n", k.pub));
    // What follows the signature line (hailstone_sign refuses to sign a manifest with text there, not to drop it).
    CHECK(update_manifest_after_signature(body).empty());
    CHECK(update_manifest_after_signature(sign(k, body)).empty());
    CHECK(update_manifest_after_signature(sign(k, body) + "\n\n") == "\n\n");
    CHECK(update_manifest_after_signature(sign(k, body) + "package x\n") == "package x\n");
    CHECK(update_manifest_after_signature("a\nsignature 00").empty()); // the last line, no newline
    CHECK(update_manifest_after_signature("a\nsignature 00\r\nb") == "b");

    auto refused = [&](const std::string& b) { return !parse_update_manifest(sign(k, b), k.pub); };
    CHECK(refused("hailstone-update 2\nversion 1.0.0\n"));
    CHECK(refused("version 1.0.0\n"));
    CHECK(refused("hailstone-update 1\n"));
    CHECK(refused("hailstone-update 1\nversion one\n"));
    CHECK(refused("hailstone-update 1\nversion 1.0.0\nnotes javascript:x\n"));
    CHECK(refused("hailstone-update 1\nversion 1.0.0\n" + package_line("core", "../core.zip", "a")));
    CHECK(refused("hailstone-update 1\nversion 1.0.0\n" + package_line("core", "a/b.zip", "a")));
    CHECK(refused("hailstone-update 1\nversion 1.0.0\n" + package_line("core", "c.zip", "a", "../up")));
    CHECK(refused("hailstone-update 1\nversion 1.0.0\n" + package_line("core", "c.zip", "a") +
                  package_line("core", "d.zip", "b")));
    CHECK(refused("hailstone-update 1\nversion 1.0.0\npackage test-x64 core 0 " + to_hex(sha256("")) + " c.zip\n"));
}

TEST_CASE("update manifest: the signed Bastion Setup is bounded and version-specific") {
    const Keys keys;
    const std::string header = "hailstone-update 1\nversion 0.7.4-bastion.8\n";
    const std::string digest = to_hex(sha256("installer"));
    const std::string file = "Hailstone-0.7.4-bastion.8-012abcde-Windows-x64-Setup.exe";
    const std::string record = "bastion-setup 9 " + digest + " " + file + "\n";
    const auto parsed = parse_update_manifest(sign(keys, header + record), keys.pub);
    REQUIRE(parsed);
    REQUIRE(parsed->bastion_setup);
    CHECK(parsed->bastion_setup->size == 9);
    CHECK(parsed->bastion_setup->sha256 == sha256("installer"));
    CHECK(parsed->bastion_setup->file == file);
    for (const auto& size : {"0", "+9", "9b", "1073741825", "99999999999999999999999999"})
        CHECK_FALSE(parse_update_manifest(sign(keys, header + "bastion-setup " + size + " " + digest + " " + file + "\n"), keys.pub));
    for (const auto& bad : {"../Hailstone-0.7.4-bastion.8-012abcde-Windows-x64-Setup.exe",
                           "Hailstone-0.7.4-bastion.7-012abcde-Windows-x64-Setup.exe",
                           "Hailstone-0.7.4-bastion.8-012abcDE-Windows-x64-Setup.exe",
                           "Hailstone-0.7.4-bastion.8-012abc-Windows-x64-Setup.exe",
                           "Hailstone-0.7.4-bastion.8-012abcde-Windows-x64-Setup.exe extra"})
        CHECK_FALSE(parse_update_manifest(sign(keys, header + "bastion-setup 9 " + digest + " " + bad + "\n"), keys.pub));
    CHECK_FALSE(parse_update_manifest(sign(keys, header + "bastion-setup 9 " + std::string(64, 'A') + " " + file + "\n"), keys.pub));
    CHECK_FALSE(parse_update_manifest(sign(keys, header + record + record), keys.pub));
    auto tampered = sign(keys, header + record);
    tampered[header.size() + std::string_view("bastion-setup ").size()] = '8';
    CHECK_FALSE(parse_update_manifest(tampered, keys.pub));
}

TEST_CASE("managed update: Setup staging publishes only the verified installer") {
    const Keys keys;
    const test::ScratchDir scratch("signed_setup");
    const auto& folder = scratch.path();
    Feed feed;
    const std::string github_feed(kBastionGitHubFeed);
    const std::string version = "0.7.4-bastion.8";
    const std::string installer = "a fake installer";
    const std::string file = "Hailstone-0.7.4-bastion.8-012abcde-Windows-x64-Setup.exe";
    const std::string url = "https://github.com/fryguy503/hailstone-client/releases/download/bastion-v0.7.4-bastion.8/" + file;
    const auto runtime = sha256("hailstone executable");
    feed.files[github_feed] = sign(keys, "hailstone-update 1\nversion 0.7.4-bastion.8\nbastion-channel stable\n"
                                  "bastion-runtime-sha256 " + to_hex(runtime) + "\nbastion-setup " +
                                  std::to_string(installer.size()) + " " + to_hex(sha256(installer)) + " " + file + "\n" +
                                  package_line("core", "core.zip", "fake runtime package"));
    auto env = env_for(folder, feed, keys, "0.0.0");
    env.feed = github_feed;
    env.channel = "stable";
    env.auto_download = false;
    Updater updater(std::move(env));
    updater.check();
    updater.wait();
    const auto status = updater.status();
    REQUIRE(status.state == UpdateState::Available);
    REQUIRE(status.runtime_sha256 == runtime);
    REQUIRE(status.bastion_setup);
    REQUIRE(fs::is_empty(folder));
    const auto target = folder / "Hailstone-Setup.exe";

    for (const auto& body : {"bad", "a fake 1nstaller", "a fake installer plus bytes"}) {
        feed.files[url] = body;
        CHECK_FALSE(download_bastion_setup(folder, github_feed, version, *status.bastion_setup, feed.fetch(), {}).empty());
        CHECK(fs::is_empty(folder));
    }
    feed.files.erase(url);
    CHECK(download_bastion_setup(folder, github_feed, version, *status.bastion_setup, feed.fetch(), {}) ==
          "Hailstone Setup is missing from the GitHub release.");
    CHECK(fs::is_empty(folder));
    feed.files[url] = installer;
    CHECK(download_bastion_setup(folder, github_feed, version, *status.bastion_setup, feed.fetch(), {}).empty());
    CHECK(get(target) == installer);
    CHECK_FALSE(fs::exists(folder / ".setup-download"));
    CHECK_FALSE(download_bastion_setup(folder, github_feed, version, *status.bastion_setup, feed.fetch(), {}).empty());
    CHECK(get(target) == installer);
}

TEST_CASE("managed update: GitHub uses the signed release tag and keeps prior Production history") {
    test::ScratchDir dir("github_production_update");
    const auto install = dir.path() / "client";
    const auto data = dir.path() / "profile";
    const std::string previous = "https://patcher.bastiongame.com/hailstone/stable/hailstone-update.txt";
    const std::string preview = "https://patcher.bastiongame.com/hailstone/preview/hailstone-update.txt";
    const std::string github(kBastionGitHubFeed);
    const std::string version = "0.7.4-bastion.8";
    const std::string file = "hailstone-0.7.4-bastion.8-windows-x64.zip";
    const std::string tagged = "https://github.com/fryguy503/hailstone-client/releases/download/bastion-v0.7.4-bastion.8/" + file;
    CHECK(managed_update_channel(github) == "stable");
    CHECK(managed_update_channel(previous) == "stable");
    CHECK(managed_update_channel(preview) == "preview");
    CHECK(managed_update_channel(github + "?ref=other").empty());
    CHECK(managed_update_channel("https://raw.githubusercontent.com/another/hailstone-client/bastion-production-feed/hailstone-update.txt").empty());
    CHECK(update_asset_url(previous, version, file) == "https://patcher.bastiongame.com/hailstone/stable/" + file);
    CHECK(update_asset_url(preview, version, file) == "https://patcher.bastiongame.com/hailstone/preview/" + file);
    CHECK(update_asset_url(github, version, file) == tagged);
    CHECK(update_asset_url(github, "v0.7.4-bastion.8", file).empty());
    CHECK(update_asset_url(github, "0.7.4-bastion.8+meta", file).empty());
    CHECK(update_asset_url(github, "0.7.4-bastion.0", file).empty());
    CHECK(update_asset_url(github, version, "../" + file).empty());
    CHECK(update_asset_url(github, version, "core.zip?ref=other").empty());

    const Keys keys;
    Feed feed;
    const auto zip = zip_of({{"hailstone.exe", "promoted"}});
    const std::string digest = "bastion-runtime-sha256 " + to_hex(sha256("promoted")) + "\n";
    auto manifest = [&](const std::string& release) {
        return sign(keys, "hailstone-update 1\nversion " + release + "\nbastion-channel stable\n" +
                          digest + package_line("core", file, zip));
    };
    auto start = [&] {
        auto env = env_for(install, feed, keys);
        env.data_dir = data;
        env.feed = github;
        env.channel = "stable";
        Updater updater(std::move(env));
        updater.check();
        updater.wait();
        return updater.status();
    };
    feed.files[tagged] = zip;
    feed.files[github] = manifest("0.7.4");
    CHECK(start().state == UpdateState::Failed);
    REQUIRE(remember_seen_release(data, previous, "0.7.4-bastion.7"));
    REQUIRE(remember_seen_release(data, preview, "99.0.0-bastion.1"));
    feed.files[github] = manifest("0.7.4-bastion.6");
    CHECK(start().state == UpdateState::FeedBehind);
    feed.files[github] = manifest(version);
    CHECK(start().state == UpdateState::Ready);
    CHECK(newest_seen_release(data, previous) == version);
    CHECK(newest_seen_release(data, github) == version);
    CHECK(newest_seen_release(data, preview) == "99.0.0-bastion.1");
    CHECK(get(install / "update" / "download" / file) == zip);
}

TEST_CASE("managed update: GitHub package redirects may only reach the Release asset CDN") {
    CHECK(bastion_github_asset_redirect_allowed("https://release-assets.githubusercontent.com/github-production-release-asset/asset?sig=token"));
    CHECK(bastion_github_asset_redirect_allowed("https://objects.githubusercontent.com/github-production-release-asset/asset"));
    for (const char* url : {"https://release-assets.githubusercontent.com/",
                            "https://release-assets.githubusercontent.com/?empty=1",
                            "https://release-assets.githubusercontent.com.evil.invalid/asset",
                            "https://release-assets.githubusercontent.com@evil.invalid/asset",
                            "https://release-assets.githubusercontent.com:443/asset",
                            "http://release-assets.githubusercontent.com/asset",
                            "https://release-assets.githubusercontent.com/asset#fragment",
                            "https://release-assets.githubusercontent.com/space here",
                            "https://release-assets.githubusercontent.com/\\broken",
                            "https://github.com/fryguy503/hailstone-client/releases/latest/download/file.zip",
                            "https://raw.githubusercontent.com/fryguy503/hailstone-client/main/file.zip",
                            "https://127.0.0.1/asset"})
        CHECK_FALSE_MESSAGE(bastion_github_asset_redirect_allowed(url), url);
}

TEST_CASE("update install: the player's files are never an update's") {
    for (const char* p : {"hailstone.ini", "HAILSTONE.INI", "servers/a/server.ini", "logs/hailstone.log",
                          "update/state.txt", "ui/settings/modern.txt", "ui/loadingbackgrounds/a.png", "maps/x.txt",
                          "scripts/a.lua", "textures/default/a.dds", "web/a/b", "notes.txt", "Servers/x",
                          "tools/texstudio/texstudio", "Tools/x/data.txt", "ui-data/modern/lib/style.lua",
                          "UI-DATA/addon.bundle.skin/lib/compiled/window.lua", "ui-data/", "ui-data", "UI-DATA",
                          "ui-addons/skin/ui/dark/ui.ini", "UI-ADDONS/skin/ui/dark/window.lua", "ui-addons",
                          "upscalers/example/example.so", "Upscalers/x/notice.txt"})
        CHECK_MESSAGE(is_player_path(p), p);
    for (const char* p : {"hailstone", "hailstone.exe", "shaders/a.spv", "ui/modern/login.lua", "browser/libcef.so",
                          "plugins/nms/nms.so", "icons/hailstone.png", "servers.txt", "ui-data-copy/file.lua",
                          "ui-database/file.lua", "ui-data.lua", "ui-addons.lua", "upscalers.txt"})
        CHECK_MESSAGE(!is_player_path(p), p);
}

TEST_CASE("managed update: checking verifies the signed promotion channel without writing runtime state") {
    test::ScratchDir dir("managed_update_check");
    const auto inst = dir.path() / "client";
    const auto data = dir.path() / "profile";
    const Keys key;
    Feed feed;
    const auto zip = zip_of({{"hailstone.exe", "promoted"}});
    const std::string package = package_line("core", "p.zip", zip);
    const std::string digest = "bastion-runtime-sha256 " + to_hex(sha256("promoted")) + "\n";
    auto check = [&] {
        auto env = env_for(inst, feed, key);
        env.data_dir = data;
        env.channel = "stable";
        env.remember_feed = false;
        env.reuse_staged = false;
        env.auto_download = false;
        Updater updater(std::move(env));
        updater.check();
        updater.wait();
        return updater.status();
    };
    const std::string body = "hailstone-update 1\nversion 0.2.0\n";
    feed.files[kFeed] = sign(key, body + package);
    CHECK(check().state == UpdateState::Failed);
    feed.files[kFeed] = sign(key, body + "bastion-channel preview\n" + digest + package);
    CHECK(check().state == UpdateState::Failed);
    feed.files[kFeed] = sign(key, body + "bastion-channel preview\nbastion-channel stable\n" + package);
    CHECK(check().state == UpdateState::Failed);
    feed.files[kFeed] = sign(key, body + "bastion-channel stable\n" + package);
    CHECK(check().state == UpdateState::Failed);
    feed.files[kFeed] = sign(key, body + "bastion-channel stable\n" + digest + digest + package);
    CHECK(check().state == UpdateState::Failed);
    feed.files[kFeed] = sign(key, body + "bastion-channel stable\n" + digest + package);
    CHECK(check().state == UpdateState::Available);
    CHECK(check().runtime_sha256 == sha256("promoted"));
    CHECK_FALSE(fs::exists(inst));
    CHECK_FALSE(fs::exists(data));
}

TEST_CASE("managed update: a stale launcher receipt keeps native rollback until the client starts") {
    test::ScratchDir dir("managed_update_launch");
    const auto inst = dir.path();
    put(inst / "hailstone.exe", "old");
    put(inst / "cfg/character.cfg", "player commands");
    const auto zip = zip_of({{"hailstone.exe", "new"}});
    put(inst / "update/download/p.zip", zip);
    UpdatePackage package;
    package.component = "core";
    package.file = "p.zip";
    package.size = zip.size();
    package.sha256 = sha256(zip);
    const VerifiedUpdate invalid{"0.2.0", {package}, sha256("wrong runtime")};
    CHECK_FALSE(install_staged_update(inst, "0.1.0", {}, &invalid).ok);
    CHECK(get(inst / "hailstone.exe") == "old");
    CHECK_FALSE(runtime_file_matches(inst / "hailstone.exe", sha256("new")));
    const VerifiedUpdate verified{"0.2.0", {package}, sha256("new")};
    REQUIRE(stage_update(inst, "0.9.0", {}, nullptr)); // a different local staged record cannot select the package
    REQUIRE(install_staged_update(inst, "0.1.0", {}, &verified).ok);
    CHECK(runtime_file_matches(inst / "hailstone.exe", sha256("new")));
    CHECK(read_installed_update(inst).version == "0.2.0");
    CHECK(install_staged_update(inst, "0.1.0", {}, &verified).busy);
    CHECK(prepare_managed_launch(inst, "0.1.0").version == "0.2.0");
    CHECK(prepare_managed_launch(inst, "0.1.0").pending);
    CHECK(prepare_managed_launch(inst, "0.1.0").version == "0.2.0");
    CHECK(prepare_managed_launch(inst, "0.1.0").version == "0.2.0"); // no real start yet
    CHECK(record_managed_start(inst, "0.2.0").running_claim);
    CHECK(record_managed_start(inst, "0.2.0").running_claim);
    CHECK(get(inst / "update/previous/hailstone.exe") == "old");
    {
        auto active = claim_running(inst);
        REQUIRE(active);
        const auto second_window = prepare_managed_launch(inst, "0.1.0");
        CHECK_FALSE(second_window.busy);
        CHECK_FALSE(second_window.rolled_back);
        CHECK(second_window.version == "0.2.0");
    }
    const auto prepared = prepare_managed_launch(inst, "0.1.0");
    CHECK(prepared.rolled_back);
    CHECK_FALSE(prepared.pending);
    CHECK(prepared.version == "0.1.0");
    CHECK(get(inst / "hailstone.exe") == "old");
    CHECK(get(inst / "cfg/character.cfg") == "player commands");
    CHECK(is_player_path("cfg/character.cfg"));
}

TEST_CASE("update install: every add-on kind's folder but a plugin's is the player's") {
    // A plugin folder an add-on installed into is left out by addon_owns_folder; every other kind of add-on has a
    // folder of its own that no update writes or removes, whatever its name (upscalers/example/ included).
    test::ScratchDir dir("updater_addon_kinds");
    for (AddonKind kind : {AddonKind::Script, AddonKind::Tool, AddonKind::Upscaler, AddonKind::Ui}) {
        const std::string file =
            addon_folder(dir.path(), kind, "example").lexically_relative(dir.path()).generic_string() + "/a.txt";
        CHECK_MESSAGE(is_player_path(file), file);
    }
    CHECK_FALSE(is_player_path(
        addon_folder(dir.path(), AddonKind::Plugin, "example").lexically_relative(dir.path()).generic_string() +
        "/a.txt"));
}

TEST_CASE("updater: check, download, install, start and the next update") {
    test::ScratchDir dir("updater");
    const fs::path inst = dir.path() / "hailstone";
    put(inst / "hailstone", "old binary");
    put(inst / "shaders/a.spv", "old a");
    put(inst / "hailstone.ini", "player settings");
    put(inst / "plugins/nms/nms.so", "old nms");
    Keys k;
    Feed feed;
    const std::string core = zip_of({{"hailstone", "new binary"}, {"shaders/a.spv", "new a"}, {"shaders/b.spv", "b"}});
    const std::string nms = zip_of({{"plugins/nms/nms.so", "new nms"}});
    const std::string extra = zip_of({{"plugins/extra/extra.so", "extra"}});
    feed.files[kBase + std::string("core.zip")] = core;
    feed.files[kBase + std::string("nms.zip")] = nms;
    feed.files[kBase + std::string("extra.zip")] = extra;
    feed.files[kFeed] = sign(k, "hailstone-update 1\nversion 0.2.0-alpha\nnotes https://example.invalid/r\n" +
                                     package_line("core", "core.zip", core) +
                                     package_line("plugin-nms", "nms.zip", nms, "plugins/nms") +
                                     package_line("plugin-extra", "extra.zip", extra, "plugins/extra"));
    {
        Updater u(env_for(inst, feed, k));
        u.check();
        u.wait();
        const auto s = u.status();
        REQUIRE_MESSAGE(s.state == UpdateState::Ready, s.error);
        CHECK(s.version == "0.2.0-alpha");
        CHECK(s.notes == "https://example.invalid/r");
        CHECK(feed.fetches == 3); // the manifest, core and nms; not extra (no plugins/extra/)
    }
    // Nothing in the folder changed yet.
    CHECK(get(inst / "hailstone") == "old binary");
    CHECK(staged_update_version(inst) == "0.2.0-alpha");
    CHECK(staged_update_ok(inst));

    // A second check finds it staged and fetches only the manifest.
    feed.fetches = 0;
    {
        Updater u(env_for(inst, feed, k));
        u.check();
        u.wait();
        CHECK(u.status().state == UpdateState::Ready);
        CHECK(feed.fetches == 1);
    }

    auto r = install_staged_update(inst, "0.1.0-alpha");
    REQUIRE_MESSAGE(r.ok, r.error);
    CHECK(get(inst / "hailstone") == "new binary");
    CHECK(get(inst / "shaders/a.spv") == "new a");
    CHECK(get(inst / "shaders/b.spv") == "b");
    CHECK(get(inst / "plugins/nms/nms.so") == "new nms");
    CHECK(get(inst / "hailstone.ini") == "player settings");
    CHECK(get(inst / "update/previous/hailstone") == "old binary");
    CHECK(!fs::exists(inst / "update/download"));
    CHECK(staged_update_version(inst).empty());

    // The new version starts and reaches the login screen: previous/ goes.
    CHECK(update_at_start(inst, "0.2.0-alpha").message.empty());
    update_started_fine(inst, "0.2.0-alpha");
    CHECK(!fs::exists(inst / "update/previous"));
    CHECK(!fs::exists(inst / "update/state.txt"));

    // The next release drops shaders/b.spv and keeps nms as it was: b goes, nms is not downloaded again.
    const std::string core3 = zip_of({{"hailstone", "binary 3"}, {"shaders/a.spv", "a 3"}});
    feed.files[kBase + std::string("core3.zip")] = core3;
    feed.files[kFeed] = sign(k, "hailstone-update 1\nversion 0.3.0-alpha\n" + package_line("core", "core3.zip", core3) +
                                     package_line("plugin-nms", "nms.zip", nms, "plugins/nms"));
    feed.fetches = 0;
    {
        Updater u(env_for(inst, feed, k, "0.2.0-alpha"));
        u.check();
        u.wait();
        REQUIRE(u.status().state == UpdateState::Ready);
        CHECK(feed.fetches == 2);
    }
    REQUIRE(install_staged_update(inst, "0.2.0-alpha").ok);
    CHECK(get(inst / "hailstone") == "binary 3");
    CHECK(!fs::exists(inst / "shaders/b.spv"));
    CHECK(get(inst / "update/previous/shaders/b.spv") == "b");
    CHECK(get(inst / "plugins/nms/nms.so") == "new nms");
}

TEST_CASE("updater: nothing is downloaded or installed unless the player asks") {
    const UpdateSettings defaults = update_settings(Config{});
    CHECK(defaults.check);
    CHECK_FALSE(defaults.download);
    CHECK_FALSE(update_installs_at_quit(defaults, false)); // a package an earlier run left: Restart now only
    CHECK(update_installs_at_quit(defaults, true));         // Download pressed in this run
    UpdateSettings on = defaults;
    on.download = true;
    CHECK(update_installs_at_quit(on, false));
    UpdateSettings never = defaults;
    never.install_on_quit = false;
    CHECK_FALSE(update_installs_at_quit(never, true));

    test::ScratchDir dir("updater_ask");
    const fs::path inst = dir.path();
    Keys k;
    Feed feed;
    const std::string core = zip_of({{"hailstone", "x"}});
    feed.files[kBase + std::string("core.zip")] = core;
    feed.files[kFeed] = sign(k, "hailstone-update 1\nversion 0.2.0\n" + package_line("core", "core.zip", core));
    auto env = env_for(inst, feed, k, "0.1.0");
    env.auto_download = defaults.download;
    Updater u(env);
    u.check();
    u.wait();
    CHECK(u.status().state == UpdateState::Available);
    CHECK(feed.fetches == 1); // the manifest only
    CHECK(!fs::exists(inst / "update/download/core.zip"));
    u.download();
    u.wait();
    CHECK(u.status().state == UpdateState::Ready);
    CHECK(feed.fetches == 2);
}

TEST_CASE("updater: up to date, older, skipped, refused and missing") {
    test::ScratchDir dir("updater_none");
    const fs::path inst = dir.path();
    Keys k;
    Feed feed;
    auto status_for = [&](const std::string& running, const std::string& skip = "") {
        auto env = env_for(inst, feed, k, running);
        env.skip = skip;
        Updater u(env);
        u.check();
        u.wait();
        return u.status();
    };
    CHECK(status_for("0.1.0").state == UpdateState::Failed); // no manifest yet (404)
    const std::string core = zip_of({{"hailstone", "x"}});
    feed.files[kBase + std::string("core.zip")] = core;
    feed.files[kFeed] = sign(k, "hailstone-update 1\nversion 0.2.0\n" + package_line("core", "core.zip", core));
    CHECK(status_for("0.2.0").state == UpdateState::UpToDate);
    CHECK(status_for("0.3.0-alpha").state == UpdateState::UpToDate);
    auto skipped = status_for("0.1.0", "0.2.0");
    CHECK(skipped.state == UpdateState::Available);
    CHECK(skipped.skipped);
    CHECK(!fs::exists(inst / "update/download/core.zip"));
    {
        // Skip pressed while Available shows, before the automatic download starts: nothing is downloaded.
        auto env = env_for(inst, feed, k, "0.1.0");
        Updater* self = nullptr;
        env.on_available = [&] { self->skip(); };
        Updater u(env);
        self = &u;
        feed.fetches = 0;
        u.check();
        u.wait();
        CHECK(u.status().state == UpdateState::Available);
        CHECK(u.status().skipped);
        CHECK(feed.fetches == 1); // the manifest only
        CHECK(!fs::exists(inst / "update/download/core.zip"));
    }

    // A package that does not match its manifest is not kept. One larger than the manifest says is stopped as its
    // bytes come (the sink, not the progress callback): nothing of it is written.
    feed.files[kBase + std::string("core.zip")] = core + "x";
    auto bad = status_for("0.1.0");
    CHECK(bad.state == UpdateState::Failed);
    CHECK(bad.error.find("larger than the manifest says") != std::string::npos);
    CHECK(!fs::exists(inst / "update/ready.txt"));
    CHECK(!fs::exists(inst / "update/download/core.zip.part"));
    // One of the right size whose bytes differ.
    feed.files[kBase + std::string("core.zip")] = std::string(core.size(), 'x');
    auto changed = status_for("0.1.0");
    CHECK(changed.state == UpdateState::Failed);
    CHECK(changed.error.find("did not match") != std::string::npos);

    // No package for this platform: only the notes.
    feed.files[kFeed] = sign(k, "hailstone-update 1\nversion 0.2.0\nnotes https://example.invalid/r\n");
    auto manual = status_for("0.1.0");
    CHECK(manual.state == UpdateState::Available);
    CHECK(!manual.has_package);

    // Signed by another key.
    Keys other;
    other.secret[0] ^= 1;
    other.pub[0] ^= 1;
    feed.files[kFeed] = sign(k, "hailstone-update 1\nversion 0.2.0\n");
    auto env = env_for(inst, feed, other, "0.1.0");
    Updater u(env);
    u.check();
    u.wait();
    CHECK(u.status().state == UpdateState::Failed);
}

// A feed that goes back (an older release's signed manifest served again, docs/updater.md "A feed that went back"):
// the newest release seen is kept in the data folder, and an older manifest is reported rather than taken for "up to
// date". A fresh folder, another feed address and a release the player went back to by hand are not affected.
TEST_CASE("updater: a feed that went back is not called up to date") {
    test::ScratchDir dir("updater_behind");
    const fs::path inst = dir.path() / "inst";
    const fs::path data = dir.path() / "data";
    Keys k;
    Feed feed;
    const std::string core = zip_of({{"hailstone", "x"}});
    feed.files[kBase + std::string("core.zip")] = core;
    auto serve = [&](const std::string& version) {
        feed.files[kFeed] = sign(k, "hailstone-update 1\nversion " + version + "\n" + package_line("core", "core.zip", core));
    };
    auto status_for = [&](const std::string& running, const fs::path& data_dir) {
        auto env = env_for(inst, feed, k, running);
        env.data_dir = data_dir;
        env.auto_download = false;
        Updater u(env);
        u.check();
        u.wait();
        return u.status();
    };

    // A fresh folder has seen nothing: the first manifest is taken and kept.
    CHECK(newest_seen_release(data, kFeed).empty());
    serve("0.3.0");
    CHECK(status_for("0.3.0", data).state == UpdateState::UpToDate);
    CHECK(newest_seen_release(data, kFeed) == "0.3.0");
    CHECK(get(data / "update/feed-seen.txt") == std::string("0.3.0 ") + kFeed + "\n");

    // The feed goes back to 0.2.0: not up to date, nothing offered or downloaded, and the newest seen stays.
    serve("0.2.0");
    const UpdateStatus behind = status_for("0.3.0", data);
    CHECK(behind.state == UpdateState::FeedBehind);
    CHECK(behind.version == "0.2.0");
    CHECK(behind.seen == "0.3.0");
    CHECK(newest_seen_release(data, kFeed) == "0.3.0");
    // ... also for a build older than both (one the player went back to by hand): 0.2.0 is not offered from it
    CHECK(status_for("0.1.0", data).state == UpdateState::FeedBehind);
    CHECK(!fs::exists(inst / "update/download/core.zip"));

    // The feed comes forward again: the player who went back to 0.1.0 by hand is offered the newest, as before.
    serve("0.3.0");
    const UpdateStatus again = status_for("0.1.0", data);
    CHECK(again.state == UpdateState::Available);
    CHECK(again.version == "0.3.0");
    serve("0.4.0");
    CHECK(status_for("0.4.0", data).state == UpdateState::UpToDate);
    CHECK(newest_seen_release(data, kFeed) == "0.4.0");

    // Another folder (a portable copy made before, or a fresh install) has its own: 0.2.0 is only up to date there.
    serve("0.2.0");
    CHECK(status_for("0.2.0", dir.path() / "fresh").state == UpdateState::UpToDate);
    // No data folder given (a test drive): nothing is kept or compared.
    CHECK(status_for("0.2.0", fs::path()).state == UpdateState::UpToDate);

    // Each feed address keeps its own (update.feed pointed at a test feed does not taint the release feed).
    const std::string test_feed = "https://example.invalid/test/hailstone-update.txt";
    CHECK(remember_seen_release(data, test_feed, "9.0.0"));
    CHECK(newest_seen_release(data, test_feed) == "9.0.0");
    CHECK(newest_seen_release(data, kFeed) == "0.4.0");
    // An older version never replaces a newer one; a newer one does.
    CHECK(remember_seen_release(data, kFeed, "0.3.5"));
    CHECK(newest_seen_release(data, kFeed) == "0.4.0");
    CHECK(remember_seen_release(data, kFeed, "0.5.0-alpha"));
    CHECK(newest_seen_release(data, kFeed) == "0.5.0-alpha");
    CHECK_FALSE(remember_seen_release(data, kFeed, "not a version"));
    CHECK_FALSE(remember_seen_release(data, "https://example.invalid/a b", "1.0.0"));
    CHECK_FALSE(remember_seen_release(fs::path(), kFeed, "1.0.0"));

    // A damaged file counts as nothing seen for the lines it spoils; deleting it starts afresh.
    put(data / "update/feed-seen.txt", std::string("garbage\nx.y.z ") + kFeed + "\n1.0.0 " + test_feed + "\n");
    CHECK(newest_seen_release(data, kFeed).empty());
    CHECK(newest_seen_release(data, test_feed) == "1.0.0");
    fs::remove(data / "update/feed-seen.txt");
    CHECK(newest_seen_release(data, test_feed).empty());
}

TEST_CASE("update install: refusals leave the folder as it was") {
    test::ScratchDir dir("updater_refuse");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    put(inst / "hailstone.ini", "mine");
    auto stage = [&](const std::string& component, const std::string& zip) {
        put(inst / "update/download/p.zip", zip);
        UpdatePackage p;
        p.component = component;
        p.file = "p.zip";
        p.size = zip.size();
        p.sha256 = sha256(zip);
        REQUIRE(stage_update(inst, "9.0.0", {p}, nullptr));
    };
    stage("core", zip_of({{"hailstone", "new"}, {"hailstone.ini", "theirs"}}));
    CHECK(!install_staged_update(inst, "1.0.0").ok);
    CHECK(get(inst / "hailstone") == "old");
    CHECK(get(inst / "hailstone.ini") == "mine");

    stage("plugin-nms", zip_of({{"plugins/nms/a.so", "a"}, {"hailstone", "new"}}));
    CHECK(!install_staged_update(inst, "1.0.0").ok);
    CHECK(get(inst / "hailstone") == "old");

    // A package changed after its download.
    stage("core", zip_of({{"hailstone", "new"}}));
    put(inst / "update/download/p.zip", "tampered");
    CHECK(!install_staged_update(inst, "1.0.0").ok);
    CHECK(get(inst / "hailstone") == "old");
    CHECK(!fs::exists(inst / "update/state.txt"));
}

// installed.txt is saved before any file moves; when it cannot be, nothing moves (a roll-back would otherwise take
// it there was none and delete it).
TEST_CASE("update install: an installed.txt that cannot be saved stops the install before anything moves") {
    test::ScratchDir dir("updater_registry");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    const std::string zip = zip_of({{"hailstone", "new"}});
    put(inst / "update/download/p.zip", zip);
    UpdatePackage p;
    p.component = "core";
    p.file = "p.zip";
    p.size = zip.size();
    p.sha256 = sha256(zip);
    REQUIRE(stage_update(inst, "9.0.0", {p}, nullptr));
    put(inst / "update/installed.txt", "the registry\n");
    put(inst / "update/installed.prev.txt/in-the-way", "x"); // a folder there: the copy fails
    const auto r = install_staged_update(inst, "1.0.0");
    CHECK_FALSE(r.ok);
    CHECK(r.error.find("cannot save") != std::string::npos);
    CHECK(get(inst / "hailstone") == "old");
    CHECK(get(inst / "update/installed.txt") == "the registry\n");
    CHECK_FALSE(fs::exists(inst / "update/state.txt"));
}

TEST_CASE("update install: an optional plugin package is left out when an add-on took its folder since") {
    test::ScratchDir dir("updater_addon_folder");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    put(inst / "plugins/extra/extra.so", "the add-on's");
    std::vector<UpdatePackage> staged;
    auto add = [&](const std::string& component, const std::string& file, const std::string& zip) {
        put(inst / "update/download" / file, zip);
        UpdatePackage p;
        p.component = component;
        p.file = file;
        p.size = zip.size();
        p.sha256 = sha256(zip);
        staged.push_back(p);
    };
    add("core", "core.zip", zip_of({{"hailstone", "new"}}));
    add("plugin-extra", "extra.zip", zip_of({{"plugins/extra/extra.so", "the release's"}}));
    REQUIRE(stage_update(inst, "0.2.0", staged, nullptr));
    // Installed after the download, while the update waited for the client to quit.
    InstalledAddon a;
    a.name = "extra";
    a.kind = AddonKind::Plugin;
    a.source = "owner/extra";
    a.version = "1.0.0";
    REQUIRE(write_installed_addons(inst, {a}));

    REQUIRE(install_staged_update(inst, "0.1.0").ok);
    CHECK(get(inst / "hailstone") == "new");
    CHECK(get(inst / "plugins/extra/extra.so") == "the add-on's");
    const InstalledUpdate now = read_installed_update(inst);
    CHECK(now.components.count("core") == 1);
    CHECK(now.components.count("plugin-extra") == 0);
    CHECK(now.files.count("plugin-extra") == 0);
}

namespace {
UpdatePackage stage_one(const fs::path& inst, const std::string& component, const std::string& zip,
                        const std::string& version = "0.2.0") {
    put(inst / "update/download/p.zip", zip);
    UpdatePackage p;
    p.component = component;
    p.file = "p.zip";
    p.size = zip.size();
    p.sha256 = sha256(zip);
    REQUIRE(stage_update(inst, version, {p}, nullptr));
    return p;
}
} // namespace

#ifdef _WIN32
TEST_CASE("update install: Windows replaces the running program and loaded DLLs and can put them back") {
    test::ScratchDir dir("updater_process");
    const fs::path inst = dir.path();
    const auto exe = platform::process_executable_path();
    REQUIRE(exe);
    const auto build = exe->parent_path();
    const auto client = inst / "hailstone.exe";
    fs::copy_file(build / "hailstone_update_probe.exe", client);
    // The same program runs each stage, including the first start after the rollback.
    std::map<std::string, std::string> files{{"hailstone.exe", get(client)}, {"shaders/test.spv", "updated"}};
    for (const auto* name : {"hailstone_runtime.dll", "SDL3.dll", "zlib1.dll"}) {
        if (!fs::exists(build / name)) continue; // A statically linked dependency has no DLL.
        fs::copy_file(build / name, inst / name);
        files.emplace(name, get(inst / name));
    }
    put(inst / "update-probe.fixture", "scratch install");
    put(inst / "hailstone.ini", "settings");
    put(inst / "shaders/test.spv", "original");
    stage_one(inst, "core", zip_of(files));
    auto run = [&](const char* step) {
        CAPTURE(step);
        platform::HelperProcess child;
        std::string error;
        REQUIRE_MESSAGE(child.start({path_utf8(client), step}, error), error);
        REQUIRE(child.wait_exit(30000));
        REQUIRE(child.exit_code() == 0);
    };
    run("install");
    for (const auto& [name, bytes] : files) {
        CAPTURE(name);
        CHECK(fs::is_regular_file(inst / "update/previous" / name));
        CHECK(get(inst / name).size() == bytes.size());
    }
    CHECK(get(inst / "shaders/test.spv") == "updated");
    SUBCASE("two starts exit early and the third restores the previous install") {
        run("early-exit");
        run("early-exit");
        run("rollback");
        CHECK(failed_update_version(inst) == "0.2.0");
        CHECK(get(inst / "shaders/test.spv") == "original");
        run("restored");
    }
    SUBCASE("the first login accepts the new install") {
        run("login");
        CHECK(get(inst / "shaders/test.spv") == "updated");
        CHECK(failed_update_version(inst).empty());
    }
    CHECK(get(inst / "hailstone.ini") == "settings");
    CHECK_FALSE(fs::exists(inst / "update/state.txt"));
    CHECK_FALSE(fs::exists(inst / "update/previous"));
}
#endif

TEST_CASE("update install: nothing is installed or rolled back while another process holds the install lock") {
    test::ScratchDir dir("updater_install_lock");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    stage_one(inst, "core", zip_of({{"hailstone", "new"}}));
    {
        auto other = platform::ScopedFileLock::try_acquire(inst / "update/install.lock",
                                                           platform::FileLockMode::Exclusive,
                                                           platform::LockFolder::Ordinary);
        REQUIRE(other);
        CHECK_FALSE(install_staged_update(inst, "0.1.0").ok);
        CHECK(get(inst / "hailstone") == "old");
        CHECK(fs::exists(inst / "update/download/p.zip")); // the other process's staging is untouched
        // A start does not roll back what the other process is in the middle of installing.
        REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
        CHECK(update_at_start(inst, "0.2.0").message.empty());
        CHECK(fs::exists(inst / "update/state.txt"));
    }
    fs::remove(inst / "update/state.txt");
    CHECK(install_staged_update(inst, "0.1.0").ok); // the lock went with its owner
    CHECK(get(inst / "hailstone") == "new");
}

namespace {
std::optional<platform::ScopedFileLock> other_process_lock(const fs::path& inst, const char* name,
                                                           platform::FileLockMode mode) {
    std::error_code ec;
    fs::create_directories(inst / "update", ec);
    return platform::ScopedFileLock::try_acquire(inst / "update" / name, mode, platform::LockFolder::Ordinary);
}
} // namespace

TEST_CASE("update start: windows of a new version opened together count as one start, and none rolls it back") {
    test::ScratchDir dir("updater_running_count");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    stage_one(inst, "core", zip_of({{"hailstone", "new"}}));
    REQUIRE(install_staged_update(inst, "0.1.0").ok);
    {
        // Three windows started one after another, each still running (its claim held) when the next starts.
        StartNote first = update_at_start(inst, "0.2.0");
        REQUIRE(first.running_claim);
        StartNote second = update_at_start(inst, "0.2.0");
        REQUIRE(second.running_claim);
        StartNote third = update_at_start(inst, "0.2.0");
        REQUIRE(third.running_claim);
        CHECK_FALSE(third.restart);
        CHECK(get(inst / "update/state.txt") == "pending 0.2.0 0.1.0 1\n");
        CHECK(get(inst / "hailstone") == "new");
        CHECK(failed_update_version(inst).empty());
        // One reaching the login screen ends the pending state for all.
        CHECK(update_started_fine(inst, "0.2.0"));
        CHECK_FALSE(fs::exists(inst / "update/state.txt"));
    }
}

TEST_CASE("update start: no start is counted or rolled back while another Hailstone runs from the folder") {
    test::ScratchDir dir("updater_running_rollback");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    stage_one(inst, "core", zip_of({{"hailstone", "new"}}));
    REQUIRE(install_staged_update(inst, "0.1.0").ok);
    REQUIRE(write_file_atomic(inst / "update/state.txt", "pending 0.2.0 0.1.0 2\n"));
    {
        // Another Hailstone (a launcher's ticket launch, say) runs from these files.
        auto other = other_process_lock(inst, "running.lock", platform::FileLockMode::Shared);
        REQUIRE(other);
        const StartNote note = update_at_start(inst, "0.2.0");
        CHECK_FALSE(note.restart);
        CHECK(note.running_claim);
        CHECK(get(inst / "hailstone") == "new");
        CHECK(get(inst / "update/state.txt") == "pending 0.2.0 0.1.0 2\n");
        // Nor is a cut-off install put back under it.
        REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
        CHECK_FALSE(update_at_start(inst, "0.2.0").restart);
        CHECK(get(inst / "hailstone") == "new");
        REQUIRE(write_file_atomic(inst / "update/state.txt", "pending 0.2.0 0.1.0 2\n"));
    }
    // Alone, the third start that never reached the login screen rolls it back.
    StartNote note = update_at_start(inst, "0.2.0");
    CHECK(note.restart);
    CHECK(get(inst / "hailstone") == "old");
    CHECK(failed_update_version(inst) == "0.2.0");
}

TEST_CASE("update install: an update waits while another Hailstone runs from the folder") {
    test::ScratchDir dir("updater_running_install");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    stage_one(inst, "core", zip_of({{"hailstone", "new"}}));
    {
        // Started on its own (not a box set window this process waits for).
        auto other = claim_running(inst);
        REQUIRE(other);
        const auto r = install_staged_update(inst, "0.1.0");
        CHECK_FALSE(r.ok);
        CHECK(r.error.find("running from this folder") != std::string::npos);
        CHECK(get(inst / "hailstone") == "old");
        CHECK(staged_update_version(inst) == "0.2.0"); // still staged, for a later quit
        CHECK(staged_update_ok(inst));
        CHECK_FALSE(fs::exists(inst / "update/state.txt"));
    }
    REQUIRE(install_staged_update(inst, "0.1.0").ok);
    CHECK(get(inst / "hailstone") == "new");
}

TEST_CASE("update start: the end of a pending update and the old files' removal wait for the install lock") {
    test::ScratchDir dir("updater_started_fine_lock");
    const fs::path inst = dir.path();
    REQUIRE(write_file_atomic(inst / "update/state.txt", "pending 0.2.0 0.1.0 1\n"));
    put(inst / "update/previous/hailstone", "old");
    put(inst / "update/journal.txt", "moved hailstone\n");
    const std::string old_file = "-- as an old release shipped it", old_hash = to_hex(sha256(old_file));
    const std::vector<RetiredFile> retired = {{"ui/modern/eqmain.lua", old_file.size(), old_hash}};
    put(inst / "ui/modern/eqmain.lua", old_file);
    {
        // Another process rolling back reads journal.txt and previous/: neither goes from under it.
        auto other = other_process_lock(inst, "install.lock", platform::FileLockMode::Exclusive);
        REQUIRE(other);
        CHECK_FALSE(update_started_fine(inst, "0.2.0"));
        CHECK(fs::exists(inst / "update/state.txt"));
        CHECK(get(inst / "update/previous/hailstone") == "old");
        CHECK(fs::exists(inst / "update/journal.txt"));
        REQUIRE(fs::remove(inst / "update/state.txt"));
        CHECK(retire_old_release_files(inst, retired).empty());
        CHECK(fs::exists(inst / "ui/modern/eqmain.lua"));
        REQUIRE(write_file_atomic(inst / "update/state.txt", "pending 0.2.0 0.1.0 1\n"));
    }
    CHECK(update_started_fine(inst, "0.2.0"));
    CHECK_FALSE(fs::exists(inst / "update/state.txt"));
    CHECK_FALSE(fs::exists(inst / "update/previous"));
    CHECK(retire_old_release_files(inst, retired) == std::vector<std::string>{"ui/modern/eqmain.lua"});
}

TEST_CASE("update install: an upscaler add-on's folder is never written or removed by an update") {
    test::ScratchDir dir("updater_upscaler_folder");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    put(inst / "upscalers/example/example.so", "the add-on's");
    // A core package that ships upscalers/example/ is refused whole, before anything moves.
    stage_one(inst, "core", zip_of({{"hailstone", "new"}, {"upscalers/example/example.so", "the release's"}}));
    CHECK_FALSE(install_staged_update(inst, "0.1.0").ok);
    CHECK(get(inst / "hailstone") == "old");
    CHECK(get(inst / "upscalers/example/example.so") == "the add-on's");
}

TEST_CASE("update install: each move is in the journal, written before it") {
    test::ScratchDir dir("updater_journal");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    stage_one(inst, "core", zip_of({{"hailstone", "new"}, {"icons/n.png", "n"}}));
    REQUIRE(install_staged_update(inst, "0.1.0").ok);
    CHECK(get(inst / "update/journal.txt") == "moved hailstone\nadded icons/n.png\n");
    CHECK(get(inst / "update/previous/hailstone") == "old");
}

// An update replaces files: a folder where one of its files goes holds what it did not put there, so the install
// stops before anything moves (docs/updater.md).
TEST_CASE("update install: a folder where a file goes stops the install before anything moves") {
    test::ScratchDir dir("updater_folder_target");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    put(inst / "shaders/a.spv/mine.txt", "the player's");
    stage_one(inst, "core", zip_of({{"hailstone", "new"}, {"shaders/a.spv", "a"}}));
    const auto r = install_staged_update(inst, "0.1.0");
    CHECK_FALSE(r.ok);
    CHECK(r.error.find("is a folder") != std::string::npos);
    CHECK(get(inst / "hailstone") == "old");
    CHECK(get(inst / "shaders/a.spv/mine.txt") == "the player's");
    CHECK_FALSE(fs::exists(inst / "update/state.txt"));
    CHECK_FALSE(fs::exists(inst / "update/previous"));
    CHECK_FALSE(fs::exists(inst / "update/new"));
}

TEST_CASE("update install: the core package leaves an add-on's plugin folder and tools/ alone") {
    test::ScratchDir dir("updater_core_addon");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    put(inst / "plugins/extra/extra.so", "the add-on's");
    put(inst / "plugins/extra/old.lua", "the add-on's too");
    InstalledAddon a;
    a.name = "extra";
    a.kind = AddonKind::Plugin;
    a.source = "owner/extra";
    a.version = "1.0.0";
    REQUIRE(write_installed_addons(inst, {a}));
    // An earlier core package shipped plugins/extra/old.lua; this one no longer does, and ships extra.so.
    REQUIRE(write_file_atomic(inst / "update/installed.txt",
                              "component core " + std::string(64, '0') + "\nfile core hailstone\n"
                              "file core plugins/extra/old.lua\n"));
    stage_one(inst, "core", zip_of({{"hailstone", "new"}, {"plugins/extra/extra.so", "the release's"},
                                    {"plugins/other/other.so", "o"}}));
    REQUIRE(install_staged_update(inst, "0.1.0").ok);
    CHECK(get(inst / "hailstone") == "new");
    CHECK(get(inst / "plugins/extra/extra.so") == "the add-on's");
    CHECK(get(inst / "plugins/extra/old.lua") == "the add-on's too");
    CHECK(get(inst / "plugins/other/other.so") == "o");
    const InstalledUpdate now = read_installed_update(inst);
    CHECK(now.files.at("core") == std::vector<std::string>{"hailstone", "plugins/other/other.so"});

    // tools/ is the tool add-ons' (docs/addons.md): a package that writes there is refused whole.
    stage_one(inst, "core", zip_of({{"hailstone", "newer"}, {"tools/x/x", "a program"}}), "0.3.0");
    CHECK_FALSE(install_staged_update(inst, "0.2.0").ok);
    CHECK(get(inst / "hailstone") == "new");
    CHECK_FALSE(fs::exists(inst / "tools"));
}

// A package's declared sizes are added up before anything is written: one that would unpack past the limit (a zip
// bomb within its declared sizes) is refused whole.
TEST_CASE("update install: an update larger unpacked than the limit is refused before anything is written") {
    test::ScratchDir dir("updater_unpacked_limit");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    std::string zip = zip_of({{"a", "x"}, {"b", "y"}});
    // Each central directory entry's size made 3.75 GiB (the reader takes it; the extraction would stop at it).
    for (std::size_t at = 0; (at = zip.find("PK\x01\x02", at)) != std::string::npos; at += 4)
        for (std::size_t i = 0; i < 4; ++i) zip[at + 24 + i] = i == 3 ? '\xf0' : '\0';
    stage_one(inst, "core", zip);
    const auto r = install_staged_update(inst, "0.1.0");
    CHECK_FALSE(r.ok);
    CHECK(r.error.find("larger unpacked") != std::string::npos);
    CHECK(get(inst / "hailstone") == "old");
    CHECK_FALSE(fs::exists(inst / "update/new"));
    CHECK_FALSE(fs::exists(inst / "a"));
}

TEST_CASE("update install: a cut-off install and a version that does not start are rolled back") {
    test::ScratchDir dir("updater_rollback");
    const fs::path inst = dir.path();
    put(inst / "hailstone", "old");
    put(inst / "shaders/a.spv", "old a");
    auto stage = [&] {
        const std::string zip = zip_of({{"hailstone", "new"}, {"shaders/a.spv", "new a"}, {"icons/n.png", "n"}});
        put(inst / "update/download/p.zip", zip);
        UpdatePackage p;
        p.component = "core";
        p.file = "p.zip";
        p.size = zip.size();
        p.sha256 = sha256(zip);
        REQUIRE(stage_update(inst, "0.2.0", {p}, nullptr));
    };

    SUBCASE("cut off") {
        stage();
        REQUIRE(install_staged_update(inst, "0.1.0").ok);
        // As though the client died while moving: the state still says installing.
        REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
        auto note = update_at_start(inst, "0.2.0");
        CHECK(note.restart);
        CHECK(note.message.find("cut off") != std::string::npos);
        CHECK(get(inst / "hailstone") == "old");
        CHECK(get(inst / "shaders/a.spv") == "old a");
        CHECK(!fs::exists(inst / "icons/n.png"));
        CHECK(!fs::exists(inst / "update/installed.txt"));
        // Every file went back: previous/ goes, and nothing is kept aside.
        CHECK_FALSE(fs::exists(inst / "update/previous"));
        for (const auto& e : fs::directory_iterator(inst / "update"))
            CHECK_FALSE(e.path().filename().string().starts_with("kept-"));
    }
    SUBCASE("files in previous/ the journal does not name are kept aside, not deleted") {
        // As after a power cut that lost the journal's lines but not the moves (or a damaged journal): previous/
        // may hold the only copy of a replaced file.
        put(inst / "update/previous/hailstone", "the only copy");
        put(inst / "update/journal.txt", "");
        REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
        update_at_start(inst, "0.1.0");
        CHECK_FALSE(fs::exists(inst / "update/previous"));
        CHECK_FALSE(fs::exists(inst / "update/state.txt"));
        std::vector<fs::path> kept;
        for (const auto& e : fs::directory_iterator(inst / "update"))
            if (e.path().filename().string().starts_with("kept-")) kept.push_back(e.path());
        REQUIRE(kept.size() == 1);
        CHECK(get(kept[0] / "hailstone") == "the only copy");
        update_at_start(inst, "0.1.0"); // a later start leaves it alone
        CHECK(get(kept[0] / "hailstone") == "the only copy");
    }
    SUBCASE("cut off between a journal line and its move") {
        // The journal names a move to previous/ that never happened: the file in place is the original and stays.
        put(inst / "update/journal.txt", "moved hailstone\nremoved shaders/a.spv\n");
        REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
        update_at_start(inst, "0.1.0");
        update_at_start(inst, "0.1.0"); // the next start empties the trash
        CHECK(get(inst / "hailstone") == "old");
        CHECK(get(inst / "shaders/a.spv") == "old a");
    }
    SUBCASE("cut off between the hard link into previous/ and the rename over the old file") {
        // Linux and macOS: previous/ holds a second name for the old file, which is still in place.
        std::error_code ec;
        fs::create_directories(inst / "update/previous", ec);
        if (platform::link_file_synced(inst / "hailstone", inst / "update/previous/hailstone", ec)) {
            put(inst / "update/journal.txt", "moved hailstone\n");
            REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
            update_at_start(inst, "0.1.0");
            update_at_start(inst, "0.1.0");
            CHECK(get(inst / "hailstone") == "old");
            CHECK_FALSE(fs::exists(inst / "update/previous"));
        }
    }
    SUBCASE("a torn or damaged journal moves no folder and nothing of the player's") {
        // The last line was cut off mid-name ("added ui" of "added ui/x.lua"): it names a move that never began.
        // The lines before it name a folder, the player's settings and a path outside the folder: none is acted on.
        put(inst / "ui/settings/modern.txt", "the player's");
        put(inst / "ui/modern/login.lua", "shipped");
        put(inst / "hailstone.ini", "mine");
        put(inst / "update/journal.txt",
            "added shaders\nadded ui/settings/modern.txt\nadded hailstone.ini\nadded ../outside\nadded ui");
        REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
        update_at_start(inst, "0.1.0");
        update_at_start(inst, "0.1.0");
        CHECK(get(inst / "ui/settings/modern.txt") == "the player's");
        CHECK(get(inst / "ui/modern/login.lua") == "shipped");
        CHECK(get(inst / "shaders/a.spv") == "old a");
        CHECK(get(inst / "hailstone.ini") == "mine");
        CHECK(get(inst / "hailstone") == "old");
    }
    SUBCASE("a whole journal line is still undone") {
        put(inst / "icons/n.png", "added by the cut-off install");
        put(inst / "update/journal.txt", "added icons/n.png\nadded ico");
        REQUIRE(write_file_atomic(inst / "update/state.txt", "installing 0.2.0 0.1.0\n"));
        update_at_start(inst, "0.1.0");
        update_at_start(inst, "0.1.0");
        CHECK_FALSE(fs::exists(inst / "icons/n.png"));
        CHECK(fs::is_directory(inst / "icons"));
    }
    SUBCASE("does not start") {
        stage();
        REQUIRE(install_staged_update(inst, "0.1.0").ok);
        CHECK(update_at_start(inst, "0.2.0").message.empty()); // start 1
        CHECK(update_at_start(inst, "0.2.0").message.empty()); // start 2
        auto note = update_at_start(inst, "0.2.0");          // start 3: the first two never reached the login
        CHECK(note.restart);
        note.running_claim.reset(); // main quits after starting the old version
        CHECK(get(inst / "hailstone") == "old");
        CHECK(!fs::exists(inst / "icons/n.png"));
        CHECK(failed_update_version(inst) == "0.2.0");
        // The old version it starts is told why, once; the trash goes.
        auto told = update_at_start(inst, "0.1.0");
        CHECK(!told.restart);
        CHECK(told.message.find("did not start") != std::string::npos);
        CHECK(!fs::exists(inst / "update/trash"));
        CHECK(update_at_start(inst, "0.1.0").message.empty());
    }
    SUBCASE("the player put another version in") {
        stage();
        REQUIRE(install_staged_update(inst, "0.1.0").ok);
        CHECK(update_at_start(inst, "0.5.0").message.empty());
        CHECK(!fs::exists(inst / "update/state.txt"));
        CHECK(!fs::exists(inst / "update/previous"));
    }
}

TEST_CASE("update: a server plugin an earlier release shipped goes when it is as shipped, its settings stay") {
    test::ScratchDir dir("update_retire");
    const fs::path inst = dir.path();
    const std::string lib = "the plugin as 0.2.0 shipped it", window = "-- its window", changed = "-- edited";
    const std::string lib_hash = to_hex(sha256(lib)), window_hash = to_hex(sha256(window));
    const std::vector<RetiredFile> retired = {
        {"plugins/nms/nms.so", lib.size(), lib_hash},
        {"plugins/nms/ui/modern/lib/loot.lua", window.size(), window_hash},
        {"plugins/nms/ui/modern/vault.lua", window.size(), window_hash},
        {"plugins/projecttriune/projecttriune.so", lib.size(), lib_hash},
        {"plugins/projecttriune/ui/modern/triunewaypoints.lua", window.size(), window_hash},
    };
    put(inst / "plugins/nms/nms.so", lib);
    put(inst / "plugins/nms/ui/modern/lib/loot.lua", window);
    put(inst / "plugins/nms/ui/modern/vault.lua", changed); // the player changed it: it stays
    put(inst / "plugins/nms/nms.ini", "settings");          // the plugin's settings stay
    put(inst / "plugins/projecttriune/projecttriune.so", "another build (the add-on's)");
    // The add-on's window file, unchanged since the old release: the add-on's, so it stays.
    put(inst / "plugins/projecttriune/ui/modern/triunewaypoints.lua", window);
    put(inst / "plugins/other/other.so", lib); // not in the list

    // While an update is pending, a rollback to the release that shipped them needs them: nothing goes.
    REQUIRE(write_file_atomic(inst / "update/state.txt", "pending 0.3.0 0.2.0 1\n"));
    CHECK(retire_old_release_files(inst, retired).empty());
    CHECK(fs::exists(inst / "plugins/nms/nms.so"));
    fs::remove(inst / "update/state.txt");

    const auto removed = retire_old_release_files(inst, retired);
    CHECK(removed == std::vector<std::string>{"plugins/nms/nms.so", "plugins/nms/ui/modern/lib/loot.lua"});
    CHECK(!fs::exists(inst / "plugins/nms/nms.so"));
    CHECK(!fs::exists(inst / "plugins/nms/ui/modern/lib")); // emptied, so gone
    CHECK(get(inst / "plugins/nms/ui/modern/vault.lua") == changed);
    CHECK(get(inst / "plugins/nms/nms.ini") == "settings");
    CHECK(get(inst / "plugins/projecttriune/projecttriune.so") == "another build (the add-on's)");
    CHECK(get(inst / "plugins/projecttriune/ui/modern/triunewaypoints.lua") == window);
    CHECK(get(inst / "plugins/other/other.so") == lib);
    CHECK(retire_old_release_files(inst, retired).empty()); // a second start finds nothing

    // A folder holding nothing else goes, but never plugins/ itself.
    test::ScratchDir dir2("update_retire_all");
    put(dir2.path() / "plugins/nms/nms.so", lib);
    CHECK(retire_old_release_files(dir2.path(), retired).size() == 1);
    CHECK(!fs::exists(dir2.path() / "plugins/nms"));
    CHECK(fs::is_directory(dir2.path() / "plugins"));
}

TEST_CASE("update: a pack file an earlier release shipped and a later one renamed goes, its folder stays") {
    test::ScratchDir dir("update_retire_ui");
    const fs::path inst = dir.path();
    const std::string old_file = "-- the menu button as 0.7.1 shipped it", old_hash = to_hex(sha256(old_file));
    const std::vector<RetiredFile> retired = {{"ui/modern/eqmain.lua", old_file.size(), old_hash}};
    put(inst / "ui/modern/eqmain.lua", old_file);
    const auto removed = retire_old_release_files(inst, retired);
    CHECK(removed == std::vector<std::string>{"ui/modern/eqmain.lua"});
    CHECK(!fs::exists(inst / "ui/modern/eqmain.lua"));
    CHECK(fs::is_directory(inst / "ui/modern")); // emptied, but a pack's folder is not the updater's to remove

    // The player's own edit of it stays.
    put(inst / "ui/modern/eqmain.lua", "-- edited");
    CHECK(retire_old_release_files(inst, retired).empty());
    CHECK(get(inst / "ui/modern/eqmain.lua") == "-- edited");
}

TEST_CASE("update: the retired files' table") {
    // A typo in a row would make it match nothing; every row names a server plugin's file or a renamed pack file.
    CHECK(retired_release_files().size() == 30);
    for (const RetiredFile& f : retired_release_files()) {
        CAPTURE(f.path);
        CHECK(parse_sha256(f.sha256));
        CHECK(f.size > 0);
        CHECK((f.path.starts_with("plugins/nms/") || f.path.starts_with("plugins/projecttriune/") ||
               f.path == "ui/modern/eqmain.lua"));
    }
    test::ScratchDir dir("update_retire_table");
    CHECK(retire_old_release_files(dir.path()).empty());
}

// A box set's other windows run from the folder the first window updates: two updaters would download into the same
// download/<file>.part, and one quitting first could install while its siblings run (docs/updater.md "Install").
TEST_CASE("updater: a box set's other windows and test drives have no updater") {
    CHECK(run_has_updates(0, false, false));
    CHECK_FALSE(run_has_updates(0, false, true));
    CHECK_FALSE(run_has_updates(120, false, false));
    CHECK_FALSE(run_has_updates(0, true, false));
    CHECK(std::string(kBoxChildArg) == "--box-child");
}
