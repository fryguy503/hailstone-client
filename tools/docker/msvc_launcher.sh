#!/bin/bash
# The compiler and linker launcher msvc_build.sh sets for MSVC under Wine (docs/ci.md "MSVC under Wine"), and the way
# static libraries are made (msvc_lib.sh, CMAKE_AR):
#   msvc_launcher.sh <tool> <arguments ...>
#
# 1. Now and then cl.exe under Wine cannot open a header in an include folder named -I/absolute/path, yet finds it named
#    -Iz:/absolute/path (https://bugs.winehq.org/show_bug.cgi?id=55200). msvc-wine's wrapper writes z: into the
#    command line's paths, but the build's compiles hand their include folders over in a response file
#    (CMAKE_NINJA_FORCE_RESPONSE_FILE), which the wrapper does not read. This writes z: into the response file's
#    include folders.
# 2. Under Wine a tool also fails now and then to open a file that is there, a different file each time: C1083 on a
#    header (an STL header from the z: INCLUDE folders too), LNK1104 on an object an earlier run built, an internal
#    compiler error in the compiler's file reading (C1001 in p0io.c). The same command run again passes. A tool that
#    stops with one of those runs again, up to MSVC_LAUNCHER_TRIES times in all (default 3), and says so on stderr;
#    any other failure is reported at once. The tool's output is passed on unchanged (ninja reads /showIncludes from
#    it).
for a in "$@"; do
    case $a in
        @*)
            rsp=${a#@}
            # -I/x, /I/x and -external:I/x, quoted or not; a z: path is left as it is.
            [ -f "$rsp" ] && sed -i -E 's#(^|[[:space:]])("?[-/](external:)?I)/#\1\2z:/#g' "$rsp"
            ;;
    esac
done

out=$(mktemp) err=$(mktemp)
trap 'rm -f "$out" "$err"' EXIT
tries=${MSVC_LAUNCHER_TRIES:-3}
try=1
while :; do
    "$@" > "$out" 2> "$err"
    rc=$?
    if [ "$rc" = 0 ] || [ "$try" -ge "$tries" ]; then break; fi
    why=$(grep -ohE 'fatal error (C1083|LNK1104)' "$out" "$err" | head -1)
    if [ -z "$why" ] && grep -q 'fatal error C1001' "$out" "$err" && grep -q 'p0io\.c' "$out" "$err"; then
        why="fatal error C1001 (p0io.c)"
    fi
    [ -n "$why" ] || break
    echo "msvc_launcher: ${why#fatal error } under Wine at try $try of $tries, running it again (docs/ci.md)" >&2
    try=$((try + 1))
    sleep 1
done
cat "$out"
cat "$err" >&2
exit "$rc"
