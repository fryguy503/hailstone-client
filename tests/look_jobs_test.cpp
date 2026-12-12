// assets/look_jobs.h: the viewer's --model-batch job list.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "assets/look_jobs.h"

using hailstone::assets::LookJob;
using hailstone::assets::parse_look_jobs;
using hailstone::assets::write_look_jobs;

TEST_CASE("look jobs: written and read back, comments with new lines and backslashes kept") {
    const std::vector<LookJob> jobs{
        {41304, "images/41304.jpg", "creaturedisplay: 41304, 70208\nmodel: Creature\\Ancient\\Ancient.m2"},
        {5448, "images/5448.jpg", ""},
    };
    const std::string text = write_look_jobs(jobs, {"race-images jobs", "two looks"});
    CHECK(text.starts_with("# race-images jobs\n# two looks\n"));
    std::vector<std::string> problems;
    const auto back = parse_look_jobs(text, &problems);
    CHECK(problems.empty());
    REQUIRE(back.size() == 2);
    CHECK(back[0].look == 41304);
    CHECK(back[0].file == "images/41304.jpg");
    CHECK(back[0].comment == jobs[0].comment);
    CHECK(back[1].look == 5448);
    CHECK(back[1].comment.empty());
}

TEST_CASE("look jobs: lines that are not jobs are left out, with why") {
    std::vector<std::string> problems;
    const auto jobs = parse_look_jobs("# a header\n"
                                      "\n"
                                      "165\timages/165.jpg\tok\r\n"
                                      "0\timages/0.jpg\n"
                                      "wolf\timages/w.jpg\n"
                                      "166\n"
                                      "167\t../outside.jpg\n"
                                      "168\t/root.jpg\n"
                                      "169\tC:\\x.jpg\n"
                                      "170\timages/170.jpg",
                                      &problems);
    REQUIRE(jobs.size() == 2);
    CHECK(jobs[0].look == 165);
    CHECK(jobs[0].comment == "ok"); // the \r of a Windows line end dropped
    CHECK(jobs[1].look == 170);     // the last line without its new line
    CHECK(jobs[1].comment.empty());
    REQUIRE(problems.size() == 6);
    CHECK(problems[0].starts_with("line 4: "));
    CHECK(problems[2] == "line 6: no file");
    CHECK(problems[3].find("inside the list's folder") != std::string::npos);
}

TEST_CASE("look jobs: an item's look is written item:<n> and read back as one") {
    using hailstone::assets::LookKind;
    std::vector<LookJob> jobs{{40266, "images/40266.jpg", "itemdbc: 40266"}, {165, "images/165.jpg", ""}};
    jobs[0].kind = LookKind::Item;
    const std::string text = write_look_jobs(jobs);
    CHECK(text.starts_with("item:40266\timages/40266.jpg\titemdbc: 40266\n165\t"));
    const auto back = parse_look_jobs(text);
    REQUIRE(back.size() == 2);
    CHECK(back[0].kind == LookKind::Item);
    CHECK(back[0].look == 40266);
    CHECK(back[1].kind == LookKind::Creature);

    std::vector<std::string> problems;
    CHECK(parse_look_jobs("item:\timages/a.jpg\nitem:0\timages/b.jpg\nitems:5\timages/c.jpg\n", &problems).empty());
    CHECK(problems.size() == 3);
}
