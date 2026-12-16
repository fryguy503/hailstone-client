// The character shaders' constants (render/actor_constants.h, shaders/actor_view.glsl): the C++ layout, and the
// GLSL blocks in step with it.

#include <doctest/doctest.h>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

#include "render/actor_constants.h"

using namespace hailstone::render;

namespace {

std::string read_shader(const char* name) {
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/shaders/") + name, std::ios::binary);
    REQUIRE(in);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The "type name;" members of the block `block` declares, in order, comments left out.
std::vector<std::string> block_members(const std::string& source, const std::string& block) {
    const std::string code = std::regex_replace(source, std::regex(R"(//[^\n]*)"), "");
    std::smatch m;
    REQUIRE(std::regex_search(code, m, std::regex(block + R"(\s*\{([^}]*)\})")));
    const std::string body = m[1].str();
    std::vector<std::string> members;
    const std::regex member(R"((\w+)\s+(\w+)\s*;)");
    for (auto it = std::sregex_iterator(body.begin(), body.end(), member); it != std::sregex_iterator(); ++it)
        members.push_back((*it)[1].str() + " " + (*it)[2].str());
    return members;
}

} // namespace

TEST_CASE("actor constants: the push block is 32 bytes, in the order the shaders read it") {
    CHECK(sizeof(ActorPush) == 32);
    CHECK(offsetof(ActorPush, texture) == 0);
    CHECK(offsetof(ActorPush, bone_offset) == 4);
    CHECK(offsetof(ActorPush, tint) == 8);
    CHECK(offsetof(ActorPush, texture2) == 12);
    CHECK(offsetof(ActorPush, material) == 16);
    const std::vector<std::string> push{"uint texture_index", "uint bone_offset", "uint tint", "uint texture2",
                                        "vec4 material"};
    CHECK(block_members(read_shader("actor_view.glsl"), R"(uniform\s+Push)") == push);
}

TEST_CASE("actor constants: a view record is std140 as the shaders read it, within its stride") {
    CHECK(sizeof(ActorView) == 112);
    CHECK(offsetof(ActorView, view_proj) == 0);
    CHECK(offsetof(ActorView, fog_color) == 64);
    CHECK(offsetof(ActorView, fog) == 80);
    CHECK(offsetof(ActorView, camera_pos) == 96);
    const std::vector<std::string> view{"mat4 view_proj", "vec4 fog_color", "vec4 fog", "vec4 camera_pos"};
    CHECK(block_members(read_shader("actor_view.glsl"), R"(uniform\s+ActorView)") == view);
    // Vulkan's largest minUniformBufferOffsetAlignment is 256: every record's offset is aligned on every device.
    CHECK(kActorViewStride % 256 == 0);
    CHECK(sizeof(ActorView) <= kActorViewStride);
}

TEST_CASE("actor constants: every character shader takes its constants from actor_view.glsl") {
    for (const char* name : {"actor.vert", "actor.frag", "actor_shadow.vert", "actor_shadow.frag",
                             "actor_point_shadow.vert", "actor_point_shadow.frag", "actor_mirror.vert",
                             "actor_mirror.frag", "actor_silhouette.frag"}) {
        CAPTURE(name);
        const std::string source = read_shader(name);
        CHECK(source.find("#include \"actor_view.glsl\"") != std::string::npos);
        CHECK(source.find("push_constant") == std::string::npos);
    }
}
