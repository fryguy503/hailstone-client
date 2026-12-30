#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <string>

#include "core/file_writer.h"
#include "render/vulkan/frame_dump.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

std::string read(const std::filesystem::path& file) {
    core::file_writer().flush();
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

TEST_CASE("Vulkan frame dump: a draw's counts, and one the GPU never ran") {
    render::DrawCounts counts;
    CHECK(render::draw_counts_line("grass step 0", counts) == "counts grass step 0: none (the GPU did not run it)");
    counts = {1470, 490, 1078, 490, 480, 9000, 1};
    CHECK(render::draw_counts_line("grass step 0", counts) ==
          "counts grass step 0: vertices 1470 triangles 490 vertex shader 1078 clipping in 490 out 480 pixels 9000");
}

// Without queries (null device: no Vulkan call is made).
TEST_CASE("Vulkan frame dump: one frame's lines, written when its slot comes round again") {
    test::ScratchDir scratch("vulkan_frame_dump");
    const auto file = scratch.path() / "dump" / "frame.txt";
    render::VulkanFrameDump dump;
    dump.create(VK_NULL_HANDLE, false);
    dump.begin_frame(VK_NULL_HANDLE, 0);
    CHECK_FALSE(dump.recording());
    dump.line("not asked for");
    dump.end_frame();

    dump.request(scratch.path() / "dump", {"zone testzone"});
    CHECK_FALSE(dump.recording()); // the next frame, not the one that runs
    dump.begin_frame(VK_NULL_HANDLE, 1);
    REQUIRE(dump.recording());
    dump.line("pass sky");
    CHECK(dump.begin_draw(VK_NULL_HANDLE, "grass step 0") == -1);
    dump.end_draw(VK_NULL_HANDLE, -1);
    SUBCASE("a frame that was drawn") {
        dump.end_frame();
        CHECK_FALSE(dump.recording());
        dump.line("too late");
        dump.begin_frame(VK_NULL_HANDLE, 0); // the GPU may still be at it
        CHECK_FALSE(dump.recording());
        dump.end_frame();
        core::file_writer().flush();
        CHECK_FALSE(std::filesystem::exists(file));
        dump.begin_frame(VK_NULL_HANDLE, 1);
        CHECK(read(file) == "zone testzone\nno counts: not with this GPU or build\npass sky\n");
        CHECK_FALSE(dump.recording()); // that frame alone
    }
    SUBCASE("a frame that was given up") {
        dump.begin_frame(VK_NULL_HANDLE, 0);
        CHECK(read(file) == "zone testzone\nno counts: not with this GPU or build\npass sky\n"
                            "the frame was given up before it was drawn\n");
    }
    SUBCASE("the renderer goes first") {
        dump.end_frame();
        dump.destroy();
        CHECK(read(file) == "zone testzone\nno counts: not with this GPU or build\npass sky\n");
    }
}
