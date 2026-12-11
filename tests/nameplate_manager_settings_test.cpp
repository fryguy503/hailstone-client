#include <doctest/doctest.h>

#include <string>
#include <string_view>

#include "app/nameplate_manager_settings.h"
#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {
void finish_load(app::nameplates::Store& store) {
    core::file_writer().read([] {}).get();
    store.poll();
}

void append_crest_record(std::string& store, std::string_view label, std::string_view text) {
    store += label;
    store += ' ' + std::to_string(text.size()) + '\n';
    store += text;
    store += '\n';
}
}

TEST_CASE("nameplate manager settings: drafts are bounded and profiles stay per character") {
    test::ScratchDir scratch("nameplates");
    const auto alice = scratch.path() / "Alice";
    const auto bob = scratch.path() / "Bob";
    app::nameplates::Store store;
    store.open(alice);
    finish_load(store);
    CHECK_FALSE(store.enabled());
    CHECK(store.settings().text("plate_layout") == "classic");
    CHECK(store.settings().text("frame_style") == "solid");
    CHECK_FALSE(read_text_file(alice / "nameplates.txt"));
    CHECK_FALSE(store.apply("NAMEPLATES1\nwidth=NaN"));
    CHECK_FALSE(store.apply("NAMEPLATES1\nwidth=150\nwidth=180"));
    CHECK_FALSE(store.apply("NAMEPLATES1\nplate_layout=black-glass"));
    REQUIRE(store.apply("NAMEPLATES1\nenabled=true\nplate_layout=blackglass\n"
                        "npc_override=true\nnpc_plate_layout=vanguard\ngroup_override=true\ngroup_plate_layout=beacon\n"
                        "pet_override=true\npet_plate_layout=warder"));
    REQUIRE(store.save_profile("Solo", store.profile_text()));
    REQUIRE(store.rename_profile("Solo", "My pet"));
    CHECK_FALSE(store.rename_profile("Missing", "Other"));
    CHECK(store.enabled());
    CHECK(store.settings().text("pet_plate_layout") == "warder");
    CHECK(store.profiles().contains("My pet"));
    REQUIRE(read_text_file(alice / "nameplates.txt"));

    store.open(bob);
    CHECK_FALSE(store.enabled());
    finish_load(store);
    CHECK(store.profiles().empty());
    store.open(alice);
    finish_load(store);
    CHECK(store.enabled());
    CHECK(store.settings().text("plate_layout") == "blackglass");
    CHECK(store.settings().boolean("npc_override"));
    CHECK(store.settings().text("npc_plate_layout") == "vanguard");
    CHECK(store.settings().boolean("group_override"));
    CHECK(store.settings().text("group_plate_layout") == "beacon");
    CHECK(store.settings().text("pet_plate_layout") == "warder");
    CHECK(store.profiles().contains("My pet"));
    REQUIRE(store.delete_profile("My pet"));
    CHECK(store.profiles().empty());
}

TEST_CASE("nameplate manager settings: compiled Crest imports profiles and rules before an old pickle") {
    test::ScratchDir scratch("nameplate-import");
    const auto legacy = scratch.path() / "plugin-config" / "crest" / "crest-settings.txt";
    const auto lua = scratch.path() / "old.lua";
    const std::string archived = R"pickle(return { ["version"] = 1, ["settings"] = { ["width"] = 220, }, })pickle";
    REQUIRE(core::file_writer().replace_now(lua, archived));
    std::string old_text = "CRESTSTORE1\n";
    append_crest_record(old_text, "current", "CREST1\nenabled=true\nwidth=180\nframe_style=runic\n"
                                          "rule|4775617264|1|npc|1|1|16744448|1.25\n"
                                          "rule|416c6c79|0|player|0|0|127|0.85");
    append_crest_record(old_text, "profile 526169642070726f66696c65",
                        "CREST1\nenabled=false\nwidth=125\nframe_style=glass\nrule|506574|0|pet|1|0|8029491|1.1");
    REQUIRE(core::file_writer().replace_now(legacy, old_text));
    app::nameplates::Store store;
    store.open(scratch.path(), lua);
    finish_load(store);
    CHECK(store.enabled());
    CHECK(store.settings().number("width") == 180);
    CHECK(store.settings().text("frame_style") == "runic");
    CHECK(store.settings().text("plate_layout") == "classic");
    const auto& rules = store.settings().rules();
    REQUIRE(rules.size() == 2);
    CHECK(rules[0].name == "Guard");
    CHECK(rules[0].exact);
    CHECK(rules[0].hide);
    CHECK(rules[0].scale == 1.25);
    CHECK(rules[1].name == "Ally");
    CHECK_FALSE(rules[1].enabled);
    REQUIRE(store.profiles().contains("Raid profile"));
    const auto& profile = store.profiles().at("Raid profile");
    CHECK_FALSE(profile.boolean("enabled"));
    CHECK(profile.text("frame_style") == "glass");
    CHECK(profile.rules().size() == 1);
    CHECK(store.profile_text().starts_with("NAMEPLATES1"));
    CHECK_FALSE(read_text_file(scratch.path() / "nameplates.txt"));
    REQUIRE(store.apply("NAMEPLATES1\nenabled=false\nwidth=143"));
    store.open({});
    store.open(scratch.path(), lua);
    finish_load(store);
    CHECK_FALSE(store.enabled());
    CHECK(store.settings().number("width") == 143);
    CHECK(store.profiles().contains("Raid profile"));
    CHECK(read_text_file(legacy) == old_text);
    CHECK(read_text_file(lua) == archived);
}

TEST_CASE("nameplate manager settings: archived Lua Crest reads only the matching character's pickle data") {
    test::ScratchDir scratch("nameplate-lua-import");
    const auto legacy = app::nameplates::legacy_crest_lua_path(scratch.path(), "realm.example", "World", "Tester");
    CHECK(legacy == scratch.path() / "scripts/config/crest/crest/characters/7265616c6d2e6578616d706c65_576f726c64/546573746572.lua");
    CHECK(app::nameplates::legacy_crest_lua_path(scratch.path(), "", "World", "Tester").empty());
    const std::string archived = R"pickle(return {
      ["version"] = 1,
      ["settings"] = {
        ["enabled"] = false, ["width"] = 260, ["frame_style"] = "glass", ["aura_names"] = "Slow, Root",
        ["rules"] = { [1] = { ["name"] = "A \"Quoted\" Mob", ["kind"] = "npc", ["hide"] = true, ["scale"] = 1.25 }, },
      },
      ["profiles"] = { ["Solo"] = { ["width"] = 155, ["enabled"] = true, ["name_position"] = "below", }, },
    })pickle";
    REQUIRE(core::file_writer().replace_now(legacy, archived));
    const auto tester = scratch.path() / "Tester";
    app::nameplates::Store store;
    store.open(tester, legacy);
    finish_load(store);
    CHECK_FALSE(store.enabled());
    CHECK(store.settings().text("frame_style") == "glass");
    CHECK(store.settings().number("width") == 260);
    CHECK(store.settings().text("aura_names") == "Slow, Root");
    REQUIRE(store.settings().rules().size() == 1);
    CHECK(store.settings().rules()[0].name == "A \"Quoted\" Mob");
    CHECK(store.settings().rules()[0].hide);
    REQUIRE(store.profiles().contains("Solo"));
    CHECK(store.profiles().at("Solo").boolean("enabled"));
    CHECK(store.profiles().at("Solo").text("name_position") == "below");
    CHECK_FALSE(read_text_file(tester / "nameplates.txt"));

    const auto other = scratch.path() / "Other";
    const auto other_legacy = app::nameplates::legacy_crest_lua_path(scratch.path(), "realm.example", "World", "Other");
    store.open(other, other_legacy);
    finish_load(store);
    CHECK_FALSE(store.enabled());
    CHECK(store.settings().number("width") == 142);
    CHECK(store.profiles().empty());
    REQUIRE(core::file_writer().replace_now(other_legacy, "return { [\"settings\"] = function() end }"));
    store.open({});
    store.open(other, other_legacy);
    finish_load(store);
    CHECK_FALSE(store.enabled());
    CHECK(read_text_file(legacy) == archived);
}

TEST_CASE("nameplate manager settings: malformed higher priority stores do not restore an older layout") {
    test::ScratchDir scratch("nameplate-store-precedence");
    const auto native = scratch.path() / "nameplates.txt";
    const auto compiled = scratch.path() / "plugin-config" / "crest" / "crest-settings.txt";
    const auto lua = scratch.path() / "archived.lua";
    REQUIRE(core::file_writer().replace_now(lua, R"pickle(return { ["settings"] = { ["enabled"] = true, }, })pickle"));
    REQUIRE(core::file_writer().replace_now(compiled, "invalid compiled store"));
    app::nameplates::Store store;
    store.open(scratch.path(), lua);
    finish_load(store);
    CHECK_FALSE(store.enabled());

    std::string legacy = "CRESTSTORE1\n";
    append_crest_record(legacy, "current", "CREST1\nenabled=true\nwidth=201");
    REQUIRE(core::file_writer().replace_now(compiled, legacy));
    REQUIRE(core::file_writer().replace_now(native, "invalid native store"));
    store.open({});
    store.open(scratch.path(), lua);
    finish_load(store);
    CHECK_FALSE(store.enabled());
    CHECK(store.settings().text("plate_layout") == "classic");
    CHECK(store.settings().number("width") == 142);
    CHECK(read_text_file(native) == "invalid native store");
    CHECK(read_text_file(compiled) == legacy);
}

TEST_CASE("nameplate manager settings: copying replaces the live layout and named profiles") {
    test::ScratchDir scratch("nameplate-copy");
    const auto alice = scratch.path() / "World" / "Alice";
    const auto bob = scratch.path() / "World" / "Bob";
    app::nameplates::Store source;
    source.open(alice);
    finish_load(source);
    REQUIRE(source.apply("NAMEPLATES1\nenabled=true\nplate_layout=blackglass\n"
                         "rule|4775617264|1|npc|1|1|16744448|1.25\n"
                         "rule|416c6c79|0|player|0|0|127|0.85"));
    REQUIRE(source.save_profile("Raid", "NAMEPLATES1\nwidth=175\nframe_style=glass"));
    const auto saved = read_text_file(alice / "nameplates.txt");
    REQUIRE(saved);

    app::nameplates::Store target;
    CHECK_FALSE(target.has_saved_layout(alice));
    CHECK_FALSE(target.copy_from(alice));
    target.open(bob);
    finish_load(target);
    REQUIRE(target.save_profile("Solo", "NAMEPLATES1\nplate_layout=vanguard"));
    CHECK_FALSE(target.has_saved_layout(bob));
    CHECK_FALSE(target.copy_from(bob));
    const auto revision = target.revision();

    REQUIRE(target.has_saved_layout(alice));
    REQUIRE(target.copy_from(alice));
    CHECK(target.revision() == revision + 1);
    CHECK(target.enabled());
    CHECK(target.profile_text() == source.profile_text());
    REQUIRE(target.settings().rules().size() == 2);
    CHECK(target.settings().rules()[0].name == "Guard");
    CHECK(target.settings().rules()[1].name == "Ally");
    CHECK_FALSE(target.profiles().contains("Solo"));
    REQUIRE(target.profiles().contains("Raid"));
    CHECK(target.profiles().at("Raid").number("width") == 175);
    CHECK(read_text_file(alice / "nameplates.txt") == saved);
    CHECK(read_text_file(bob / "nameplates.txt") == saved);

    target.open({});
    target.open(bob);
    finish_load(target);
    CHECK(target.enabled());
    CHECK(target.profile_text() == source.profile_text());
    REQUIRE(target.profiles().contains("Raid"));
    CHECK(target.profiles().at("Raid").number("width") == 175);

    REQUIRE(source.apply("NAMEPLATES1\nenabled=false\nwidth=190"));
    app::nameplates::Store pending;
    pending.open(bob);
    CHECK_FALSE(pending.ready());
    REQUIRE(pending.copy_from(alice));
    CHECK(pending.ready());
    finish_load(pending);
    CHECK_FALSE(pending.enabled());
    CHECK(pending.settings().number("width") == 190);
}

TEST_CASE("nameplate manager settings: copying checks the source's native and Crest stores in order") {
    test::ScratchDir scratch("nameplate-copy-legacy");
    const auto alice = scratch.path() / "World" / "Alice";
    const auto bob = scratch.path() / "World" / "Bob";
    const auto other_world = scratch.path() / "Other World" / "Alice";
    const auto native = alice / "nameplates.txt";
    const auto compiled = alice / "plugin-config" / "crest" / "crest-settings.txt";
    const auto archived = [&](std::string_view character) {
        return app::nameplates::legacy_crest_lua_path(scratch.path(), "realm.example", "World", character);
    };
    const auto lua = archived("Alice");
    const std::string old_lua = R"pickle(return { ["settings"] = { ["enabled"] = true, ["width"] = 220, }, })pickle";
    REQUIRE(core::file_writer().replace_now(lua, old_lua));

    app::nameplates::Store target;
    target.open(bob, archived("Bob"));
    finish_load(target);
    CHECK_FALSE(target.has_saved_layout(other_world));
    CHECK_FALSE(target.copy_from(other_world));
    REQUIRE(target.has_saved_layout(alice));
    REQUIRE(target.copy_from(alice));
    CHECK(target.enabled());
    CHECK(target.settings().number("width") == 220);

    std::string old_compiled = "CRESTSTORE1\n";
    append_crest_record(old_compiled, "current", "CREST1\nenabled=false\nwidth=191");
    REQUIRE(core::file_writer().replace_now(compiled, old_compiled));
    REQUIRE(target.copy_from(alice));
    CHECK_FALSE(target.enabled());
    CHECK(target.settings().number("width") == 191);

    app::nameplates::Store source;
    source.open(alice, lua);
    finish_load(source);
    REQUIRE(source.apply("NAMEPLATES1\nenabled=true\nwidth=166"));
    REQUIRE(target.copy_from(alice));
    CHECK(target.enabled());
    CHECK(target.settings().number("width") == 166);
    CHECK(read_text_file(compiled) == old_compiled);
    CHECK(read_text_file(lua) == old_lua);

    const auto revision = target.revision();
    const auto saved = read_text_file(bob / "nameplates.txt");
    REQUIRE(saved);
    REQUIRE(core::file_writer().replace_now(native, "broken native store"));
    CHECK(target.has_saved_layout(alice));
    CHECK_FALSE(target.copy_from(alice));
    CHECK(target.revision() == revision);
    CHECK(target.settings().number("width") == 166);
    CHECK(read_text_file(bob / "nameplates.txt") == saved);
}

TEST_CASE("nameplate manager settings: a missing source or failed write keeps the destination active") {
    test::ScratchDir scratch("nameplate-copy-failure");
    const auto alice = scratch.path() / "Alice";
    const auto bob = scratch.path() / "Bob";
    app::nameplates::Store source;
    source.open(alice);
    finish_load(source);
    REQUIRE(source.apply("NAMEPLATES1\nenabled=true\nwidth=180"));

    app::nameplates::Store target;
    target.open(bob);
    finish_load(target);
    REQUIRE(target.save_profile("Solo", "NAMEPLATES1\nwidth=120"));
    const auto revision = target.revision();
    const auto file = bob / "nameplates.txt";
    const auto saved = read_text_file(file);
    REQUIRE(saved);
    CHECK_FALSE(target.has_saved_layout(scratch.path() / "Missing"));
    CHECK_FALSE(target.copy_from(scratch.path() / "Missing"));
    CHECK(read_text_file(file) == saved);

    // A directory in place of the destination file forces the atomic replacement to fail.
    REQUIRE(std::filesystem::remove(file));
    REQUIRE(std::filesystem::create_directory(file));
    CHECK_FALSE(target.copy_from(alice));
    CHECK(target.revision() == revision);
    CHECK_FALSE(target.enabled());
    REQUIRE(target.profiles().contains("Solo"));
    CHECK(target.profiles().at("Solo").number("width") == 120);
}
