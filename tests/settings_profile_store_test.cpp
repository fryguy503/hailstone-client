#include <doctest/doctest.h>

#include <barrier>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "app/settings_profile_fields.h"
#include "app/settings_profile_store.h"
#include "core/atomic_file.h"
#include "core/sha256.h"
#include "fuzz_support.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::app;
namespace fs = std::filesystem;

namespace {

SettingsProfile example() {
    return {"Raid", "modern", {{ProfileGroup::Graphics, "", "display.grass", "1"}}};
}

ProfilePreferences preferences() {
    const auto p = example();
    const ProfileSelection ids{profile_field_id(p.fields.front())};
    ProfilePreferences prefs;
    prefs.groups.push_back({"Video", ids});
    prefs.groups.push_back({"Meters", {"8/hud/plugin.plugin:sample.hud.pos.ExampleWindow"}});
    for (auto event : {ProfileEvent::Login, ProfileEvent::JoinGroup, ProfileEvent::JoinRaid,
                       ProfileEvent::LeaveRaid, ProfileEvent::LeaveGroup}) {
        prefs.rules.push_back({event, ProfileMode::Ask, p.name, ids, settings_profile_revision(p)});
    }
    prefs.rules.front().mode = ProfileMode::Automatic;
    prefs.rules.back().mode = ProfileMode::Paused;
    return prefs;
}

} // namespace

TEST_CASE("Settings profiles: named snapshots survive a reload and changes invalidate prior consent") {
    test::ScratchDir scratch("settings_profile");
    const auto dir = fs::canonical(scratch.path()) / "profiles";
    std::string error;
    auto p = example();
    const auto original = settings_profile_revision(p);
    REQUIRE(parse_sha256(original));
    REQUIRE(save_settings_profile(dir, p, false, error));
    CHECK(read_settings_profile(dir, "rAiD", error) == p);
    p.fields.front().value = "0";
    CHECK(settings_profile_revision(p) != original);
    p.name = "RAID";
    CHECK_FALSE(save_settings_profile(dir, p, false, error));
    CHECK_FALSE(error.empty());
    CHECK(read_settings_profile(dir, p.name, error) == example());
    CHECK(error.empty());
    REQUIRE(save_settings_profile(dir, p, true, error));
    const auto loaded = read_settings_profile(dir, "raid", error);
    REQUIRE(loaded);
    CHECK(*loaded == p);
    CHECK(settings_profile_revision(*loaded) == settings_profile_revision(p));
    p.name = "Box team";
    REQUIRE(save_settings_profile(dir, p, false, error));
    const std::vector<std::string> expected{"Box team", "RAID"};
    CHECK(list_settings_profiles(dir) == expected);
    CHECK(remove_settings_profile(dir, "Raid", error));
    CHECK_FALSE(remove_settings_profile(dir, "Raid", error));
    CHECK_FALSE(read_settings_profile(dir, "Raid", error));
    CHECK(read_settings_profile(dir, p.name, error) == p);
}

TEST_CASE("Settings profiles: exclusive creation across clients") {
    test::ScratchDir scratch("settings_profile_race");
    const auto dir = fs::canonical(scratch.path());
    auto a = example(), b = a;
    b.fields.front().value = "0";
    std::barrier start(2);
    std::string first, second;
    bool created = false;
    std::thread other([&] {
        start.arrive_and_wait();
        created = save_settings_profile(dir, a, false, first);
    });
    start.arrive_and_wait();
    const bool saved = save_settings_profile(dir, b, false, second);
    other.join();
    REQUIRE(created != saved);
    CHECK(read_settings_profile(dir, "Raid", first) == (created ? a : b));
}

TEST_CASE("Settings profiles: reject malformed files, path tricks and linked targets") {
    test::ScratchDir scratch("settings_profile_files");
    const auto base = fs::canonical(scratch.path()), dir = base / "profiles";
    const auto path = dir / "profile-raid.hsprofile";
    std::string error;
    auto p = example();
    REQUIRE(save_settings_profile(dir, p, false, error));
    const auto contents = read_text_file(path);
    REQUIRE(contents);
    REQUIRE(write_file_atomic(dir / "profile-other.hsprofile", *contents));
    CHECK_FALSE(read_settings_profile(dir, "Other", error));
    for (const auto& name : {"../Raid", "A/B", "C:\\Raid", " Raid", "Raid ", ""}) {
        p.name = name;
        CHECK_FALSE(save_settings_profile(dir, p, true, error));
        CHECK_FALSE(read_settings_profile(dir, name, error));
        CHECK_FALSE(remove_settings_profile(dir, name, error));
    }
    p = example();
    auto bytes = *contents;
    bytes.back() ^= 1;
    REQUIRE(write_file_atomic(path, bytes));
    CHECK_FALSE(read_settings_profile(dir, "Raid", error));
    CHECK(list_settings_profiles(dir).empty());
    REQUIRE(write_file_atomic(path, contents->substr(0, contents->size() - 1)));
    CHECK_FALSE(read_settings_profile(dir, "Raid", error));
    REQUIRE(write_file_atomic(path, std::string(2 * 1024 * 1024 + 1, 'x')));
    CHECK_FALSE(read_settings_profile(dir, "Raid", error));

    const auto other = base / "other";
    fs::create_directory(other);
    REQUIRE(write_file_atomic(path, *contents));
    std::error_code ec;
    fs::create_symlink(path, other / path.filename(), ec);
    if (!ec && fs::is_symlink(other / path.filename())) {
        CHECK_FALSE(read_settings_profile(other, "Raid", error));
        CHECK_FALSE(save_settings_profile(other, p, true, error));
        CHECK_FALSE(remove_settings_profile(other, "Raid", error));
    }
    const auto link = base / "redirect";
    fs::create_directory_symlink(dir, link, ec);
    if (!ec && fs::is_symlink(link)) {
        CHECK_FALSE(read_settings_profile(link, "Raid", error));
        CHECK_FALSE(save_settings_profile(link, p, true, error));
        CHECK_FALSE(remove_settings_profile(link, "Raid", error));
        CHECK_FALSE(save_profile_preferences(link / "preferences", preferences(), error));
    }
    CHECK(read_text_file(path) == contents);
}

TEST_CASE("Settings profiles: local data cannot bypass the portable field allowlist") {
    test::ScratchDir scratch("settings_profile_fields");
    const auto directory = fs::canonical(scratch.path());
    std::string error;
    auto p = example();
    p.fields.push_back({ProfileGroup::Game, "Defaults", "ShowBuffTimer", "1"});
    p.fields.push_back({ProfileGroup::Chat, "TextColors", "User_1_Red", "255"});
    const auto portable = encode_settings_profile(p, error);
    REQUIRE(portable.starts_with("HSP1:"));
    CHECK(decode_settings_profile(portable, error) == p);
    p.fields.push_back({ProfileGroup::Socials, "Socials", "Page1Button1", "Greet|0|/say hello||||"});
    REQUIRE(save_settings_profile(directory, p, false, error));
    CHECK(read_settings_profile(directory, "Raid", error) == p);
    CHECK(encode_settings_profile(p, error).empty());
    CHECK_FALSE(error.empty());
    const auto reject = [&](const SettingsProfile& invalid) {
        CHECK(settings_profile_revision(invalid).empty());
        CHECK(encode_settings_profile(invalid, error).empty());
        CHECK_FALSE(save_settings_profile(directory, invalid, true, error));
    };
    auto invalid = example();
    invalid.fields.push_back(invalid.fields.front());
    reject(invalid);
    invalid.fields.back() = {ProfileGroup::Graphics, "", "login.password", "ignored"};
    reject(invalid);
    invalid.fields.back().group = ProfileGroup::Count;
    reject(invalid);
    invalid.fields.clear();
    reject(invalid);
    invalid = example();
    invalid.pack = "../modern";
    reject(invalid);
    invalid = example();
    invalid.fields.front().value = std::string("1\0tail", 6);
    reject(invalid);
    invalid.fields.front().value.assign(4097, 'x');
    reject(invalid);
    invalid = example();
    invalid.fields.resize(8193);
    reject(invalid);
    CHECK(read_settings_profile(directory, "Raid", error) == p);
}

TEST_CASE("Settings profiles: independent HSP1 fixtures, bounds and seeded mutations") {
    // One Graphics field. The compressed stream need not be byte-identical across zlib versions.
    constexpr std::string_view code = "HSP1:eJzzCA4wZGFgYAhKzExhY2BgyM1PSS3KY2RgYADxGHgZGBhSMosLchIr9dKLEouLQTKGkw7lHgQARYMNOA";
    std::string error;
    REQUIRE(decode_settings_profile(code, error) == example());
    for (std::size_t i = 0; i < code.size(); ++i) CHECK_FALSE(decode_settings_profile(code.substr(0, i), error));
    for (const auto* tail : {"=", " ", "\n", "AAAA", "!"})
        CHECK_FALSE(decode_settings_profile(std::string(code) + tail, error));
    auto noncanonical = std::string(code);
    noncanonical.back() = 'B'; // nonzero unused bits
    CHECK_FALSE(decode_settings_profile(noncanonical, error));
    CHECK_FALSE(decode_settings_profile("HSP1:" + std::string(kMaxSettingsProfileCode, 'A'), error));
    // Valid zlib and CRC, but duplicate fields, a trailing byte, a bogus field count or a local-only social.
    for (const auto* invalid : {
             "HSP1:eJzzCA4wZGFgYAhKzExhY2BgyM1PSS3KY2JgYADxGHgZGBhSMosLchIr9dKLEouLGRkYGAzxSL059SEWAMBhE0M",
             "HSP1:eJzzCA4wZGFgYAhKzExhY2BgyM1PSS3KY2RgYADxGHgZGBhSMosLchIr9dKLEouLQTKGFZqdMpMAT3EMjg",
             "HSP1:eJzzCA4wZGFgYAhKzExhY2BgyM1PSS3K-____38Qj4GXgYEhJbO4ICexUi-9KLG4mJGBgcGQp7ImEgDHnRAL",
             "HSP1:eJzzCA4wZGFgYAhKzExhY2BgyM1PSS3KY2RgYGBhZ2BgCM5PzkzMKeZhYGAISExPNXQqLSnJzzMUY2BgcC9KTS2pMajRL06sVMhIzcnJr6mpqVE_cvQ9AC5OF-E"})
        CHECK_FALSE(decode_settings_profile(invalid, error));

    fuzz::Rng rng(229087);
    const auto bytes = std::as_bytes(std::span(code));
    const fuzz::Bytes seed(bytes.begin(), bytes.end());
    for (int i = 0; i < 128; ++i) {
        fuzz::run_case("settings profile code", fuzz::mutate(seed, rng), fuzz::Throws::Never,
                       [&](std::span<const std::byte> input) {
                           if (!input.empty())
                               (void)decode_settings_profile({reinterpret_cast<const char*>(input.data()), input.size()}, error);
                       });
    }
}

TEST_CASE("Settings profiles: selections and per-character trigger consent fail closed") {
    test::ScratchDir scratch("settings_profile_rules");
    const auto base = fs::canonical(scratch.path());
    const auto a = base / "A" / "preferences", b = base / "B" / "preferences";
    const auto original = preferences();
    std::string error;
    ProfilePreferences loaded;
    REQUIRE(save_profile_preferences(a, original, error));
    REQUIRE(load_profile_preferences(a, loaded, error));
    CHECK(loaded == original);
    REQUIRE(load_profile_preferences(b, loaded, error));
    CHECK(loaded == ProfilePreferences{});
    const auto reject = [&](const ProfilePreferences& invalid) {
        CHECK_FALSE(save_profile_preferences(a, invalid, error));
        CHECK_FALSE(error.empty());
    };
    auto bad = original;
    bad.groups.back().name = "VIDEO";
    reject(bad);
    bad = original;
    bad.groups.front().ids = {"../not-a-setting"};
    reject(bad);
    bad = original;
    bad.groups.front().ids.clear();
    reject(bad);
    bad = original;
    bad.rules[1].event = ProfileEvent::Login;
    reject(bad);
    bad = original;
    bad.rules.front().event = ProfileEvent::Count;
    reject(bad);
    bad = original;
    bad.rules.front().mode = static_cast<ProfileMode>(255);
    reject(bad);
    bad = original;
    bad.rules.front().revision.clear();
    reject(bad);
    bad = original;
    bad.rules.front().ids = {"6//display.grass", "6//display.grass"};
    reject(bad);
    REQUIRE(load_profile_preferences(a, loaded, error));
    CHECK(loaded == original);
    auto bytes = read_text_file(a);
    REQUIRE(bytes);
    bytes->back() ^= 1;
    REQUIRE(write_file_atomic(a, *bytes));
    CHECK_FALSE(load_profile_preferences(a, loaded, error));
    CHECK_FALSE(error.empty());
    CHECK(loaded == ProfilePreferences{});
}
