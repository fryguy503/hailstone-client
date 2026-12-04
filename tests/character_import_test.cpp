#include <doctest/doctest.h>

#include <algorithm>
#include <numeric>

#include "core/config.h"
#include "core/ini_file.h"
#include "game/character_import.h"

using namespace hailstone;
using namespace hailstone::game;

namespace {
using Kind = CharacterImportFileKind;
using Disposition = CharacterImportDisposition;

void add_missing(CharacterImportFiles& files, std::span<const CharacterImportInput> sources) {
    for (const auto& path : character_import_destinations(sources)) files.try_emplace(path, std::nullopt);
}

std::vector<std::size_t> all_rows(const CharacterImportPlan& plan) {
    std::vector<std::size_t> result(plan.rows.size());
    std::iota(result.begin(), result.end(), std::size_t{0});
    return result;
}
}

TEST_CASE("Character import copies opaque command lines and hotbar records without filtering") {
    const CharacterImportInput source{{Kind::Settings, "Varen_main.ini"},
        "\xef\xbb\xbf[Socials]\r\n"
        "Page1Button2Name=Unknown action\r\n"
        "Page1Button2Line1=  /future-command {Target} %t # text=parameter  \r\n"
        "Page1Button2Line2=\r\n"
        "[HotButtons10]\r\n"
        "Page1Button4=Z88,@4,some-guid,1000,Unresolved item\r\n"
        "[FutureSettings]\r\n"
        "OpaqueSetting=value=yes\r\n"};
    const std::span sources(&source, 1);
    CharacterImportFiles current;
    add_missing(current, sources);
    const auto plan = plan_character_import(sources, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 3);
    CHECK(plan.rows[0].label == "Social page 1, slot 2");
    CHECK(plan.rows[0].incoming.find("  /future-command {Target} %t # text=parameter  ") != std::string::npos);
    for (const auto& row : plan.rows) CHECK(row.disposition == Disposition::Add);

    std::string error;
    auto next = select_character_import(plan, current, all_rows(plan), false, error);
    REQUIRE(next);
    REQUIRE(next->size() == 1);
    const auto& text = next->at("hotbuttons.ini").value();
    CHECK(text.find("Page1Button2Line1=  /future-command {Target} %t # text=parameter  \n") != std::string::npos);
    CHECK(text.find("Page1Button2Line2=\n") != std::string::npos);
    CHECK(text.find("Page1Button4=Z88,@4,some-guid,1000,Unresolved item\n") != std::string::npos);
    CHECK(text.find("OpaqueSetting=value=yes\n") != std::string::npos);

    current["hotbuttons.ini"] = text;
    const auto repeated = plan_character_import(sources, current);
    for (const auto& row : repeated.rows) CHECK(row.disposition == Disposition::Match);
}

TEST_CASE("Character import authorizes only the selected replacements") {
    const CharacterImportInput source{{Kind::Settings, "Varen_main.ini"},
        "[Socials]\nPage1Button1Name=Replacement\nPage1Button1Line1=/future\n"
        "[HotButtons]\nPage1Button2=H0,@-1,0000000000000000,0,Spell Gem\n"
        "Page1Button3=\n"};
    const std::span sources(&source, 1);
    CharacterImportFiles current{
        {"hotbuttons.ini",
         "[Socials]\r\nPage1Button1Name=Original\r\nPage1Button1Line1=/old\r\nPage1Button1Line2=/stale\r\n"
         "[HotButtons]\r\nPage1Button3=G9,@-1,0000000000000000,0,Current\r\n"
         "; current comment\r\n[Custom]\r\nMixedCase = untouched  \r\n"},
        {"socials/1.lua", "-- scripted action\n"},
    };
    add_missing(current, sources);
    const auto plan = plan_character_import(sources, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 3);
    CHECK(plan.rows[0].disposition == Disposition::Replace);
    CHECK(plan.rows[0].current.find("Scripted social (1.lua)") != std::string::npos);
    CHECK(plan.rows[1].disposition == Disposition::Add);
    CHECK(plan.rows[2].disposition == Disposition::Replace);
    CHECK(plan.rows[2].incoming == "(empty)");

    std::string error;
    CHECK_FALSE(select_character_import(plan, current, all_rows(plan), false, error));
    CHECK_FALSE(error.empty());
    const std::size_t add_only[] = {1};
    auto added = select_character_import(plan, current, add_only, false, error);
    REQUIRE(added);
    REQUIRE(added->size() == 1);
    CHECK_FALSE(added->contains("socials/1.lua"));
    CHECK(added->at("hotbuttons.ini")->find("Page1Button1Line2=/stale\r\n") != std::string::npos);

    auto next = select_character_import(plan, current, all_rows(plan), true, error);
    REQUIRE(next);
    REQUIRE(next->size() == 2);
    CHECK_FALSE(next->at("socials/1.lua"));
    const auto& text = next->at("hotbuttons.ini").value();
    CHECK(text.find("Page1Button1Name=Replacement\r\n") != std::string::npos);
    CHECK(text.find("Page1Button1Line2=") == std::string::npos);
    CHECK(text.find("Page1Button3=\r\n") != std::string::npos);
    CHECK(text.find("; current comment\r\n[Custom]\r\nMixedCase = untouched  \r\n") != std::string::npos);

    const std::size_t invalid[] = {100};
    CHECK_FALSE(select_character_import(plan, current, invalid, true, error));
}

TEST_CASE("Character import routes supported INI settings and preserves unmatched data") {
    const CharacterImportInput sources[] = {
        {{Kind::Settings, "Varen_main.ini"},
         "[BlockedSpells]\nBlockedSpellID0=5\n[HBLoadouts]\nHBSet1.inuse=1\nHBSet1.name=Raid\nHBSet1.fileNum=7\n"
         "[MailOptions]\nNewMailAudioNotification=0\n"},
        {{Kind::Layout, "UI_Varen_main.ini"}, "[Main]\nContextMenus=0\n[PlayerWindow]\nXPosWindowed=42\n"},
        {{Kind::Trader, "BZR_Varen_main.ini"}, "[ItemToSell]\n123=3000\n"},
        {{Kind::Barter, "userdata/BART_Varen_main.ini"}, "[Barter]\nWelcome=Welcome\n"},
        {{Kind::HotbarSet, "userdata/HB_7_Varen_main.ini"}, "[HotButtons]\nPage1Button1=Future type\n"},
        {{Kind::Shared, "eqclient.ini"}, "[KeyMaps]\nkeymapping_forward_1=17\nKEYMAP_UNSUPPORTED=Q\n"
         "[Options]\nLootNoDrop=2\nPetAttacks=1\nReverseSound=0\nAnonymous=1\n[TextColors]\nUser_96_Red=41\n"
         "[Main]\nContextMenus=1\n[Defaults]\nServerFilter=1\nUseWASDDefault=FALSE\nCombatMusic=TrUe\n"
         "EnvSounds=TRUE\nSoundVolume=50\nMusic=unchanged\n"},
        {{Kind::Defaults, "defaults.ini"}, "; preserve this exact file\r\n[OldWindow]\r\nYPosWindowed=2  \r\n"},
    };
    CharacterImportFiles current{{"hailstone.ini", "# Native\nKEYMAP_FORWARD=W\nkeymapping_forward_1=42\nother=keep\n"}};
    add_missing(current, sources);
    const auto plan = plan_character_import(sources, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 23);
    const auto binding = std::ranges::find_if(plan.rows, [](const auto& row) { return row.label == "KEYMAPPING_FORWARD_1"; });
    REQUIRE(binding != plan.rows.end());
    CHECK(binding->disposition == Disposition::Replace);

    std::string error;
    auto next = select_character_import(plan, current, all_rows(plan), true, error);
    REQUIRE(next);
    auto ini = [&](const std::filesystem::path& path) {
        IniFile result;
        result.parse(next->at(path).value());
        return result;
    };
    CHECK(ini("hotbuttons.ini").get_int("BlockedSpells", "BlockedSpellID0", -1) == 5);
    CHECK(ini("hotbuttons.ini").get_string("HBLoadouts", "HBSet1.name") == "Raid");
    CHECK(ini("hotbuttons.ini").get_int("MailOptions", "NewMailAudioNotification", -1) == 0);
    CHECK(ini("options.ini").get_int("MailOptions", "NewMailAudioNotification", -1) == 0);
    CHECK(ini("options.ini").get_int("Main", "ContextMenus", -1) == 0);
    CHECK(ini("options.ini").get_int("Options", "LootNoDrop", -1) == 2);
    CHECK(ini("UI.ini").get_int("PlayerWindow", "XPosWindowed", -1) == 42);
    CHECK(ini("BZR.ini").get_int("ItemToSell", "123", -1) == 3000);
    CHECK(ini("BART.ini").get_string("Barter", "Welcome") == "Welcome");
    CHECK(ini("HB_7.ini").get_string("HotButtons", "Page1Button1") == "Future type");
    CHECK(ini("chat.ini").get_int("Options", "PetAttacks", -1) == 1);
    CHECK(ini("chat.ini").get_int("TextColors", "User_96_Red", -1) == 41);
    CHECK(ini("chat.ini").get_int("Defaults", "ServerFilter", -1) == 1);
    CHECK(ini("imported-settings/eqclient.ini").get_string("KeyMaps", "KEYMAP_UNSUPPORTED") == "Q");
    CHECK(ini("imported-settings/eqclient.ini").get_string("Main", "ContextMenus") == "1");
    CHECK(ini("imported-settings/eqclient.ini").get_string("Defaults", "SoundVolume") == "50");
    CHECK(ini("imported-settings/eqclient.ini").get_string("Defaults", "Music") == "unchanged");
    // The server's anonymous / roleplay state is the character's own: kept, never written to its options.
    CHECK(ini("imported-settings/eqclient.ini").get_string("Options", "Anonymous") == "1");
    CHECK_FALSE(ini("options.ini").get("Options", "Anonymous"));
    CHECK(next->at("imported-settings/defaults.ini") == sources[6].bytes);
    Config keys;
    keys.parse(next->at("hailstone.ini").value());
    CHECK(keys.get_int("KEYMAPPING_FORWARD_1", -1) == 17);
    CHECK(keys.get_int("keymapping_forward_1", -1) == 42);
    CHECK_FALSE(keys.get("KEYMAP_FORWARD"));
    CHECK(keys.get_string("other") == "keep");
    CHECK_FALSE(keys.get_bool("UseWASDDefault", true));
    CHECK(keys.get_bool("audio.combat_music", false));
    CHECK_FALSE(keys.get_bool("audio.reverse_sound", true));
    CHECK(keys.get_bool("audio.environment", false));
}

TEST_CASE("Character import of stock Bazaar prices preserves per-copy Trader overrides") {
    const CharacterImportInput source{{Kind::Trader, "BZR_Varen_main.ini"}, "[ItemToSell]\n5023=6000\n"};
    CharacterImportFiles current{{"BZR.ini", "[ItemToSell]\n5023=3000\n[ItemInstanceToSell]\n5023:4131=9000\n"}};
    const auto plan = plan_character_import(std::span(&source, 1), current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 1);
    std::string error;
    const auto next = select_character_import(plan, current, all_rows(plan), true, error);
    REQUIRE(next);
    IniFile prices;
    prices.parse(next->at("BZR.ini").value());
    CHECK(prices.get_int("ItemToSell", "5023", -1) == 6000);
    CHECK(prices.get_int("ItemInstanceToSell", "5023:4131", -1) == 9000);
}

TEST_CASE("Character import preserves files without native settings and bounds destination names") {
    const CharacterImportInput sources[] = {
        {{Kind::Layout, "UI_Varen_main.ini"}, "; no settings\r\n"},
        {{Kind::HotbarSet, "userdata/HB_9999999999_Varen_main.ini"}, "[HotButtons]\nPage1Button1=Preserve\n"},
        {{Kind::Settings, "Varen_main.ini"}, std::string("[Data]\ninvalid=\0binary\n", 23)},
    };
    CharacterImportFiles current;
    add_missing(current, sources);
    const auto plan = plan_character_import(sources, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 3);
    for (const auto& row : plan.rows) {
        CHECK(row.disposition == Disposition::Preserve);
        CHECK(valid_character_import_destination(row.edits.front().destination));
    }
    std::string error;
    const auto next = select_character_import(plan, current, all_rows(plan), false, error);
    REQUIRE(next);
    CHECK(next->size() == 3);
    CHECK_FALSE(next->contains("UI.ini"));
    CHECK_FALSE(next->contains("hotbuttons.ini"));
    CHECK(valid_character_import_destination("HB_0.ini"));
    CHECK(valid_character_import_destination("socials/120.lua"));
    CHECK_FALSE(valid_character_import_destination("socials/121.lua"));
    CHECK_FALSE(valid_character_import_destination("socials/01.lua"));
    CHECK_FALSE(valid_character_import_destination("socials/../1.lua"));
    CHECK_FALSE(valid_character_import_destination("../hotbuttons.ini"));
    CHECK_FALSE(valid_character_import_destination("HB_9999999999.ini"));
    CHECK_FALSE(valid_character_import_destination("imported-settings/fake.ini"));

    const CharacterImportInput too_large{{Kind::Settings, "Varen_main.ini"},
                                        std::string(kCharacterImportMaxBytes + 1, ' ')};
    CHECK_FALSE(plan_character_import(std::span(&too_large, 1), {}).error.empty());
}

TEST_CASE("Character import keeps unsupported option text and the effective duplicate key") {
    const CharacterImportInput sources[] = {
        {{Kind::Shared, "eqclient.ini"},
         "[Defaults]\nCombatMusic=legacy expression  \n[defaults]\nClientExtension=first\nclientextension=last=1\n"},
        {{Kind::Settings, "Varen_main.ini"},
         "[Custom]\nValue=first\n[custom]\nVALUE=effective\n"},
    };
    CharacterImportFiles current{{"hotbuttons.ini", "[Custom]\nValue=first original\nVALUE=original\n"}};
    add_missing(current, sources);
    const auto plan = plan_character_import(sources, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 3);
    CHECK(plan.rows[0].disposition == Disposition::Preserve);
    CHECK(plan.rows[2].disposition == Disposition::Replace);
    CHECK(plan.rows[2].incoming == "effective");
    CHECK(plan.rows[2].current == "original");
    std::string error;
    auto next = select_character_import(plan, current, all_rows(plan), true, error);
    REQUIRE(next);
    CHECK_FALSE(next->contains("hailstone.ini"));
    const auto& preserved = next->at("imported-settings/eqclient.ini").value();
    CHECK(preserved.find("CombatMusic=legacy expression  \n") != std::string::npos);
    CHECK(preserved.find("clientextension=last=1\n") != std::string::npos);
    CHECK(next->at("hotbuttons.ini") == "[Custom]\nValue=first original\nVALUE=effective\n");
}

TEST_CASE("Character import maps portable display and mouse options within native ranges") {
    const CharacterImportInput source{{Kind::Shared, "eqclient.ini"},
        "[Defaults]\nShowNamesLevel=6\nShowSpellEffects=FALSE\nMousePointerSpeedMod=10\nClipPlane=10\n"
        "[Options]\nClipPlane=20\nMouseSensitivity=5\nMouseWheelZoom=TRUE\n"};
    const std::span sources(&source, 1);
    CharacterImportFiles current{{"hailstone.ini", "display.show_names=4\n"}};
    add_missing(current, sources);
    const auto plan = plan_character_import(sources, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 7);
    CHECK(plan.rows.front().disposition == Disposition::Replace);
    std::string error;
    CHECK_FALSE(select_character_import(plan, current, all_rows(plan), false, error));
    const auto next = select_character_import(plan, current, all_rows(plan), true, error);
    REQUIRE(next);
    Config config;
    config.parse(next->at("hailstone.ini").value());
    CHECK(config.get_int("display.show_names", -1) == 6);
    CHECK_FALSE(config.get_bool("display.spell_effects", true));
    CHECK(config.get_int("mouse.pointer_speed", -1) == 10);
    CHECK(config.get_int("display.clip_plane", -1) == 20);
    // The original's 1..8 sensitivity slider is not Hailstone's 0..20 scale: kept, not mapped.
    CHECK_FALSE(config.get("mouse.sensitivity"));
    CHECK(config.get_bool("mouse.wheel_zoom", false));
    CHECK(next->at("imported-settings/eqclient.ini") == "[Defaults]\nClipPlane=10\n[Options]\nMouseSensitivity=5\n");
}

TEST_CASE("Character import keeps out-of-range display and mouse options in the preserved INI") {
    const CharacterImportInput source{{Kind::Shared, "eqclient.ini"},
        "[Defaults]\nShowNamesLevel=7\nShowSpellEffects=99\nMousePointerSpeedMod=-1\n"
        "[Options]\nClipPlane=21\nMouseSensitivity=20custom  \nMouseWheelZoom=legacy\n"};
    const std::span sources(&source, 1);
    CharacterImportFiles current;
    add_missing(current, sources);
    const auto plan = plan_character_import(sources, current);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.rows.size() == 6);
    for (const auto& row : plan.rows) CHECK(row.disposition == Disposition::Preserve);
    std::string error;
    const auto next = select_character_import(plan, current, all_rows(plan), false, error);
    REQUIRE(next);
    REQUIRE(next->size() == 1);
    const auto& preserved = next->at("imported-settings/eqclient.ini").value();
    CHECK(preserved.find("MouseSensitivity=20custom  \n") != std::string::npos);
    IniFile ini;
    ini.parse(preserved);
    CHECK(ini.get_int("Defaults", "ShowNamesLevel", -1) == 7);
    CHECK(ini.get_int("Defaults", "ShowSpellEffects", -1) == 99);
    CHECK(ini.get_int("Defaults", "MousePointerSpeedMod", 0) == -1);
    CHECK(ini.get_int("Options", "ClipPlane", -1) == 21);
    CHECK(ini.get_string("Options", "MouseWheelZoom") == "legacy");
}
