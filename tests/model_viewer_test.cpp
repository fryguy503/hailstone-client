// Model viewer captures and the simulation shared by the renderers.

#include <doctest/doctest.h>

#include "app/actor_emitters.h"
#include "app/model_viewer.h"
#include "app/model_renderer.h"

#include "core/config.h"
#include "core/game_dir.h"

using namespace hailstone;

TEST_CASE("model viewer loads actor particle settings without a graphics device") {
    Config config;
    config.set("initial.Defaults.ActorParticleDensity", "0.25");
    GameDir game;
    game.set_client_defaults(config);
    app::ActorEmitters emitters(game);
    CHECK(emitters.initial_density() == 0.25f);
    emitters.set_density(0.5f);
    emitters.prepare();
    CHECK(emitters.density() == 0.5f);
    CHECK(emitters.initial_density() == 0.25f);
    CHECK(emitters.emitters() == 0);
}

TEST_CASE("model viewer --record: every frame, or every Nth, to numbered files in the folder") {
    const std::filesystem::path dir = "clip";
    CHECK(app::record_frame_path(dir, 0, 1) == dir / "frame_00000.png");
    CHECK(app::record_frame_path(dir, 7, 1) == dir / "frame_00007.png");
    // Every third: frames 0, 3, 6 ... numbered on, with no gaps.
    CHECK(app::record_frame_path(dir, 3, 3) == dir / "frame_00001.png");
    CHECK(app::record_frame_path(dir, 6, 3) == dir / "frame_00002.png");
    CHECK_FALSE(app::record_frame_path(dir, 4, 3));
    CHECK(app::record_frame_path(dir, 4, 0) == dir / "frame_00004.png"); // 0 or less: every frame
    CHECK_FALSE(app::record_frame_path({}, 0, 1));                      // no folder: nothing recorded
    CHECK_FALSE(app::record_frame_path(dir, -1, 1));
}

TEST_CASE("model viewer: --armor-min-brightness reaches the default classic lighting") {
    app::ModelViewerOptions opts;
    CHECK_FALSE(opts.modern);
    CHECK(opts.classic_lighting().to_light.w == 0.0f);
    opts.armor_min_brightness = 30;
    const auto lighting = opts.classic_lighting();
    CHECK(lighting.to_light.w == doctest::Approx(0.3f));
    CHECK(lighting.ambient == render::classic_full_bright().ambient);
}

TEST_CASE("model viewer captures the requested final still at full size even during a reduced recording") {
    app::ModelViewerOptions opts;
    opts.frames = 5;
    opts.screenshot = "last.jpg";
    opts.record = "clip";
    opts.record_every = 2;
    opts.record_width = 640;
    CHECK_FALSE(app::viewer_capture(opts, 1).requested());
    const auto video = app::viewer_capture(opts, 2);
    REQUIRE(video.requested());
    CHECK(video.path == std::filesystem::path("clip") / "frame_00001.png");
    CHECK(video.max_width == 640);
    CHECK(video.synchronous);
    CHECK_FALSE(video.generated);

    const auto still = app::viewer_capture(opts, 4);
    REQUIRE(still.requested());
    CHECK(still.path == "last.jpg");
    CHECK(still.max_width == 0);
    CHECK_FALSE(still.synchronous);
    CHECK_FALSE(still.generated);
}

TEST_CASE("model viewer requests the preceding real image and only generates the final still") {
    app::ModelViewerOptions opts;
    opts.screenshot = "shots/model.spin.png";
    opts.screenshot_generated = true;
    CHECK_FALSE(app::viewer_capture(opts, 0).requested());
    opts.frames = 8;
    CHECK_FALSE(app::viewer_capture(opts, 5).requested());
    const auto previous = app::viewer_capture(opts, 6);
    CHECK(previous.path == "shots/model.spin_prev.png");
    CHECK_FALSE(previous.generated);
    const auto last = app::viewer_capture(opts, 7);
    CHECK(last.path == "shots/model.spin.png");
    CHECK(last.generated);
    opts.frames = 1;
    CHECK(app::viewer_capture(opts, 0).generated);
}
