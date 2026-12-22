// The options of a headless box's windows (app/box_options.h): the box asks the display for the machine's options
// its windows read, once each, and shows what the display sent; the display sends each watched option when it
// changes; the character's options are never the display's.
#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/box_options.h"
#include "game/client_options.h"

using namespace hailstone;
using net::box::DisplayRequest;
using net::box::DisplayRequestKind;

TEST_CASE("Box options: the character's options are told from the machine's") {
    CHECK(app::character_option(nullptr, game::kClientOptions[0].name));
    CHECK(app::character_option(nullptr, "pet_window_popup"));
    CHECK_FALSE(app::character_option(nullptr, "ui_scale"));
    CHECK_FALSE(app::character_option(nullptr, "font_face"));
}

TEST_CASE("Box options: the box asks for the options a frame read in one request, shows what came, sends a change") {
    app::BoxDisplayOptions options;
    std::vector<DisplayRequest> sent;
    bool link = true;
    const app::BoxDisplayOptions::Send send = [&](const DisplayRequest& r) {
        if (link) sent.push_back(r);
        return link;
    };
    // A frame's reads: nothing known yet, nothing sent until ask(); then one request for the values, one for those
    // read with their choices, each name once.
    CHECK_FALSE(options.value("ui_scale"));
    CHECK_FALSE(options.value("ui_scale"));
    CHECK_FALSE(options.value("fps_limit"));
    CHECK(options.choices("font_face").empty());
    CHECK(sent.empty());
    options.ask(send);
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == DisplayRequest{DisplayRequestKind::WatchOption, 0, "fps_limit\nui_scale"});
    CHECK(sent[1] == DisplayRequest{DisplayRequestKind::WatchOption, 1, "font_face"});
    options.ask(send);
    CHECK(sent.size() == 2); // (asked: not again)
    // What came: a value, and choices with theirs; an option the display does not have is known as none.
    const std::vector<net::box::DisplayOption> came = {{"ui_scale", 125, std::nullopt},
                                                       {"font_face", 2, std::vector<std::string>{"Default", "Arial"}},
                                                       {"nonsense", std::nullopt, std::nullopt}};
    options.take(came);
    CHECK(options.value("ui_scale") == 125);
    CHECK(options.choices("font_face") == std::vector<std::string>{"Default", "Arial"});
    CHECK_FALSE(options.value("nonsense"));
    options.ask(send);
    CHECK(sent.size() == 2); // (none asked again)
    // A change: to the display at once, shown at once.
    options.set("ui_scale", 150, send);
    REQUIRE(sent.size() == 3);
    CHECK(sent[2] == DisplayRequest{DisplayRequestKind::SetOption, 150, "ui_scale"});
    CHECK(options.value("ui_scale") == 150);
    // Not sent (no display): asked at the next ask().
    link = false;
    CHECK_FALSE(options.value("vsync"));
    options.ask(send);
    link = true;
    options.ask(send);
    CHECK(sent.back() == DisplayRequest{DisplayRequestKind::WatchOption, 0, "vsync"});
    // A page's worth in one request; past the request's text limit, split.
    sent.clear();
    for (int i = 0; i < 100; ++i) (void)options.value("page_" + std::to_string(i));
    options.ask(send);
    CHECK(sent.size() == 1);
    sent.clear();
    const std::string long_part(200, 'x');
    for (int i = 0; i < 200; ++i) (void)options.value(long_part + std::to_string(i));
    options.ask(send);
    REQUIRE(sent.size() > 1);
    std::size_t names = 0;
    for (const auto& r : sent) {
        CHECK(r.text.size() <= net::box::kMaxRequestText);
        names += static_cast<std::size_t>(std::count(r.text.begin(), r.text.end(), '\n')) + 1;
    }
    CHECK(names == 200);
    // Another display: everything asked again.
    options.reset();
    sent.clear();
    CHECK_FALSE(options.value("ui_scale"));
    options.ask(send);
    CHECK(sent.size() == 1);
}

TEST_CASE("Box options: the display sends each watched option when it changes, its choices now and then") {
    app::DisplayOptionsFeed feed;
    std::map<std::string, int, std::less<>> values = {{"ui_scale", 100}, {"font_face", 0}};
    std::vector<std::string> faces = {"Default", "Arial"};
    int choices_made = 0;
    const auto value_of = [&](std::string_view o) -> std::optional<int> {
        if (auto it = values.find(o); it != values.end()) return it->second;
        return std::nullopt;
    };
    const auto choices_of = [&](std::string_view) {
        ++choices_made;
        return faces;
    };
    REQUIRE(feed.watch("ui_scale", false));
    REQUIRE(feed.watch("font_face", true));
    REQUIRE(feed.watch("nonsense", false));
    auto out = feed.changes(value_of, choices_of, false);
    REQUIRE(out.size() == 3); // (each once, the choices of the one watched with them though not asked for now)
    CHECK(choices_made == 1);
    for (const auto& o : out) {
        if (o.name == "font_face") CHECK(o.choices == faces);
        else CHECK_FALSE(o.choices);
        if (o.name == "nonsense") CHECK_FALSE(o.value);
    }
    CHECK(feed.changes(value_of, choices_of, false).empty()); // (nothing changed)
    CHECK(choices_made == 1);
    values["ui_scale"] = 125;
    out = feed.changes(value_of, choices_of, false);
    REQUIRE(out.size() == 1);
    CHECK(out[0] == net::box::DisplayOption{"ui_scale", 125, std::nullopt});
    // The choices made again when asked for; sent only when they changed.
    CHECK(feed.changes(value_of, choices_of, true).empty());
    CHECK(choices_made == 2);
    faces.push_back("Verdana");
    out = feed.changes(value_of, choices_of, true);
    REQUIRE(out.size() == 1);
    CHECK(out[0].choices == faces);
    // Watched again (the box forgot it): sent again.
    REQUIRE(feed.watch("ui_scale", false));
    out = feed.changes(value_of, choices_of, false);
    REQUIRE(out.size() == 1);
    CHECK(out[0].name == "ui_scale");
    // A limit on how many.
    for (std::size_t i = feed.watched(); i < app::DisplayOptionsFeed::kMaxWatched; ++i)
        REQUIRE(feed.watch("o" + std::to_string(i), false));
    CHECK_FALSE(feed.watch("one too many", false));
    CHECK(feed.watch("ui_scale", false)); // (one watched already still is)
}
