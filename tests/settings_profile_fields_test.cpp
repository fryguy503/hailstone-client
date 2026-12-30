#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "app/settings_profile_fields.h"
#include "audio/audio_system.h"
#include "core/atomic_file.h"
#include "core/config.h"
#include "core/ini_file.h"
#include "game/hotbuttons.h"
#include "game/keymap.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

using namespace hailstone::app;
using G = ProfileGroup;
using Fields = std::vector<ProfileField>;

bool has(const Fields& fields, const ProfileField& field) {
    return std::ranges::find(fields, field) != fields.end();
}

TEST_CASE("Settings profiles: capture only recognized character settings from their actual sources") {
    ProfileFiles files{
        {"hailstone.ini", "display.grass=1\naudio.music=33\naudio.beep=50\nmouse.sensitivity=8\n"
                          "plugins.autoload=*\nassets.folder=private\ninitial.Defaults.Log=TRUE\nsettings.cleared=abc\n"
                          "audio.soundfont=data.sf2\nwindow.x=5\nui.name=modern\nlogin.name=private\n"},
        {"options.ini", "[Defaults]\nShowBuffTimer=1\nLog=TRUE\n[Options]\nDestroy=1\nChannel00=1\n"
                        "[MailOptions]\nNewMailAudioNotification=0\nForwardingToEmailAddressInStationAccount=1\n"},
        {"chat.ini", "[Options]\nChannel00=0\nMouseActive=1\n[TextColors]\nUser_1_Red=255\nUser_1_Secret=123\n"},
        {"UI.ini", "[PlayerWindow]\nXPosWindowed=260\nNote=private\n[LayoutProfilesWindow]\nShow=0\n"
                   "[ChatManager]\nChatWindow0_TellTarget=private\nChatWindow0_Name=private\nChannelMap1=2\n"
                   "[HotButtonWnd2]\nHotbarCombatPage=3\n[ChatBubbles]\nAlpha=100\n"},
        {"ui-modern.txt", "hud.scale.PlayerWindow=1.5\nhud.pos.LayoutProfilesWindow=44,55\nhud.unlocked=1\n"
                          "items.marks=123\nchat.timestamps=24h-seconds\nplugin.script:demo.hud.size.Example=42,40\n"
                          "plugin.plugin:demo.enabled.Example=1\nplugin.plugin:demo.secret=1\n"},
        {"ui-gamepad.txt", "hud.scale.PlayerWindow=2.0\n"},
        {"unknown.ini", "[Options]\nLookSpring=1\n"},
    };
    const auto fields = capture_profile_fields(files, "modern");
    const Fields expected{
        {G::Graphics, "", "display.grass", "1"}, {G::Audio, "", "audio.music", "33"},
        {G::Alerts, "", "audio.beep", "50"}, {G::Game, "", "mouse.sensitivity", "8"},
        {G::Game, "Defaults", "ShowBuffTimer", "1"}, {G::Alerts, "MailOptions", "NewMailAudioNotification", "0"},
        {G::Chat, "Options", "Channel00", "0"}, {G::Chat, "TextColors", "User_1_Red", "255"},
        {G::Layout, "PlayerWindow", "XPosWindowed", "260"}, {G::Chat, "ChatManager", "ChannelMap1", "2"},
        {G::Layout, "HotButtonWnd2", "HotbarCombatPage", "3"}, {G::Layout, "hud", "hud.scale.PlayerWindow", "1.5"},
        {G::Chat, "hud", "chat.timestamps", "24h-seconds"},
        {G::Addons, "hud", "plugin.script:demo.hud.size.Example", "42,40"},
    };
    CHECK(fields.size() == expected.size());
    for (const auto& field : expected) {
        CAPTURE(field.key);
        CHECK(has(fields, field));
        CHECK(valid_profile_field(field, false));
        CHECK(valid_profile_field(field, true) == (field.group != G::Addons));
        CHECK(automatic_profile_field(field) == (field.section.empty() && field.group != G::Game));
        CHECK_FALSE(profile_field_label(field).empty());
    }
}

TEST_CASE("Settings profiles: Beacon preferences travel as alerts, ping bindings stay local") {
    const ProfileFiles files{
        {"options.ini", "[Hailstone]\nPingEnabled=1\nPingMute=1\nPingHideBar=0\nPingRadius=93\nPingAudience=1\n"},
        {"hailstone.ini", "KEYMAPPING_PING_WHEEL_1=34\nKEYMAPPING_PING_ALERT_2=30\n"},
    };
    const auto fields = capture_profile_fields(files, "modern");
    CHECK(fields.size() == 6);
    for (const auto& field : fields) {
        CAPTURE(field.key);
        CHECK(valid_profile_field(field, false));
        CHECK_FALSE(automatic_profile_field(field));
        CHECK(valid_profile_field(field, true) == (field.group == G::Alerts));
    }
    CHECK(has(fields, {G::Alerts, "Hailstone", "PingRadius", "93"}));
    CHECK(has(fields, {G::Keys, "", "KEYMAPPING_PING_WHEEL_1", "34"}));
    CHECK_FALSE(valid_profile_field({G::Alerts, "Hailstone", "PingRadius", "121"}, false));
    // Keep this character's preferred audience when importing another character's settings.
    CHECK_FALSE(valid_profile_field({G::Alerts, "Hailstone", "PingAudience", "1"}, false));
    CHECK_FALSE(valid_profile_field({G::Alerts, "Hailstone", "PingAudience", "1"}, true));
}

TEST_CASE("Settings profiles: defaults fill a sparse capture without inventing a target file") {
    const ProfileFiles originals{{"hailstone.ini", "display.grass=0\naudio.music=14\n"}, {"chat.ini", std::nullopt}};
    auto files = originals;
    add_profile_defaults(files);
    const auto fields = capture_profile_fields(files, "modern");
    CHECK(has(fields, {G::Graphics, "", "display.grass", "0"}));
    CHECK(has(fields, {G::Audio, "", "audio.music", "14"}));
    CHECK(has(fields, {G::Audio, "", "audio.master", std::to_string(audio::AudioSettings{}.master)}));
    CHECK(has(fields, {G::Alerts, "", "audio.beep", "100"}));
    for (const auto& field : fields) CHECK(valid_profile_field(field, true));
    CHECK(capture_profile_fields(originals, "modern").size() == 2);
    CHECK_FALSE(files.at("chat.ini").has_value());
}

TEST_CASE("Settings profiles: camera fading defaults and choices belong to Graphics") {
    ProfileFiles files{{"hailstone.ini", "camera.fade_allies=1\ncamera.fade_minimum=30\n"}};
    add_profile_defaults(files);
    const auto fields = capture_profile_fields(files, "modern");
    CHECK(has(fields, {G::Graphics, "", "camera.fade_enabled", "1"}));
    CHECK(has(fields, {G::Graphics, "", "camera.fade_equipment", "0"}));
    CHECK(has(fields, {G::Graphics, "", "camera.fade_self", "1"}));
    CHECK(has(fields, {G::Graphics, "", "camera.fade_allies", "1"}));
    CHECK(has(fields, {G::Graphics, "", "camera.fade_pets", "0"}));
    CHECK(has(fields, {G::Graphics, "", "camera.fade_minimum", "30"}));
    CHECK_FALSE(valid_profile_field({G::Graphics, "", "camera.fade_enabled", "2"}, true));
    CHECK_FALSE(valid_profile_field({G::Graphics, "", "camera.fade_minimum", "4"}, true));
    CHECK_FALSE(valid_profile_field({G::Graphics, "", "camera.fade_minimum", "81"}, true));
    CHECK_FALSE(valid_profile_field({G::Graphics, "", "camera.fade_unknown", "1"}, true));
}

TEST_CASE("Settings profiles: automatic rules only allow audio and low-risk display settings") {
    const Fields review{
        {G::Graphics, "", "display.render_scale", "100"}, {G::Graphics, "", "display.max_fps", "60"},
        {G::Graphics, "", "display.background_fps", "30"}, {G::Graphics, "", "display.shadows", "2048"},
        {G::Graphics, "", "display.lighting", "modern"}, {G::Game, "", "mouse.invert_y", "1"},
        {G::Alerts, "MailOptions", "NewMailAudioNotification", "1"},
    };
    for (const auto& field : review) {
        CAPTURE(field.key);
        CHECK(valid_profile_field(field, true));
        CHECK_FALSE(automatic_profile_field(field));
    }
    CHECK(automatic_profile_field({G::Graphics, "", "display.grass", "0"}));
    CHECK(automatic_profile_field({G::Audio, "", "audio.master", "35"}));
    CHECK(automatic_profile_field({G::Alerts, "", "audio.beep", "20"}));
}

TEST_CASE("Settings profiles: merge updates just selected fields with the same identities as preview") {
    ProfileFiles files{
        {"options.ini", "[defaults]\nshowbufftimer=0\nLog=TRUE\n"},
        {"hailstone.ini", "display.grass=1\nother=keep\n"},
        {"chat.ini", std::nullopt},
        {"UI.ini", "[PlayerWindow]\nXPosWindowed=123\nYPosWindowed=45\n[ChatManager]\nChatWindow0_Name=keep\n"},
        {"ui-modern.txt", "hud.pos.PlayerWindow=0,0\nitems.favorites=abc=3  \n"},
        {"ui-gamepad.txt", "hud.pos.PlayerWindow=10,20\n"},
    };
    const Fields selected{{G::Game, "Defaults", "ShowBuffTimer", "1"}, {G::Chat, "TextColors", "User_1_Blue", "18"},
                          {G::Graphics, "", "display.grass", "0"}, {G::Chat, "ChatManager", "ChatWindow0_FontStyle", "3"},
                          {G::Layout, "hud", "hud.pos.PlayerWindow", "-5,12"}};
    const auto before = capture_profile_fields(files, "modern");
    CHECK(profile_field_id(selected.front()) == "5/defaults/showbufftimer");
    CHECK(has(before, {G::Game, "defaults", "showbufftimer", "0"}));
    CHECK(profile_field_id({G::Game, "defaults", "showbufftimer", "0"}) == profile_field_id(selected.front()));
    CHECK(profile_field_id(selected.back()) != profile_field_id({G::Layout, "hud", "hud.pos.playerwindow", "-5,12"}));
    std::string error;
    REQUIRE(merge_profile_fields(files, "modern", selected, error));
    const auto result = capture_profile_fields(files, "modern");
    for (const auto& field : selected) {
        CAPTURE(field.key);
        CHECK(std::ranges::any_of(result, [&](const ProfileField& row) {
            return profile_field_id(row) == profile_field_id(field) && field.value == row.value;
        }));
    }
    CHECK(files.at("hailstone.ini")->find("other=keep") != std::string::npos);
    CHECK(files.at("options.ini")->find("Log=TRUE") != std::string::npos);
    CHECK(files.at("UI.ini")->find("YPosWindowed=45") != std::string::npos);
    CHECK(files.at("UI.ini")->find("ChatWindow0_Name=keep") != std::string::npos);
    CHECK(files.at("ui-modern.txt")->find("items.favorites=abc=3  \n") != std::string::npos);
    CHECK(*files.at("ui-gamepad.txt") == "hud.pos.PlayerWindow=10,20\n");
    CHECK_FALSE(files.contains("hotbuttons.ini"));
}

TEST_CASE("Settings profiles: invalid, duplicate or disguised settings reject the entire merge") {
    const ProfileFiles original{{"hailstone.ini", "display.grass=1\n"}};
    const Fields invalid{
        {G::Graphics, "", "display.grass", "1\nlogin.name=x"}, {G::Graphics, "", "display.grass", "2"},
        {G::Graphics, "", "display.bloom", "nan"}, {G::Graphics, "", "display.bloom", "1.0x"},
        {G::Graphics, "", "display.render_scale", "999999999999999999999"},
        {G::Graphics, "", "display.lighting", "unknown"}, {G::Graphics, "", "display.texture_folder", "../bad"},
        {G::Graphics, "", "display.window_mode", "windowed"}, {G::Audio, "", "audio.music", "101"},
        {G::Audio, "", "audio.music", std::string("1\0", 2)}, {G::Game, "", "audio.music", "80"},
        {G::Game, "Options", "NoSafeDrop", "1"}, {G::Game, "MailOptions", "ForwardingToEmailAddressInStationAccount", "1"},
        {G::Chat, "TextColors", "User_0_Red", "0"}, {G::Chat, "TextColors", "User_2_Green", "256"},
        {G::Chat, "ChatManager", "ChatWindow0_TellTarget", "private"}, {G::Chat, "Options", "Channel00", "-1"},
        {G::Chat, "ChatManager", "ChannelMap0", "32"}, {G::Layout, "hud", "hud.pos.PlayerWindow", "1,2,3"},
        {G::Layout, "hud", "hud.pos../Bad", "1,2"}, {G::Layout, "hud", "hud.alpha.PlayerWindow", "infinity"},
        {G::Layout, "PlayerWindow]\n[OtherWindow", "Show", "0"}, {G::Addons, "hud", "plugin.script:demo.enabled.X", "1"},
        {G::Keys, "", "KEYMAPPING_FORWARD_1", "28"}, {G::Keys, "", "KEYMAPPING_FORWARD_1", "257"},
        {G::Keys, "", "KEYMAPPING_FORWARD_1", "-1"}, {G::Keys, "", "KEYMAPPING_UNKNOWN_1", "17"},
        {G::Hotbars, "HotButtons", "Page1Button13", "E1,@-1,0000000000000000,0,"},
        {G::Hotbars, "HotButtons", "Page1Button1", "H12,@-1,0000000000000000,0,"},
        {G::Socials, "Socials", "Page1Button1", "name|1|/say first\nother=2||||"},
        {G::Socials, "Socials", "Page1Button1", "name|1|%0A||||"},
        {G::Socials, "Socials", "Page01Button1", "name|1|cmd||||"},
        {G::Count, "", "display.grass", "1"},
    };
    std::string error;
    auto files = original;
    Fields edits{{G::Graphics, "", "display.grass", "0"}, {}};
    for (const auto& bad : invalid) {
        CAPTURE(bad.key);
        CHECK_FALSE(valid_profile_field(bad, false));
        CHECK_FALSE(valid_profile_field(bad, true));
        CHECK_FALSE(automatic_profile_field(bad));
        edits.back() = bad;
        CHECK_FALSE(merge_profile_fields(files, "modern", edits, error));
        CHECK_FALSE(error.empty());
        CHECK(files == original);
    }
    edits = {{G::Game, "Defaults", "ShowBuffTimer", "1"}, {G::Game, "defaults", "SHOWBUFFTIMER", "0"}};
    CHECK_FALSE(merge_profile_fields(files, "modern", edits, error));
    edits = {{G::Layout, "hud", "hud.scale", "1.2"}};
    CHECK_FALSE(merge_profile_fields(files, "../other", edits, error));
    CHECK(files == original);
}

TEST_CASE("Settings profiles: keyboard capture respects legacy precedence and denies portable action keys") {
    ProfileFiles files{{"hailstone.ini", "KEYMAP_FORWARD=w\nKEYMAPPING_FORWARD_1=0\nKEYMAPPING_HOT1_1_1=30\n"}};
    const auto fields = capture_profile_fields(files, "modern");
    const ProfileField forward{G::Keys, "", "KEYMAPPING_FORWARD_1", "17"};
    const ProfileField hotkey{G::Keys, "", "KEYMAPPING_HOT1_1_1", "30"};
    REQUIRE(fields.size() == 2);
    CHECK(has(fields, forward));
    CHECK(has(fields, hotkey));
    CHECK(profile_field_value(forward) == "W\n17");
    CHECK(valid_profile_field(forward, true));
    CHECK_FALSE(valid_profile_field(hotkey, true));
    CHECK_FALSE(automatic_profile_field(forward));
    for (const auto* name : {"AUTORUN", "SCREENCAP", "CMD_CLIPBOARD_PASTE", "HOT1_1"}) {
        const ProfileField key{G::Keys, "", std::string("KEYMAPPING_") + name + "_1", "17"};
        CHECK_FALSE(valid_profile_field(key, true));
        CHECK_FALSE(automatic_profile_field(key));
    }
    const Fields selected{{G::Keys, "", "KEYMAPPING_FORWARD_1", "31"}};
    std::string error;
    REQUIRE(merge_profile_fields(files, "modern", selected, error));
    Config config;
    config.parse(*files.at("hailstone.ini"));
    game::KeyMap keys;
    keys.load(config);
    CHECK(keys.binding(static_cast<int>(game::KeyCommand::FORWARD), 0).to_int() == 31);
    CHECK_FALSE(config.get("KEYMAP_FORWARD").has_value());
    CHECK(config.get_int("KEYMAPPING_HOT1_1_1", 0) == 30);

    // hailstone.ini's own legacy line does not come back over the binding when the character is loaded again.
    test::ScratchDir dir("profile-legacy-key");
    const auto character = dir.path() / "hailstone.ini";
    REQUIRE(write_file_atomic(character, *files.at("hailstone.ini")));
    Config shared;
    shared.parse("KEYMAP_FORWARD=w\n");
    REQUIRE(shared.attach_character(character));
    game::KeyMap reloaded;
    reloaded.load(shared);
    CHECK(reloaded.binding(static_cast<int>(game::KeyCommand::FORWARD), 0).to_int() == 31);
}

TEST_CASE("Settings profiles: local hotbars and social commands move as intact slots and never travel by code") {
    const ProfileField alternate{G::Hotbars, "HotButtons", "Page1Button3", "E121,@-1,0000000000000000,0,"};
    CHECK(valid_profile_field(alternate, false));
    CHECK(profile_field_value(alternate).starts_with("Alternate ability 1\n"));
    CHECK(valid_profile_field({G::Hotbars, "HotButtons", "Page1Button4", "M-1,@-1,0000000000000000,5,"}, false));
    ProfileFiles files{{"hotbuttons.ini", "[HotButtons]\nPage1Button2=E12,@-1,0000000000000000,0,\n"
                                          "[Socials]\nPage2Button1Name=Greet\nPage2Button1Color=3\n"
                                          "Page2Button1Line1=/say 25%|ready  \nPage2Button1Line5=/wave\n"}};
    const auto fields = capture_profile_fields(files, "modern");
    REQUIRE(fields.size() == 2);
    for (const auto& field : fields) {
        CHECK_FALSE(valid_profile_field(field, true));
        CHECK_FALSE(automatic_profile_field(field));
        if (field.group == G::Socials) {
            CHECK(profile_social_slot(field) == 12);
            CHECK(field.value == "Greet|3|/say 25%25%7Cready  ||||/wave");
            CHECK(profile_field_value(field) == "Greet (color 3)\n1. /say 25%|ready  \n5. /wave");
        } else {
            CHECK_FALSE(profile_social_slot(field).has_value());
            CHECK(profile_field_value(field).starts_with("Social 13\n"));
        }
    }
    files["hotbuttons.ini"] = "[Socials]\nPage2Button1Name=Old\nPage2Button1Line2=/say old\n"
                              "Page1Button1Name=Stay\nPage1Button1Line1=/say keep   \n";
    std::string error;
    REQUIRE(merge_profile_fields(files, "modern", fields, error));
    IniFile ini;
    ini.parse(*files.at("hotbuttons.ini"), IniFile::ValueWhitespace::Preserve);
    game::HotButtonStore buttons;
    buttons.load(ini);
    CHECK(buttons.social(12).name == "Greet");
    CHECK(buttons.social(12).color == 3);
    CHECK(buttons.social(12).lines[0] == "/say 25%|ready  ");
    CHECK(buttons.social(12).lines[1].empty());
    CHECK(buttons.social(12).lines[4] == "/wave");
    CHECK(buttons.social(0).lines[0] == "/say keep   ");
    CHECK(buttons.at(0, 0, 1).type == game::HotButtonType::Social);
    CHECK(buttons.at(0, 0, 1).slot == 12);
}

} // namespace
