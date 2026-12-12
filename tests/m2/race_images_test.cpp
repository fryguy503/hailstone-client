// assets/m2/race_images.h: m2races --images: one picture a look, its comment, the jobs and the index page.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "assets/m2/race_images.h"

using namespace hailstone::assets;

namespace {

CreatureLook row(std::int32_t display, std::string model, float scale, std::string skin1, std::string skin2 = {},
                 std::string skin3 = {}, std::uint32_t geosets = 0) {
    CreatureLook l;
    l.display = display;
    l.model = std::move(model);
    l.scale = scale;
    l.skins = {std::move(skin1), std::move(skin2), std::move(skin3)};
    l.geosets = geosets;
    return l;
}

const char* const kCat = "Creature\\Cat\\Cat.m2";
const char* const kAncient = "Creature\\Ancient\\Ancient.m2";

std::vector<std::int32_t> firsts(const std::vector<RaceImage>& images) {
    std::vector<std::int32_t> out;
    for (const RaceImage& i : images) out.push_back(i.rows.front().display);
    return out;
}

} // namespace

TEST_CASE("race images: one picture a model, skins and geosets; another scale is the same picture") {
    // The cats of a 3.3.5 folder: White at two scales and MaineCoon at two, one picture each.
    std::vector<CreatureLook> rows{
        row(5448, kCat, 0.5f, "Creature\\Cat\\MaineCoon.blp"),  row(5554, kCat, 0.5f, "Creature\\Cat\\OrangeTabby.blp"),
        row(9989, kCat, 0.35f, "Creature\\Cat\\White.blp"),     row(9990, kCat, 0.5f, "Creature\\Cat\\White.blp"),
        row(18515, kCat, 1.0f, "Creature\\Cat\\MAINECOON.BLP"), row(16622, kCat, 0.75f, "Creature\\Cat\\Birman.blp"),
        row(26055, kCat, 0.75f, "Creature\\Cat\\Birman.blp"),   row(5585, kCat, 0.5f, "Creature\\Cat\\Birman.blp"),
    };
    // An ancient's three skins worn together: one look whatever its scale; other geosets another.
    for (const auto& [display, scale] : {std::pair{41304, 1.0f}, {70208, 1.0f}, {41305, 4.0f}, {41837, 11.0f}})
        rows.push_back(row(display, kAncient, scale, "588767.blp", "588769.blp", "588768.blp"));
    rows.push_back(row(41900, kAncient, 1.0f, "588767.blp", "588769.blp", "588768.blp", 0x10));
    // A player race's NPCs are left out: by its model's folder (a 3.3.5 archive's), or, a CASC install naming its
    // models by number, by the CreatureDisplayInfoExtra row that dresses it (a bare one draws as its eyes' glow).
    rows.push_back(row(30000, "Character\\Human\\Male\\HumanMale.m2", 1.0f, ""));
    CreatureLook guard = row(176, "fileid\\1000764.m2", 1.0f, "");
    guard.extended = 41;
    rows.push_back(guard);
    // And a row of that model that names no such row: its model is a player race's all the same.
    rows.push_back(row(302, "FILEID\\1000764.m2", 1.0f, ""));

    const auto images = race_images(rows);
    // By model name (Ancient before Cat), each model's looks in the order of their first rows.
    CHECK(firsts(images) == std::vector<std::int32_t>{41304, 41900, 5448, 5554, 9989, 16622});
    CHECK(images[0].file == "images/41304.jpg");
    std::vector<std::int32_t> ancient;
    for (const CreatureLook& l : images[0].rows) ancient.push_back(l.display);
    CHECK(ancient == std::vector<std::int32_t>{41304, 70208, 41305, 41837});
    CHECK(images[2].rows.size() == 2); // MaineCoon, its skin in another case
    CHECK(images[4].rows.size() == 2); // White
    CHECK(images[5].rows.size() == 3); // Birman

    const std::string comment = race_image_comment(images[0]);
    CHECK(comment.starts_with("creaturedisplay: 41304, 70208, 41305, 41837\n"
                              "model: Creature\\Ancient\\Ancient.m2\n"
                              "scale: 1.00, 4.00, 11.00\n"
                              "skins: 588767, 588769, 588768\n"));
    CHECK(comment.find("geosets") == std::string::npos);
    CHECK(race_image_comment(images[1]).find("geosets: 0x10\n") != std::string::npos);

    // A newer client's rows: their picked variants tell looks apart, and show as geoset numbers.
    CreatureLook legs103 = row(86043, kAncient, 1.0f, "a.blp"), legs109 = legs103, again = legs103;
    legs103.geoset_ids = {103, 203};
    legs109.display = 86044;
    legs109.geoset_ids = {109, 304};
    again.display = 86045;
    again.scale = 2.0f;
    again.geoset_ids = {103, 203};
    const auto newer = race_images({legs103, legs109, again});
    REQUIRE(newer.size() == 2);
    CHECK(newer[0].rows.size() == 2);
    CHECK(race_image_comment(newer[0]).find("geosets: 103 203\n") != std::string::npos);

    const auto jobs = race_image_jobs(images);
    REQUIRE(jobs.size() == images.size());
    CHECK(jobs[0].look == 41304);
    CHECK(jobs[0].file == "images/41304.jpg");
    CHECK(jobs[0].comment == comment);
    // The job list reads back as written.
    CHECK(parse_look_jobs(write_look_jobs(jobs)).size() == jobs.size());
}

TEST_CASE("race images: the index page shows each picture under its model, escaped, with a search") {
    const auto images = race_images({row(165, "Creature\\Wolf\\Wolf.m2", 1.0f, "Creature\\Wolf\\Wolf<Grey>.blp"),
                                     row(166, "Creature\\Wolf\\Wolf.m2", 1.0f, "Creature\\Wolf\\WolfBlack.blp")});
    const std::string page = race_images_index(images);
    CHECK(page.starts_with("<!doctype html>"));
    CHECK(page.find("<h2>Creature\\Wolf\\Wolf.m2</h2>") != std::string::npos);
    CHECK(page.find("src=\"images/165.jpg\"") != std::string::npos);
    CHECK(page.find("src=\"images/166.jpg\"") != std::string::npos);
    CHECK(page.find("skins Wolf&lt;Grey&gt;") != std::string::npos);
    CHECK(page.find("Wolf<Grey>") == std::string::npos);
    CHECK(page.find("id=\"find\"") != std::string::npos);
    // A click shows a picture large (the zoom view), with its caption and the model's name.
    CHECK(page.find("id=\"zoom\"") != std::string::npos);
    CHECK(page.find("addEventListener('click', () => show(card))") != std::string::npos);
    CHECK(page.find("id=\"zoom-prev\"") != std::string::npos); // the arrows beside it
    CHECK(page.find("id=\"zoom-next\"") != std::string::npos);
    // One section for the model's two looks.
    std::size_t sections = 0;
    for (std::size_t at = page.find("<section "); at != std::string::npos; at = page.find("<section ", at + 1))
        ++sections;
    CHECK(sections == 1);
}

TEST_CASE("race images: a listfile's names for files named by number, in the comment and the index page") {
    CreatureLook l = row(86043, "fileid\\1339502.m2", 1.0f, "fileid\\1352638.blp", "fileid\\1339537.blp");
    const auto images = race_images({l});
    REQUIRE(images.size() == 1);
    const ListedNames names{{1339502, "creature/felorc/felorc_male.m2"}, {1352638, "creature/felorc/felorcskin_a.blp"}};
    CHECK(listed_name(&names, "fileid\\1339502.m2") == "creature/felorc/felorc_male.m2");
    CHECK(listed_name(&names, "FileID/1352638.blp") == "creature/felorc/felorcskin_a.blp");
    CHECK(listed_name(&names, "fileid\\999.blp").empty());          // not listed
    CHECK(listed_name(&names, "Creature\\Wolf\\Wolf.m2").empty()); // named already
    CHECK(listed_name(nullptr, "fileid\\1339502.m2").empty());

    // The listed name after the number; a skin the listfile lacks stays a number alone.
    const std::string comment = race_image_comment(images[0], &names);
    CHECK(comment.find("model: fileid\\1339502.m2 (creature/felorc/felorc_male.m2)\n") != std::string::npos);
    CHECK(comment.find("skins: 1352638 (felorcskin_a), 1339537\n") != std::string::npos);
    // Without names, as before.
    CHECK(race_image_comment(images[0]).find("model: fileid\\1339502.m2\n") != std::string::npos);
    CHECK(race_image_jobs(images, &names)[0].comment == comment);

    // The index page shows the name and finds it.
    const std::string page = race_images_index(images, &names);
    CHECK(page.find("<h2>fileid\\1339502.m2 (creature/felorc/felorc_male.m2)</h2>") != std::string::npos);
    CHECK(page.find("data-find=\"fileid\\1339502.m2 (creature/felorc/felorc_male.m2) 86043") != std::string::npos);
}
