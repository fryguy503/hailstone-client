// assets/m2/item_images.h: m2items --images: one picture a model and texture, its comment, the jobs and the index page.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "assets/m2/images_page.h"
#include "assets/m2/item_images.h"

using namespace hailstone::assets;

namespace {

ItemDbcEntry row(std::int32_t itemdbc, std::uint32_t item_class, std::uint32_t subclass, std::string model,
                 std::string texture = {}, std::int32_t display = 0) {
    ItemDbcEntry e;
    e.itemdbc = itemdbc;
    e.item_class = item_class;
    e.subclass = subclass;
    e.display = display ? display : itemdbc + 100000;
    e.look.m2model = std::move(model);
    e.look.m2texture = std::move(texture);
    return e;
}

} // namespace

TEST_CASE("item images: one picture a model and texture, by kind of item, named for its first row") {
    const char* const sword = "Item\\ObjectComponents\\Weapon\\Sword_1H_A.m2";
    std::vector<ItemDbcEntry> rows{
        row(25, 2, 7, sword, "Item\\ObjectComponents\\Weapon\\Sword_1H_A.blp"),
        row(40266, 4, 6, "fileid\\143052.m2"),
        row(35, 2, 7, sword, "Item\\ObjectComponents\\Weapon\\SWORD_1H_A.BLP", 7), // the same, in another case
        row(36, 2, 7, sword, "Item\\ObjectComponents\\Weapon\\Sword_1H_B.blp"),    // another texture
        row(17, 2, 1, "Item\\ObjectComponents\\Weapon\\Axe_2H_A.m2"),
        row(50, 2, 7, ""), // no model: nothing to draw
    };
    rows[2].look.effects[0].m2model = "Spells\\Glow.m2";
    rows[1].look.effects[1].m2model = "none";

    const auto images = item_images(rows);
    REQUIRE(images.size() == 4);
    CHECK(images[0].rows.front().itemdbc == 17); // two-handed axes (subclass 1) before swords (7)
    CHECK(images[1].rows.size() == 2);
    CHECK(images[1].file == "images/25.jpg");
    CHECK(images[2].rows.front().itemdbc == 36);
    CHECK(images[3].file == "images/40266.jpg"); // armour after weapons

    const std::string comment = item_image_comment(images[1]);
    CHECK(comment.starts_with("itemdbc: 25, 35\nmodel: Item\\ObjectComponents\\Weapon\\Sword_1H_A.m2\n"
                              "texture: Item\\ObjectComponents\\Weapon\\Sword_1H_A.blp\ndisplay: 100025, 7\n"
                              "kind: One-handed swords\nglows (not drawn): Spells\\Glow.m2\n"));
    const std::string shield = item_image_comment(images[3]);
    CHECK(shield.find("texture") == std::string::npos);
    CHECK(shield.find("glows") == std::string::npos); // "none" is no glow
    CHECK(shield.find("kind: Shields\n") != std::string::npos);

    const ListedNames names{{143052, "item/objectcomponents/shield/shield_a.m2"}};
    CHECK(item_image_comment(images[3], &names).find("model: fileid\\143052.m2 (item/objectcomponents/shield/shield_a.m2)") !=
          std::string::npos);

    const auto jobs = item_image_jobs(images, &names);
    REQUIRE(jobs.size() == 4);
    CHECK(jobs[3].kind == LookKind::Item);
    CHECK(jobs[3].look == 40266);
    const auto back = parse_look_jobs(write_look_jobs(jobs));
    REQUIRE(back.size() == 4);
    CHECK(back[3].kind == LookKind::Item);
    CHECK(back[3].comment == jobs[3].comment);

    CHECK(item_kind_name(2, 15) == "Daggers");
    CHECK(item_kind_name(4, 0) == "Held in the off hand");
    CHECK(item_kind_name(9, 2) == "Class 9, subclass 2");
}

TEST_CASE("item images: the index page heads each kind of item, escaped, and finds listed names") {
    std::vector<ItemDbcEntry> rows{row(25, 2, 7, "Item\\Sword<A>.m2"), row(40266, 4, 6, "fileid\\143052.m2")};
    const ListedNames names{{143052, "item/objectcomponents/shield/shield_a.m2"}};
    const std::string page = item_images_index(item_images(rows), &names);
    CHECK(page.starts_with("<!doctype html>"));
    CHECK(page.find("<title>Item images</title>") != std::string::npos);
    CHECK(page.find("<h2>One-handed swords</h2>") != std::string::npos);
    CHECK(page.find("<h2>Shields</h2>") != std::string::npos);
    CHECK(page.find("src=\"images/40266.jpg\"") != std::string::npos);
    CHECK(page.find("Item\\Sword&lt;A&gt;.m2") != std::string::npos);
    CHECK(page.find("Sword<A>") == std::string::npos);
    CHECK(page.find("shield_a.m2") != std::string::npos);
    CHECK(page.find("id=\"zoom-next\"") != std::string::npos);
    // A box a kind of item, with its count, and the sections tied to them.
    CHECK(page.find("id=\"kinds-all\"") != std::string::npos);
    CHECK(page.find("<input type=\"checkbox\" value=\"0\" checked>One-handed swords <span>1</span>") !=
          std::string::npos);
    CHECK(page.find("<input type=\"checkbox\" value=\"1\" checked>Shields <span>1</span>") != std::string::npos);
    CHECK(page.find("<section data-kind=\"1\">\n<h2>Shields</h2>") != std::string::npos);
}

TEST_CASE("images page: kind boxes only when asked for, one a heading, counting its sections' pictures") {
    const std::vector<ImageSection> sections{{"Daggers", {{"images/1.jpg", "itemdbc 1", {}, "1"}}},
                                             {"Bows", {{"images/2.jpg", "itemdbc 2", {}, "2"}}},
                                             {"Daggers", {{"images/3.jpg", "itemdbc 3", {}, "3"}}},
                                             {"Empty", {}}};
    const std::string plain = images_page("Pictures", "Find", sections);
    CHECK(plain.find("id=\"kinds\"") == std::string::npos);
    CHECK(plain.find("<section data-kind=\"2\">") == std::string::npos); // the third section is Daggers' again
    CHECK(plain.find("<section data-kind=\"0\">\n<h2>Daggers</h2>") != std::string::npos);
    const std::string boxed = images_page("Pictures", "Find", sections, true);
    CHECK(boxed.find("checked>Daggers <span>2</span>") != std::string::npos);
    CHECK(boxed.find("checked>Bows <span>1</span>") != std::string::npos);
    CHECK(boxed.find("checked>Empty") == std::string::npos); // no pictures, no box
}
