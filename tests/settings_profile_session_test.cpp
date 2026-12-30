#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "app/settings_profile_session.h"
#include "app/settings_profile_store.h"
#include "core/atomic_file.h"
#include "core/config.h"
#include "mock_server/harness.h"
#include "scratch_dir.h"

namespace {

using namespace hailstone;
using namespace hailstone::app;
using Action = SettingsProfilesUi::Action;
using Source = SettingsProfilesUi::Source;
using Session = SettingsProfileSession;
using Event = ProfileEvent;
using Mode = ProfileMode;
namespace fs = std::filesystem;

const std::string kMusic = "7//audio.music";
const std::string kGrass = "6//display.grass";
const std::string kSocial = "4/socials/page1button1";
const std::string kInitial = "audio.music=12\ndisplay.grass=0\nexample=keep\n";
const std::string kOther = "audio.music=71\ndisplay.grass=1\nexample=private\n";

Session::Request request(Action action, ProfileSelection ids = {}, std::string text = {}) {
    Session::Request r;
    r.action = action;
    r.ids = std::move(ids);
    r.text = std::move(text);
    return r;
}

struct Characters {
    test::ScratchDir scratch{"settings_profile_session"};
    fs::path data = fs::canonical(scratch.path());
    fs::path world = data / "servers" / "server" / "characters" / "world";
    ProfileLocation target{data, world / "Ranger", "modern"};
    ProfileLocation source{data, world / "Cleric", "modern"};
    fs::path config = target.character / "hailstone.ini";
    Session session{target};

    Characters() {
        REQUIRE(write_file_atomic(config, kInitial));
        REQUIRE(write_file_atomic(source.character / "hailstone.ini", kOther));
        REQUIRE(session.start());
        REQUIRE(session.view().characters == std::vector<std::string>{"Cleric"});
    }

    void select_character() {
        REQUIRE(session.handle(request(Action::SelectCharacter)));
        REQUIRE(session.view().source == Source::Character);
    }

    void save() {
        select_character();
        REQUIRE(session.handle(request(Action::Save, {kMusic, kGrass}, "Raid")));
        REQUIRE(session.view().source == Source::Saved);
        REQUIRE(session.view().rows.size() == 2);
    }

    void replace() {
        std::string error;
        auto profile = read_settings_profile(target.library(), "Raid", error);
        REQUIRE(profile);
        profile->fields.front().value = profile->fields.front().key == "audio.music" ? "62" : "0";
        REQUIRE(save_settings_profile(target.library(), *profile, true, error));
    }

    void check(int music, int grass) const {
        const auto text = read_text_file(config);
        REQUIRE(text);
        Config applied;
        applied.parse(*text);
        CHECK(applied.get_int("audio.music", -1) == music);
        CHECK(applied.get_int("display.grass", -1) == grass);
        CHECK(applied.get("example") == "keep");
        CHECK(read_text_file(source.character / "hailstone.ini") == kOther);
    }
};

TEST_CASE("Settings profiles: a zone command reaches the client with no settings in chat") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    std::string handler, arguments;
    rig.conn.set_client_commands([&](std::string_view command, const std::string& args) {
        handler = command;
        arguments = args;
        return true;
    });
    rig.conn.send_command("/SETTINGSPROFILES");
    CHECK(handler == "Hailstone_settingsprofiles");
    CHECK(arguments.empty());
}

TEST_CASE("Settings profiles: matching defaults leave the target and its last backup untouched") {
    Characters f;
    f.select_character();
    REQUIRE(f.session.handle(request(Action::Apply, {kMusic})));
    const auto saved = read_text_file(f.config);
    REQUIRE(f.session.handle(request(Action::Apply, {kMusic, "5//mouse.sensitivity"})));
    CHECK(f.session.changed().empty());
    CHECK(read_text_file(f.config) == saved);
    REQUIRE(f.session.handle(request(Action::Undo)));
    CHECK(read_text_file(f.config) == kInitial);
}

TEST_CASE("Settings profiles: direct and saved copies preserve unselected fields and undo across sessions") {
    Characters f;
    SUBCASE("Direct copy") { f.select_character(); }
    SUBCASE("Named subset") {
        f.save();
        Session other(f.source);
        REQUIRE(other.start());
        REQUIRE(other.handle(request(Action::SelectProfile, {}, "Raid")));
        CHECK(other.view().rows.size() == 2);
        CHECK_FALSE(other.view().can_undo);
    }
    REQUIRE(f.session.handle(request(Action::Apply, {kMusic})));
    f.check(71, 0);
    CHECK(f.session.changed() == std::vector<std::string>{"hailstone.ini"});
    Session restarted(f.target);
    REQUIRE(restarted.start());
    REQUIRE(restarted.view().can_undo);
    REQUIRE(restarted.handle(request(Action::Undo)));
    CHECK(read_text_file(f.config) == kInitial);
    CHECK_FALSE(restarted.view().can_undo);
}

TEST_CASE("Settings profiles: a shared code must be reviewed and saved before applying") {
    Characters f;
    f.save();
    REQUIRE(f.session.handle(request(Action::Share, {kMusic, kGrass})));
    const auto code = f.session.view().code;
    REQUIRE_FALSE(code.empty());
    const auto other = f.data / "second";
    const ProfileLocation recipient{other, other / "characters" / "Bard", "modern"};
    const auto config = recipient.character / "hailstone.ini";
    REQUIRE(write_file_atomic(config, kInitial));
    Session receiving(recipient);
    REQUIRE(receiving.start());
    CHECK_FALSE(receiving.handle(request(Action::PreviewCode, {}, "invalid")));
    REQUIRE(receiving.handle(request(Action::PreviewCode, {}, code)));
    CHECK(receiving.view().source == Source::Code);
    CHECK(receiving.view().rows.size() == 2);
    CHECK_FALSE(receiving.handle(request(Action::Apply, {kGrass})));
    CHECK(list_settings_profiles(recipient.library()).empty());
    REQUIRE(receiving.handle(request(Action::Save, {kMusic, kGrass}, "Shared raid")));
    CHECK(read_text_file(config) == kInitial);
    REQUIRE(receiving.handle(request(Action::Apply, {kGrass})));
    const auto text = read_text_file(config);
    REQUIRE(text);
    CHECK(text->find("display.grass=1") != std::string::npos);
    CHECK(text->find("audio.music=12") != std::string::npos);
    REQUIRE(receiving.handle(request(Action::Undo)));
    CHECK(read_text_file(config) == kInitial);
    f.check(12, 0);

    Session gamepad({other, recipient.character, "gamepad"});
    REQUIRE(gamepad.start());
    CHECK_FALSE(gamepad.handle(request(Action::PreviewCode, {}, code)));
    CHECK(gamepad.view().profiles.empty());
}

TEST_CASE("Settings profiles: apply checks the reviewed source, selected target values and field IDs") {
    Characters f;
    f.save();
    SUBCASE("Replaced saved snapshot") {
        f.replace();
        CHECK_FALSE(f.session.handle(request(Action::Apply, {kMusic})));
        CHECK_FALSE(f.session.handle(request(Action::Remove, {}, "Raid")));
    }
    SUBCASE("Selected setting edited in another window") {
        REQUIRE(write_file_atomic(f.config, "audio.music=22\ndisplay.grass=0\nexample=keep\n"));
        CHECK_FALSE(f.session.handle(request(Action::Apply, {kMusic, kGrass})));
        f.check(22, 0);
        return;
    }
    SUBCASE("Unrelated edit survives and a later edit prevents undo") {
        REQUIRE(write_file_atomic(f.config, "audio.music=12\ndisplay.grass=1\nexample=keep\n"));
        REQUIRE(f.session.handle(request(Action::Apply, {kMusic})));
        f.check(71, 1);
        REQUIRE(write_file_atomic(f.config, kInitial));
        CHECK_FALSE(f.session.handle(request(Action::Undo)));
    }
    SUBCASE("Unknown, duplicate, empty and invalid requests") {
        CHECK_FALSE(f.session.handle(request(Action::Apply, {kMusic, "6//unknown"})));
        CHECK_FALSE(f.session.handle(request(Action::Save, {kMusic, kMusic}, "Duplicate")));
        CHECK_FALSE(f.session.handle(request(Action::Share, {})));
        CHECK_FALSE(f.session.handle(request(Action::Save, {kMusic}, "../invalid")));
        CHECK_FALSE(f.session.handle(request(Action::PreviewCode, {}, "HSX.fake")));
        auto bad = request(Action::SelectCharacter);
        bad.index = 5;
        CHECK_FALSE(f.session.handle(bad));
        CHECK(f.session.view().error);
    }
    f.check(12, 0);
}

TEST_CASE("Settings profiles: plain socials require selection and never replace a Lua social") {
    Characters f;
    const auto file = f.source.character / "hotbuttons.ini";
    REQUIRE(write_file_atomic(file, "[Socials]\nPage1Button1Name=Greet\nPage1Button1Color=3\nPage1Button1Line1=/wave\n"));
    f.select_character();
    const auto& rows = f.session.view().rows;
    const auto social = std::ranges::find(rows, kSocial, &SettingsProfilesUi::Row::id);
    REQUIRE(social != rows.end());
    CHECK_FALSE(social->selected);
    CHECK_FALSE(f.session.handle(request(Action::Share, {kSocial})));
    const auto copy = request(Action::Apply, {kSocial});
    CHECK(f.session.involves_actions(copy));
    SUBCASE("A source Lua social hides its plain text") {
        REQUIRE(write_file_atomic(f.source.character / "socials" / "1.lua", "-- example"));
        f.select_character();
        CHECK(std::ranges::find(rows, kSocial, &SettingsProfilesUi::Row::id) == rows.end());
    }
    SUBCASE("A target Lua social blocks the write") {
        const auto script = f.target.character / "socials" / "1.lua";
        REQUIRE(write_file_atomic(script, "-- example"));
        CHECK_FALSE(f.session.handle(copy));
        CHECK(read_text_file(script) == "-- example");
        CHECK_FALSE(fs::exists(f.target.character / "hotbuttons.ini"));
    }
    SUBCASE("Unguarded plain social can be copied and undone") {
        REQUIRE(f.session.handle(copy));
        const auto buttons = f.target.character / "hotbuttons.ini";
        const auto text = read_text_file(buttons);
        REQUIRE(text);
        CHECK(text->find("/wave") != std::string::npos);
        REQUIRE(f.session.handle(request(Action::Undo)));
        CHECK_FALSE(fs::exists(buttons));
    }
}

TEST_CASE("Settings profiles: quick groups, test previews and event rules stay local to the character") {
    Characters f;
    f.save();
    auto group = request(Action::SaveGroup, {kMusic}, "Quiet");
    REQUIRE(f.session.handle(group));
    CHECK_FALSE(f.session.handle(group));
    auto rule = request(Action::SaveRule, {kGrass});
    rule.event = Event::JoinRaid;
    REQUIRE(f.session.handle(rule));
    CHECK_FALSE(f.session.handle(rule));
    Session local(f.target);
    REQUIRE(local.start());
    REQUIRE(local.view().preferences.groups.size() == 1);
    CHECK(local.view().preferences.groups.front().ids == ProfileSelection{kMusic});
    Session other(f.source);
    REQUIRE(other.start());
    CHECK(other.view().preferences.groups.empty());
    CHECK(other.view().preferences.rules.empty());

    REQUIRE(local.handle(request(Action::TestRule)));
    REQUIRE(local.view().prompted);
    for (const auto& row : local.view().rows) CHECK(row.selected == (row.id == kGrass));
    f.check(12, 0);
    Session ask(f.target);
    REQUIRE(ask.start(Event::JoinRaid));
    CHECK(ask.view().prompted);
    CHECK(ask.automatic().empty());
    rule.mode = Mode::Paused;
    rule.overwrite = true;
    REQUIRE(f.session.handle(rule));
    CHECK_FALSE(ask.handle(request(Action::Apply, {kGrass})));
    Session paused(f.target);
    CHECK_FALSE(paused.start(Event::JoinRaid));
    CHECK_FALSE(paused.view().error);
    CHECK_FALSE(f.session.handle(request(Action::TestRule)));
    CHECK_FALSE(local.handle(request(Action::RemoveGroup, {}, "Quiet")));
    REQUIRE(f.session.handle(request(Action::RemoveGroup, {}, "Quiet")));
    rule.action = Action::RemoveRule;
    REQUIRE(f.session.handle(rule));
    CHECK(f.session.view().preferences.rules.empty());
    f.check(12, 0);
}

TEST_CASE("Settings profiles: automatic trigger requires an approved unchanged snapshot at commit") {
    Characters f;
    f.save();
    auto rule = request(Action::SaveRule, {kMusic});
    rule.mode = Mode::Automatic;
    REQUIRE(f.session.handle(rule));
    Session login(f.target);
    REQUIRE(login.start(Event::Login));
    REQUIRE(login.automatic().size() == 1);
    CHECK(login.automatic().front().key == "audio.music");
    f.check(12, 0);
    SUBCASE("Automatic commit touches only the approved key") {
        REQUIRE(login.commit_automatic());
        f.check(71, 0);
        Session reopened(f.target);
        REQUIRE(reopened.start());
        REQUIRE(reopened.handle(request(Action::Undo)));
    }
    SUBCASE("Changing the snapshot invalidates a pending and a future trigger") {
        f.replace();
        CHECK_FALSE(login.commit_automatic());
        Session future(f.target);
        CHECK_FALSE(future.start(Event::Login));
        CHECK(future.view().error);
        CHECK_FALSE(f.session.handle(request(Action::TestRule)));
    }
    SUBCASE("Deleting the rule invalidates approval") {
        REQUIRE(f.session.handle(request(Action::RemoveRule)));
        CHECK_FALSE(login.commit_automatic());
    }
    f.check(12, 0);
}

TEST_CASE("Settings profiles: review-only settings cannot be granted automatic approval") {
    Characters f;
    REQUIRE(write_file_atomic(f.source.character / "UI.ini", "[PlayerWindow]\nXPosWindowed=240\n"));
    f.select_character();
    const ProfileSelection ids{"0/playerwindow/xposwindowed"};
    REQUIRE(f.session.handle(request(Action::Save, ids, "Position")));
    auto rule = request(Action::SaveRule, ids);
    rule.mode = Mode::Automatic;
    CHECK_FALSE(f.session.handle(rule));
    rule.mode = Mode::Ask;
    REQUIRE(f.session.handle(rule));
    Session login(f.target);
    REQUIRE(login.start(Event::Login));
    CHECK(login.view().prompted);
    CHECK(login.automatic().empty());
}

TEST_CASE("Settings profiles: login fires once and a roster re-sent after zone-in is no transition") {
    using Events = std::vector<Event>;
    using namespace std::chrono_literals;
    auto now = ProfileEvents::TimePoint{} + 1h;
    const auto wait = ProfileEvents::kRosterWait;

    // Login with a group and raid already: EQEmu sends both after the player stands in the zone.
    ProfileEvents events;
    CHECK(events.observe(false, false, now) == Events{Event::Login});
    CHECK(events.observe(true, false, now += 1s).empty());
    CHECK(events.observe(true, true, now += 1s).empty());
    CHECK(events.observe(true, true, now += wait).empty());

    // Zoning clears both and gets them again.
    events.leave_zone();
    CHECK(events.observe(false, false, now += 1s).empty());
    CHECK(events.observe(true, true, now += 2s).empty());
    CHECK(events.observe(true, true, now += wait).empty());
    CHECK(events.observe(true, false, now += 1s) == Events{Event::LeaveRaid});
    CHECK(events.observe(false, false, now += 1s) == Events{Event::LeaveGroup});
    CHECK(events.observe(true, true, now += 1s) == Events{Event::JoinGroup, Event::JoinRaid});

    // Removed during the zone change: known once the wait is over, and once only.
    events.leave_zone();
    CHECK(events.observe(false, false, now += 1s).empty());
    CHECK(events.observe(true, false, now += 1s).empty());
    CHECK(events.observe(true, false, now += wait) == Events{Event::LeaveRaid});
    CHECK(events.observe(true, false, now += 1s).empty());

    // Known to be alone: a join soon after the next zone-in counts at once.
    ProfileEvents alone;
    CHECK(alone.observe(false, false, now) == Events{Event::Login});
    CHECK(alone.observe(false, false, now += wait).empty());
    alone.leave_zone();
    CHECK(alone.observe(false, false, now += 1s).empty());
    CHECK(alone.observe(true, false, now += 1s) == Events{Event::JoinGroup});
}

} // namespace
