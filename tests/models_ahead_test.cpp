// assets/models_ahead.h: the list of the models a zone's spawns wore. Building them is in character_share_test.cpp.
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "assets/models_ahead.h"

using namespace hailstone::assets;

TEST_CASE("model list: written and read back") {
    const std::vector<ListedModel> list{{"HUM", 0}, {"T05", 0}, {"PHX", 2}};
    CHECK(model_list_text(list) == "models 1\nHUM 0\nT05 0\nPHX 2\n");
    CHECK(parse_model_list(model_list_text(list)) == list);
    CHECK(parse_model_list(model_list_text({})).empty());
}

TEST_CASE("model list: a file that is not one is ignored whole") {
    for (const char* bad : {"", "models 2\nHUM 0\n", "HUM 0\n", "models 1\nHUM 0", "models 1\nHUM\n",
                            "models 1\nHUM x\n", "models 1\nHUM -1\n", "models 1\nHUM 0 \n", "models 1\nHUM 3\n",
                            "models 1\nHUM 2147483647\n", "models 1\nHUM 99999999999\n", "models 1\n 0\n",
                            "models 1\n../../x 0\n", "models 1\nC:\\x 0\n", "models 1\nNUL 0\n",
                            "models 1\nABCDEFGHIJKLMNOPQ 0\n", "models 1\nHUM 0\n\n"}) {
        CAPTURE(bad);
        CHECK(parse_model_list(bad).empty());
    }
    std::string many = "models 1\n";
    for (std::size_t i = 0; i <= kModelListMost; ++i) many += "M" + std::to_string(i) + " 0\n";
    CHECK(many.size() < kModelListBytes);
    CHECK(parse_model_list(many).empty());
    CHECK(parse_model_list("models 1\n" + std::string(kModelListBytes, 'A') + " 0\n").empty());
}

TEST_CASE("model list: a model not worn for three visits leaves it") {
    auto list = next_model_list({}, {"PHX", "HUM", "HUM", "../x"});
    CHECK(list == std::vector<ListedModel>{{"HUM", 0}, {"PHX", 0}});
    list = next_model_list(list, {"HUM"});
    CHECK(list == std::vector<ListedModel>{{"HUM", 0}, {"PHX", 1}});
    list = next_model_list(list, {"HUM"});
    CHECK(list == std::vector<ListedModel>{{"HUM", 0}, {"PHX", 2}});
    CHECK(next_model_list(list, {"HUM", "PHX"}) == std::vector<ListedModel>{{"HUM", 0}, {"PHX", 0}});
    CHECK(next_model_list(list, {"HUM"}) == std::vector<ListedModel>{{"HUM", 0}});
}

TEST_CASE("model list: full, what was worn last stays, and the longest list still fits its file") {
    std::vector<std::string> worn;
    for (std::size_t i = 0; i < kModelListMost - 1; ++i) {
        const std::string number = std::to_string(100 + i);
        worn.push_back(std::string(kModelCodeLength - number.size(), 'Z') + number);
    }
    const auto list = next_model_list({{"AAA", 0}, {"BBB", 1}}, worn);
    REQUIRE(list.size() == kModelListMost);
    CHECK(list.back() == ListedModel{"AAA", 1});
    CHECK(model_list_text(list).size() <= kModelListBytes);
    CHECK(parse_model_list(model_list_text(list)) == list);
}
