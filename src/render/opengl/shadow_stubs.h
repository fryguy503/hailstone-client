#pragma once

// lighting.glsl declares shadow_projection and point_shadow_data, and only the programs that shadow lit surfaces define
// them (light_grid.glsl; flora.vert and lawn.vert the second). The others compile the same text and never call them,
// which WebGL 2 refuses all the same ("Function ... is undefined"): they get empty definitions.

#include <string>

namespace hailstone::render::opengl {

inline std::string with_shadow_stubs(std::string text) {
    const auto lacks = [&](const std::string& declaration) {
        return text.find(declaration + ";") != std::string::npos && text.find(declaration + " {") == std::string::npos;
    };
    const bool projection = lacks("mat4 shadow_projection(int cascade)");
    const bool data = lacks("vec3 point_shadow_data(int entry)");
    if (projection) text += "\nmat4 shadow_projection(int cascade) { return mat4(1.0); }\n";
    if (data) text += "\nvec3 point_shadow_data(int entry) { return vec3(0.0); }\n";
    return text;
}

} // namespace hailstone::render::opengl
