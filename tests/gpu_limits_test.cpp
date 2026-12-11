// What keeps a bad asset or a bad size from the driver: the skinning shaders hold a bone index inside the bone
// buffer (the device has no robustBufferAccess), and a browser image past the device's 2D limit is not made.
#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <regex>
#include <string>

#include "ui/web_textures.h"

namespace {

std::string read_shader(const char* name) {
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/shaders/") + name, std::ios::binary);
    REQUIRE(in);
    std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return std::regex_replace(text, std::regex(R"(//[^\n]*)"), "");
}

} // namespace

TEST_CASE("skinning: every bone read is held inside the bone buffer") {
    for (const char* name : {"actor.vert", "actor_shadow.vert", "actor_point_shadow.vert"}) {
        INFO(name);
        const std::string code = read_shader(name);
        CHECK(code.find("bones[min(i, uint(bones.length()) - 1u)]") != std::string::npos);
        // The one indexing of the buffer is bone_at's.
        const std::regex index(R"(\bbones\s*\[)");
        const auto reads = std::distance(std::sregex_iterator(code.begin(), code.end(), index), std::sregex_iterator());
        CHECK(reads == 2); // the declaration (`mat4 bones[]`) and bone_at
        CHECK(code.find("bone_at(") != std::string::npos);
    }
}

TEST_CASE("browser textures: a side past the device's limit is not made") {
    using hailstone::ui::web_image_fits;
    CHECK(web_image_fits(1920, 1080, 16384));
    CHECK(web_image_fits(16384, 16384, 16384));
    CHECK_FALSE(web_image_fits(16385, 600, 16384));
    CHECK_FALSE(web_image_fits(800, 65535, 16384));
    CHECK(web_image_fits(4096, 4096, 4096)); // the least any device has
}
