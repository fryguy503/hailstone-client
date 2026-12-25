# A compiled plugin for the browser build (docs/web.md "Plugins"), from a repository of its own:
#
#   cmake -S . -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_TOOLCHAIN_FILE=<client>/cmake/toolchains/web-plugin.cmake
#
# Its MODULE library comes out as <name>.wasm. Emscripten is looked for in $EMSDK (its emsdk_env.sh sets it). The
# plugin shares the client's C and C++ libraries, so it takes the very version the client is built with
# (cmake/Emscripten.version); the client refuses any other.

if(NOT DEFINED ENV{EMSDK} OR NOT EXISTS "$ENV{EMSDK}/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake")
  message(FATAL_ERROR "No Emscripten SDK in \$EMSDK: run its emsdk_env.sh first")
endif()
set(hailstone_emscripten "$ENV{EMSDK}/upstream/emscripten")
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../Emscripten.version" hailstone_emscripten_wanted LIMIT_COUNT 1)
file(STRINGS "${hailstone_emscripten}/emscripten-version.txt" hailstone_emscripten_found LIMIT_COUNT 1)
string(REPLACE "\"" "" hailstone_emscripten_found "${hailstone_emscripten_found}")
if(NOT hailstone_emscripten_found STREQUAL hailstone_emscripten_wanted)
  message(FATAL_ERROR "The client is built with Emscripten ${hailstone_emscripten_wanted}, \$EMSDK has "
                      "${hailstone_emscripten_found}: emsdk install and activate ${hailstone_emscripten_wanted}")
endif()

set(CMAKE_C_FLAGS_INIT "-pthread -fwasm-exceptions -msimd128 -fvisibility=hidden")
set(CMAKE_CXX_FLAGS_INIT "-pthread -fwasm-exceptions -msimd128 -fvisibility=hidden")
include("${hailstone_emscripten}/cmake/Modules/Platform/Emscripten.cmake")

# Emscripten's file sets these again when project() loads it as the platform's, so they are set after that.
set(CMAKE_USER_MAKE_RULES_OVERRIDE "${CMAKE_CURRENT_LIST_DIR}/web-plugin-rules.cmake")
