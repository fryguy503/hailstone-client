// The OpenGL module's empty shadow accessors (render/opengl/shadow_stubs.h): WebGL 2 refuses a program whose text calls
// a function it never defines, even from a function nothing runs.
#include <doctest/doctest.h>

#include <string>

#include "render/opengl/shadow_stubs.h"

using hailstone::render::opengl::with_shadow_stubs;

namespace {

int definitions(const std::string& text, const std::string& declaration) {
    int count = 0;
    for (auto at = text.find(declaration + " {"); at != std::string::npos; at = text.find(declaration + " {", at + 1))
        ++count;
    return count;
}

const std::string kProjection = "mat4 shadow_projection(int cascade)";
const std::string kData = "vec3 point_shadow_data(int entry)";
const std::string kDeclared = kProjection + ";\n" + kData + "; \nvoid main() {}\n";

} // namespace

TEST_CASE("OpenGL shadow stubs: a program gets one definition of each accessor it only declares") {
    const std::string none = with_shadow_stubs(kDeclared);
    CHECK(definitions(none, kProjection) == 1);
    CHECK(definitions(none, kData) == 1);

    // flora.vert and lawn.vert define the second alone.
    const std::string plants = with_shadow_stubs(kDeclared + kData + " {\n return vec3(1.0);\n}\n");
    CHECK(definitions(plants, kProjection) == 1);
    CHECK(definitions(plants, kData) == 1);

    const std::string whole = kDeclared + kProjection + " { return mat4(2.0); }\n" + kData + " { return vec3(2.0); }\n";
    CHECK(with_shadow_stubs(whole) == whole);
    CHECK(with_shadow_stubs("void main() {}\n") == "void main() {}\n");
}
