// The Options window's game options (game/client_options.h): the defaults, eqclient.ini's keys, the anonymous and
// roleplay bits sharing one key, and the ranges.
#include <doctest/doctest.h>

#include <fstream>
#include <string>

#include "assets/character.h"
#include "core/character_files.h"
#include "core/config.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "game/client_options.h"
#include "render/zone_renderer.h"
#include "scratch_dir.h"

using namespace hailstone;
using game::ClientOption;

TEST_CASE("client options: table order, names and defaults") {
    for (std::size_t i = 0; i < game::kClientOptionCount; ++i) {
        const auto& o = game::kClientOptions[i];
        CHECK(static_cast<std::size_t>(o.id) == i);
        CHECK(game::find_client_option(o.name) == o.id);
        CHECK(o.def >= o.min);
        CHECK(o.def <= o.max);
    }
    CHECK_FALSE(game::find_client_option("no_such_option").has_value());
    game::ClientOptions opts;
    CHECK(opts.get(ClientOption::FastItemDestroy) == 0); // loadOptions: Destroy 0 (confirm)
    CHECK(opts.get(ClientOption::TradeWith) == 2);       // Trade 2: everyone
    CHECK(opts.on(ClientOption::LootAllConfirm));
    CHECK(opts.on(ClientOption::RaidInviteConfirm));
    CHECK_FALSE(opts.on(ClientOption::UseTellWindows));
    // COptionsWnd::sub_00700dc0 @0x700dc0: the mail boxes from the character ini's [MailOptions], defaults
    // forwarding 0, chat notification 0, audio notification 1, confirm deletion 1 (as MailMgr_Ctor's word +0xe0
    // = 0x100: chat 0, audio 1).
    CHECK_FALSE(opts.on(ClientOption::NewMailNotify));
    CHECK(opts.on(ClientOption::NewMailSound));
    CHECK(opts.on(ClientOption::AddressBookConfirmDelete));
    // CEverQuest::loadOptions: Show3dTargetIndicator and the buff / song display bytes default on.
    CHECK(opts.on(ClientOption::ShowTargetRing));
    for (auto id : {ClientOption::ShowBuffTimer, ClientOption::ShowBuffCounters, ClientOption::ShowBuffLimitUse,
                    ClientOption::ShowSongTimer, ClientOption::ShowSongCounters, ClientOption::ShowSongLimitUse})
        CHECK(opts.on(id));
}

TEST_CASE("client options: load and store eqclient.ini keys") {
    IniFile ini;
    ini.set_int("Options", "Destroy", 1);
    ini.set_int("Options", "Anonymous", 3);
    ini.set_int("Options", "NoSafeDrop", 5); // neither 0 nor 1: never
    ini.set_int("Defaults", "AllowAutoDuck", 0);
    ini.set_int("Main", "UseTellWindows", 1);
    game::ClientOptions opts;
    opts.load(ini);
    CHECK(opts.on(ClientOption::FastItemDestroy));
    CHECK(opts.on(ClientOption::Anonymous));
    CHECK(opts.on(ClientOption::Roleplaying));
    CHECK(opts.get(ClientOption::FastDrop) == -1);
    CHECK_FALSE(opts.on(ClientOption::AllowAutoDuck));
    CHECK(opts.on(ClientOption::UseTellWindows));

    opts.set(ClientOption::Anonymous, 0);
    IniFile out;
    opts.store(ClientOption::Anonymous, out);
    CHECK(out.get_int("Options", "Anonymous", -1) == 2); // the roleplay bit stays
    CHECK(opts.set(ClientOption::TradeWith, 9) == 2);    // clamped
    opts.store(ClientOption::TradeWith, out);
    CHECK(out.get_int("Options", "Trade", -1) == 2);
}

TEST_CASE("client options: the input options' defaults and ReadClientINIBool's reading") {
    game::ClientOptions opts;
    // CEverQuest::loadOptions @0x544be0: PetOwnerNames 1, LookSpring 0, MouseActive 1, MouseTurnZoom 1,
    // MouseRightHanded 1 (ReadClientINIBool), LeftClickTargetHelp / AllowAutoDuck / AllowAutoStand 1, ClickThroughMask
    // 0; CDisplay::InitNewUI: ContextMenus 1.
    CHECK(opts.on(ClientOption::PetOwnerNames));
    CHECK_FALSE(opts.on(ClientOption::LookSpring));
    CHECK(opts.on(ClientOption::MouseLook));
    CHECK(opts.on(ClientOption::MouseTurnZoom));
    CHECK(opts.on(ClientOption::MouseRightHanded));
    CHECK(opts.on(ClientOption::LeftClickTargetHelp));
    CHECK(opts.on(ClientOption::AllowAutoDuck));
    CHECK(opts.on(ClientOption::AllowAutoStand));
    CHECK(opts.on(ClientOption::ContextMenus));
    CHECK(opts.get(ClientOption::ClickThroughMask) == 0);

    IniFile ini;
    ini.set("Defaults", "LeftClickTargetHelp", "FALSE");
    ini.set("Defaults", "AllowAutoDuck", "false");
    ini.set("Defaults", "AllowAutoStand", "TRUE");
    ini.set("Options", "MouseRightHanded", "0");
    ini.set("Main", "ContextMenus", "");
    ini.set("Options", "ClickThroughMask", "9"); // atoi into the byte: kept whole
    opts.load(ini);
    CHECK_FALSE(opts.on(ClientOption::LeftClickTargetHelp));
    CHECK_FALSE(opts.on(ClientOption::AllowAutoDuck));
    CHECK(opts.on(ClientOption::AllowAutoStand));
    CHECK_FALSE(opts.on(ClientOption::MouseRightHanded));
    CHECK(opts.on(ClientOption::ContextMenus)); // empty: on
    CHECK(opts.get(ClientOption::ClickThroughMask) == 9);
}

TEST_CASE("client options: the context menus' test and the pet window's PopupOnPet") {
    CHECK(game::context_menus_open(true, false));
    CHECK_FALSE(game::context_menus_open(false, false));
    CHECK_FALSE(game::context_menus_open(true, true)); // dead or knocked out

    CHECK(game::pet_window_popup_setting(std::nullopt));
    CHECK(game::pet_window_popup_setting(std::string("TRUE")));
    CHECK_FALSE(game::pet_window_popup_setting(std::string("0")));
    CHECK_FALSE(game::pet_window_popup_setting(std::string("False")));

    bool had = false;
    CHECK_FALSE(game::pet_window_refresh(had, false, true)); // no change
    CHECK(game::pet_window_refresh(had, true, true));        // a pet came: show
    CHECK(had);
    CHECK_FALSE(game::pet_window_refresh(had, true, true));
    CHECK(game::pet_window_refresh(had, false, true));       // it went: hide
    CHECK_FALSE(game::pet_window_refresh(had, true, false)); // PopupOnPet off: the window stays as it is
    CHECK(had);
}

TEST_CASE("client options: seed once from the base folder and keep edits across characters and restarts") {
    test::ScratchDir base("seed_base"), overlay("seed_overlay"), data("seed_data");
    const auto path = data.path() / "hailstone.ini";
    const auto source = base.path() / "EQClient.ini";
    std::ofstream(source) << "[Defaults]\nUseLuclinElementals=FALSE\nUseLuclinHumanMale=FALSE\n"
                            "MultiPassLighting=TRUE\nActorParticleOpacity=0.35\nSpellParticleDensity=0.7\n"
                            "InspectOthers=FALSE\nChatKeepAlive=1\nDefaultChannel=2\nServerFilter=1\n"
                            "CombatMusic=FALSE\nUnrelated=skip-me\n[Options]\nSwarmPetDeath=1\n"
                            "ClipPlane=17\n[KeyMaps]\nkeymapping_forward_1=17\n"
                            "[TextColors]\nUser_153_Red=42\nOther=skip-me\n";
    std::ofstream(overlay.path() / "eqclient.ini") << "[Defaults]\nUseLuclinHumanMale=TRUE\n";
    std::ofstream(base.path() / "globalhum_chr.s3d") << "fixture";
    GameDir game(base.path(), overlay.path());
    Config config;
    config.set_int("display.clip_plane", 10);
    REQUIRE(game::seed_client_defaults(game, config, true));
    CHECK(config.get_int("display.clip_plane", 0) == 10);
    CHECK_FALSE(config.get_bool("audio.combat_music", true));
    CHECK(config.get_int("KEYMAPPING_FORWARD_1", 0) == 17);
    CHECK(config.to_string().find("skip-me") == std::string::npos);
    CHECK(assets::luclin_character_archives(game).empty());
    CHECK(render::zone_render_options(game).multipass_lighting);
    CHECK(game::startup_option(config, "UseLuclinElementals") == 0);
    CHECK(game::startup_option(config, "UseLuclinVahShirFemale") == 1);
    CHECK(game::startup_option(config, "ActorParticleOpacity") == 35);
    CHECK(game::startup_option(config, "ChatKeepAlive") == 1);
    CHECK(game::startup_option(config, "DefaultChannel") == 2);
    CHECK_FALSE(game::set_startup_option(config, "DefaultChannel", 7));
    CHECK_FALSE(game::set_startup_option(config, "UseLuclinUnknownMale", 1));
    REQUIRE(config.attach_character(data.path() / "one.ini"));
    REQUIRE(game::set_startup_option(config, "UseLuclinHumanMale", 1));
    REQUIRE(game::set_startup_option(config, "MultiPassLighting", 0));
    REQUIRE(game::set_startup_option(config, "DefaultChannel", 15));
    REQUIRE(game::set_startup_option(config, "ActorParticleOpacity", 56));
    REQUIRE(game::set_startup_option(config, "SpellParticleOpacity", 110));
    CHECK_FALSE(config.character_has("initial.Defaults.UseLuclinHumanMale"));
    REQUIRE(config.save_now(path));
    CHECK(assets::luclin_character_archives(game).empty()); // active loaders keep the same set until restart
    std::ofstream(source) << "[Defaults]\nUseLuclinHumanMale=FALSE\nInspectOthers=TRUE\n";
    Config next;
    REQUIRE(next.load(path));
    GameDir restarted(base.path());
    CHECK_FALSE(game::seed_client_defaults(restarted, next));
    CHECK_FALSE(render::zone_render_options(restarted).multipass_lighting);
    CHECK(assets::luclin_character_archives(restarted).size() == 1);
    CHECK(game::startup_option(next, "ActorParticleOpacity") == 56);
    CHECK(game::startup_option(next, "SpellParticleOpacity") == 100);
    CHECK(game::startup_option(next, "DefaultChannel") == 15);
    CHECK(restarted.client_defaults().get_string("Defaults", "SpellParticleDensity") == "0.7");
    auto chat = load_chat_settings(restarted, {});
    CHECK(chat.get_int("Defaults", "ServerFilter", 0) == 1);
    CHECK(chat.get_int("Options", "SwarmPetDeath", 0) == 1);
    CHECK(chat.get_int("TextColors", "User_153_Red", 0) == 42);
    std::ofstream(data.path() / "options.ini") << "[Defaults]\nInspectOthers=TRUE\n";
    game::ClientOptions options;
    options.load(load_option_settings(restarted, data.path() / "options.ini"));
    CHECK(options.on(ClientOption::InspectOthers));
    restarted.set_base(overlay.path());
    options.load(load_option_settings(restarted, {}));
    CHECK_FALSE(options.on(ClientOption::InspectOthers));
}

TEST_CASE("client options: absent source completes setup only after selecting a folder") {
    test::ScratchDir base("seed_empty");
    GameDir game;
    Config config;
    CHECK_FALSE(game::seed_client_defaults(game, config));
    game.set_base(base.path());
    REQUIRE(game::seed_client_defaults(game, config));
    std::ofstream(base.path() / "eqclient.ini") << "[Defaults]\nUseLuclinElementals=FALSE\n[KeyMaps]\nKEYMAPPING_FORWARD_1=18\n";
    game.rescan();
    CHECK_FALSE(game::seed_client_defaults(game, config));
    CHECK(game::startup_option(config, "UseLuclinElementals") == 1);
    Config upgraded;
    REQUIRE(game::seed_client_defaults(game, upgraded));
    CHECK(game::startup_option(upgraded, "UseLuclinElementals") == 0);
    CHECK_FALSE(upgraded.get("KEYMAPPING_FORWARD_1"));
}
