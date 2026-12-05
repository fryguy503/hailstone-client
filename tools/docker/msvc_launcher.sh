#!/bin/bash
# The compiler launcher msvc_build.sh sets for MSVC under Wine (docs/ci.md "MSVC under Wine"):
#   msvc_launcher.sh <compiler> <arguments ...>
# Now and then cl.exe under Wine cannot open a header in an include folder named -I/absolute/path, yet finds it named
# -Iz:/absolute/path (https://bugs.winehq.org/show_bug.cgi?id=55200). msvc-wine's wrapper writes z: into the
# command line's paths, but the build's compiles hand their include folders over in a response file
# (CMAKE_NINJA_FORCE_RESPONSE_FILE), which the wrapper does not read. This writes z: into the response file's include
# folders, then runs the compile unchanged.
for a in "$@"; do
    case $a in
        @*)
            rsp=${a#@}
            # -I/x, /I/x and -external:I/x, quoted or not; a z: path is left as it is.
            [ -f "$rsp" ] && sed -i -E 's#(^|[[:space:]])("?[-/](external:)?I)/#\1\2z:/#g' "$rsp"
            ;;
    esac
done
exec "$@"
