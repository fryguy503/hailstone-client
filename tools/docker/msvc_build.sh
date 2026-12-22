#!/bin/bash
# Configures and builds with MSVC under Wine, inside hailstone-msvc-build (docs/ci.md "MSVC under Wine").
#   msvc_build.sh <source dir> <build dir> [cmake configure args ...]
# MSVC_DIR is msvc-wine's install (bin/x64/cl ...); JOBS the parallel jobs (default 20); BUILD_TIMEOUT how long the
# build may run before it is stopped (default 2h, a timeout(1) duration); BUILD_TARGETS, when set, the targets to build
# (space-separated) instead of all, as an add-on's release builds only its plugin.
# Every run configures with the release's settings (release_options.sh) before the arguments given, so an option an
# earlier run of the same build folder set (a test key, HAILSTONE_ALLOW_IN_EQ_FOLDER) never stays in a release.
set -euo pipefail
src=$1 build=$2
shift 2
. "$(dirname "$0")/release_options.sh"
release_options "$src"
export PATH="${MSVC_DIR:?set MSVC_DIR to the msvc-wine install}/bin/x64:$PATH" WINEDEBUG=-all
# A prefix with no registry yet is set up first and its server let go, since the registry is written only as the server
# stops: the server kept below dies with the container instead, so a prefix whose first run went that way had its
# .update-timestamp but no registry, wineboot then took it as set up, and with no TEMP cl failed with D8037.
if [ ! -f "$HOME/.wine/system.reg" ]; then
    wine wineboot -u >/dev/null 2>&1 || true
    wineserver -w
fi
# One wine server for the whole build, rather than one started and stopped per compile.
wineserver -p 2>/dev/null || true
wine wineboot >/dev/null 2>&1 || true
# Compiles, links and static libraries through msvc_launcher.sh: the include folders in the compiles' response files
# as z: paths, and a tool that fails to open a file that is there run again. Given every run, so a build folder
# configured before it takes it too.
tools=$(cd "$(dirname "$0")" && pwd -P)
launcher=$tools/msvc_launcher.sh
release+=("-DCMAKE_C_COMPILER_LAUNCHER=$launcher" "-DCMAKE_CXX_COMPILER_LAUNCHER=$launcher"
          "-DCMAKE_C_LINKER_LAUNCHER=$launcher" "-DCMAKE_CXX_LINKER_LAUNCHER=$launcher"
          "-DCMAKE_PROJECT_hailstone_INCLUDE=$tools/msvc_archiver.cmake" "-DHAILSTONE_FXC=$tools/fxc.sh"
          -DHAILSTONE_RENDER_DX12=ON)
if [ ! -f "$build/CMakeCache.txt" ]; then
    CC=cl CXX=cl cmake -S "$src" -B "$build" -G Ninja -DCMAKE_SYSTEM_NAME=Windows "${release[@]}" "$@"
else
    # An existing build folder takes the options given now; generator and system name stay as configured.
    cmake -B "$build" "${release[@]}" "$@"
fi
# The cache alone can name the wrapper even when Ninja still runs lib directly.
for rule in C_STATIC_LIBRARY_LINKER__hailstone_lua_ CXX_STATIC_LIBRARY_LINKER__hailstone_engine_; do
    if ! awk -v rule="$rule" '
        $1 == "rule" { match_rule = index($2, rule) == 1 }
        match_rule && $1 == "command" && index($0, "/msvc_lib.sh") { found = 1 }
        END { exit !found }
    ' "$build/CMakeFiles/rules.ninja"; then
        echo "msvc_build: expected msvc_lib.sh in Ninja rule $rule ($build/CMakeFiles/rules.ninja)" >&2
        exit 1
    fi
done
# A compile under Wine can hang for good (the 2026-12-02 nightly waited 40 hours on three cl.exe). A clean build takes
# 10 to 25 minutes, so one still going after BUILD_TIMEOUT (default 2h) stops; ending this script ends the container
# and everything still running in it.
rc=0
# shellcheck disable=SC2086 # BUILD_TARGETS splits into one --target argument each
timeout "${BUILD_TIMEOUT:-2h}" cmake --build "$build" -j "${JOBS:-20}" ${BUILD_TARGETS:+--target $BUILD_TARGETS} || rc=$?
if [ "$rc" = 124 ]; then echo "msvc_build: the build ran past ${BUILD_TIMEOUT:-2h} and was stopped" >&2; fi
exit "$rc"
