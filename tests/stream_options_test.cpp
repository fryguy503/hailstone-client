#include <doctest/doctest.h>

#include "app/stream_options.h"
#include "scratch_dir.h"

using namespace hailstone;

TEST_CASE("Streamer mode: defaults, frame limits and invalid choices") {
    Config config;
    auto options = app::StreamOptions::load(config, "vulkan", false);
    CHECK(options.option("streamer_supported") == 1);
    CHECK(options.option("streamer_mode") == 0);
    CHECK(options.option("streamer_vitals") == 1);
    CHECK(options.option("streamer_fps") == 1);
    CHECK(options.fps == 30);
    CHECK_FALSE(options.option("unrelated"));
    CHECK_FALSE(options.set(config, "streamer_supported", 0));
    CHECK_FALSE(options.set(config, "streamer_fps", -1));
    CHECK_FALSE(options.set(config, "streamer_fps", 3));
    CHECK_FALSE(config.get("streamer.fps"));
    int index = 0;
    for (int rate : {15, 30, 60}) {
        REQUIRE(options.set(config, "streamer_fps", index));
        CHECK(options.fps == rate);
        CHECK(config.get_int("streamer.fps", 0) == rate);
        CHECK(app::StreamOptions::load(config, "vulkan", false).option("streamer_fps") == index);
        ++index;
    }
    config.parse("streamer.enabled=bad\nstreamer.vitals=bad\nstreamer.fps=59\n");
    options = app::StreamOptions::load(config, "vulkan", false);
    CHECK_FALSE(options.enabled);
    CHECK(options.vitals);
    CHECK(options.fps == 30);
}

TEST_CASE("Streamer mode: the resolution cap defaults to 720p and only Native removes it") {
    Config config;
    auto options = app::StreamOptions::load(config, "vulkan", false);
    CHECK(options.resolution == 720);
    CHECK(options.option("streamer_resolution") == 0);
    CHECK_FALSE(options.set(config, "streamer_resolution", -1));
    CHECK_FALSE(options.set(config, "streamer_resolution", 3));
    CHECK_FALSE(config.get("streamer.resolution"));
    int index = 0;
    for (int cap : {720, 1080, 0}) {
        REQUIRE(options.set(config, "streamer_resolution", index));
        CHECK(options.resolution == cap);
        CHECK(config.get_int("streamer.resolution", -1) == cap);
        const auto loaded = app::StreamOptions::load(config, "vulkan", false);
        CHECK(loaded.resolution == cap);
        CHECK(loaded.option("streamer_resolution") == index);
        ++index;
    }
    for (const char* invalid : {"bad", "-1", "2", "2160"}) {
        config.set("streamer.resolution", invalid);
        CHECK(app::StreamOptions::load(config, "vulkan", false).resolution == 720);
    }
}

TEST_CASE("Streamer mode: the active renderer and main client decide availability") {
    Config config;
    config.set_bool("streamer.enabled", true);
    config.set("display.renderer", "vulkan");
    for (const char* backend : {"dx12", "metal", "opengl", "vulkan"}) {
        const bool child = std::string_view(backend) == "vulkan";
        auto options = app::StreamOptions::load(config, backend, child);
        CHECK_FALSE(options.enabled);
        CHECK(options.option("streamer_supported") == 0);
        for (const char* key : {"streamer_mode", "streamer_vitals", "streamer_fps", "streamer_resolution"}) {
            CHECK_FALSE(options.option(key));
            CHECK_FALSE(options.set(config, key, 0));
        }
    }
    config.set("display.renderer", "opengl");
    const auto actual = app::StreamOptions::load(config, "vulkan", false);
    CHECK(actual.enabled);
    CHECK(actual.vitals);
    CHECK(actual.fps == 30);
}

TEST_CASE("Streamer mode: settings follow the main client from login through character changes") {
    test::ScratchDir tmp("stream_options");
    const auto shared = tmp.path() / "hailstone.ini";
    const auto first = tmp.path() / "first" / "hailstone.ini";
    const auto second = tmp.path() / "second" / "hailstone.ini";
    Config config;
    REQUIRE(config.attach_character(first));
    auto options = app::StreamOptions::load(config, "vulkan", false);
    REQUIRE(options.set(config, "streamer_mode", 1));
    REQUIRE(options.set(config, "streamer_vitals", 0));
    REQUIRE(options.set(config, "streamer_fps", 2));
    REQUIRE(options.set(config, "streamer_resolution", 1));
    REQUIRE(config.save(shared));
    Config reloaded;
    REQUIRE(reloaded.load(shared));
    REQUIRE(app::StreamOptions::load(reloaded, "vulkan", false).enabled);
    REQUIRE(reloaded.attach_character(second));
    const auto attached = app::StreamOptions::load(reloaded, "vulkan", false);
    CHECK(attached.enabled);
    CHECK_FALSE(attached.vitals);
    CHECK(attached.fps == 60);
    CHECK(attached.resolution == 1080);
    for (const auto& path : {first, second}) {
        Config layer;
        REQUIRE(layer.load(path));
        CHECK_FALSE(layer.get("streamer.enabled"));
        CHECK_FALSE(layer.get("streamer.vitals"));
        CHECK_FALSE(layer.get("streamer.fps"));
        CHECK_FALSE(layer.get("streamer.resolution"));
    }
}
