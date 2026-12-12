// assets/m2/spell_images.h: m2spells --images: one picture a look's drawn models, its comment, the jobs and the page.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "assets/m2/spell_images.h"

using namespace hailstone::assets;

namespace {

SpellModel model(std::string name, SpellPoint point, float scale = 1.0f) {
    SpellModel m;
    m.m2model = std::move(name);
    m.point = point;
    m.scale = scale;
    return m;
}

SpellLookEntry entry(std::int32_t visual, std::string spell, std::vector<std::int32_t> ids) {
    SpellLookEntry e;
    e.visual = visual;
    e.spells = {{std::move(spell), std::move(ids)}};
    return e;
}

} // namespace

TEST_CASE("spell images: one picture a look's drawn models, whatever its sounds; looks drawing nothing left out") {
    SpellLookEntry frost = entry(13, "Frostbolt", {116, 205, 837, 7322, 8406});
    frost.look.kit(SpellKit::Precast).models = {model("Spells\\Ice_Precast_Low_Hand.m2", SpellPoint::LeftHand),
                                                model("Spells\\Ice_Precast_Low_Hand.m2", SpellPoint::RightHand)};
    frost.look.kit(SpellKit::Impact).models = {model("Spells\\Frost_Impact_Chest.m2", SpellPoint::Chest, 0.5f)};
    frost.look.kit(SpellKit::Missile).models = {model("Spells\\Frostbolt.m2", SpellPoint::Base)};
    frost.look.kit(SpellKit::Precast).sound = {{"Sound\\Spells\\PreCastFrost.wav", 1}};
    SpellLookEntry same = frost; // another look, the same models (another sound): the same picture
    same.visual = 812;
    same.spells = {{"Frost Blast", {14105}}};
    same.look.kit(SpellKit::Precast).sound = {{"Sound\\Spells\\Other.wav", 1}};
    SpellLookEntry sound_only = entry(20, "Silence", {15487});
    sound_only.look.kit(SpellKit::Cast).sound = {{"Sound\\Spells\\Hush.wav", 1}};
    SpellLookEntry channel_only = entry(21, "Drain", {689});
    channel_only.look.kit(SpellKit::Channel).models = {model("Spells\\Drain.m2", SpellPoint::Chest)};
    SpellLookEntry arcane = entry(5, "Arcane Missiles", {5143});
    arcane.look.kit(SpellKit::State).models = {model("fileid\\166000.m2", SpellPoint::Head)};

    const auto images = spell_images({frost, sound_only, same, channel_only, arcane});
    REQUIRE(images.size() == 2);
    CHECK(images[0].file == "images/5.jpg"); // Arcane before Frostbolt, by the first spell's name
    CHECK(images[1].rows.size() == 2);
    CHECK(images[1].file == "images/13.jpg");

    const std::string comment = spell_image_comment(images[1]);
    CHECK(comment.starts_with("spell_visual: 13, 812\nspells: Frostbolt (116, 205, 837, 7322, ...)\n"
                              "precast: Spells\\Ice_Precast_Low_Hand.m2 (lefthand, righthand)\n"
                              "missile: Spells\\Frostbolt.m2 (base)\n"
                              "impact: Spells\\Frost_Impact_Chest.m2 (chest scale 0.5)\n"));
    CHECK(comment.find("sound") == std::string::npos);

    const ListedNames names{{166000, "spells/arcane_state_head.m2"}};
    CHECK(spell_image_comment(images[0], &names).find("state: fileid\\166000.m2 (spells/arcane_state_head.m2) (head)") !=
          std::string::npos);

    const auto jobs = spell_image_jobs(images, &names);
    REQUIRE(jobs.size() == 2);
    CHECK(jobs[1].kind == LookKind::Spell);
    CHECK(jobs[1].look == 13);
    const auto back = parse_look_jobs(write_look_jobs(jobs));
    REQUIRE(back.size() == 2);
    CHECK(back[1].kind == LookKind::Spell);
    CHECK(write_look_jobs(jobs).find("spell:13\timages/13.jpg\t") != std::string::npos);
}

TEST_CASE("spell images: the index page by the first spell's initial, escaped") {
    SpellLookEntry a = entry(13, "Frost<bolt>", {116});
    a.look.kit(SpellKit::Impact).models = {model("Spells\\Frost.m2", SpellPoint::Chest)};
    SpellLookEntry b = entry(7, "", {9});
    b.look.kit(SpellKit::Cast).models = {model("Spells\\Plain.m2", SpellPoint::Base)};
    const std::string page = spell_images_index(spell_images({a, b}));
    CHECK(page.find("<title>Spell images</title>") != std::string::npos);
    CHECK(page.find("<h2>F</h2>") != std::string::npos);
    CHECK(page.find("<h2>No name</h2>") != std::string::npos);
    CHECK(page.find("Frost&lt;bolt&gt;") != std::string::npos);
    CHECK(page.find("Frost<bolt>") == std::string::npos);
    CHECK(page.find("src=\"images/13.jpg\"") != std::string::npos);
}

TEST_CASE("spell images: only the looks some given spell uses") {
    SpellLookEntry a = entry(13, "Frostbolt", {116, 205});
    SpellLookEntry b = entry(67, "Boss Bolt", {5000});
    b.spells.push_back({"Fireball", {133}});
    SpellLookEntry c = entry(80, "Boss Nova", {5001});
    const auto kept = looks_of_spells({a, b, c}, {205, 133});
    REQUIRE(kept.size() == 2);
    CHECK(kept[0].visual == 13);
    CHECK(kept[1].visual == 67); // one of its spells is wanted
    CHECK(looks_of_spells({a, b, c}, {}).empty());
}
