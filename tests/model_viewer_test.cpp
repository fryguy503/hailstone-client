// The model viewer's --record (app/model_viewer.h): which frames are saved, and to which files.

#include <doctest/doctest.h>

#include "app/model_viewer.h"

using namespace hailstone;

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
