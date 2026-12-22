# The OpenGL renderer compiles the shared scene shaders on the player's machine: their text goes into the module.
# Reads shaders/rhi_*.glsl when CMake runs, and runs it again when one changes.
function(hailstone_shader_text name file)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/${file}")
  file(READ "${PROJECT_SOURCE_DIR}/shaders/${file}" text)
  foreach(part IN LISTS ARGN)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/${part}")
    file(READ "${PROJECT_SOURCE_DIR}/shaders/${part}" body)
    string(REPLACE "#include \"${part}\"" "${body}" text "${text}")
  endforeach()
  if(text MATCHES "#include")
    message(FATAL_ERROR "shaders/${file} includes a file the OpenGL renderer does not embed")
  endif()
  # One literal a line: MSVC limits the length of each.
  string(REPLACE "\r" "" text "${text}")
  string(REPLACE "\\" "\\\\" text "${text}")
  string(REPLACE "\"" "\\\"" text "${text}")
  string(REPLACE "\n" "\\n\"\n\"" text "${text}")
  string(TOUPPER "${name}" upper)
  string(REPLACE "\"\n\"" "\" \\\n\"" text "${text}")
  file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/generated/opengl/${name}_shader.h"
    CONTENT "#pragma once\n#define HAILSTONE_${upper}_SHADER \"@text@\"\n" @ONLY)
endfunction()
hailstone_shader_text(surface rhi_shared.glsl rhi_atmosphere.glsl rhi_fx.glsl)
