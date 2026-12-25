#!/bin/bash
# Good and bad compiled plugins in the browser build (docs/web.md "Plugins"), with Emscripten's emcc in PATH:
#   web/tests/plugins.sh BUILD_DIR [drive.mjs options: --game, and --arg for the login to a test server ...]
# The character has to be in the world within 20 s of the first frame.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); sdk=$here/../../sdk; build=$1; shift
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
flags=(-O2 -fPIC -sSIDE_MODULE=1 -sERROR_ON_UNDEFINED_SYMBOLS=0 -Wno-undefined)
mkdir -p "$work"/{HostName,NoSuch,NotShared,OldTool,MQ2Example,old}
cp "$build/hailstone/plugins/MQ2Example.wasm" "$work/MQ2Example/"
emcc "${flags[@]}" -pthread -fwasm-exceptions -I"$sdk" "$here/plugins/HostName.c" -o "$work/HostName/HostName.wasm"
emcc "${flags[@]}" -pthread -fwasm-exceptions -I"$sdk" "$here/plugins/NoSuch.c" -o "$work/NoSuch/NoSuch.wasm"
emcc "${flags[@]}" -I"$sdk" "$here/plugins/HostName.c" -o "$work/NotShared/NotShared.wasm" # without threads
sed 's/(__EMSCRIPTEN_MAJOR__ \* 10000/(3 * 10000/' "$sdk/hailstone_plugin.h" > "$work/old/hailstone_plugin.h"
emcc "${flags[@]}" -pthread -fwasm-exceptions -I"$work/old" -I"$sdk" "$here/plugins/HostName.c" -o "$work/OldTool/OldTool.wasm"
steps=(--do wait:15)
for name in MQ2Example HostName NoSuch NotShared OldTool; do steps+=(--plugin "$work/$name"); done
for line in /hostname "/plugin mq2example unload" "/plugin mq2example load"; do
    steps+=(--do key:Enter --do "text:$line" --do key:Enter --do wait:1)
done
node "$here/drive.mjs" --site "$build/web" --log 1000 "${steps[@]}" "$@" | tee "$work/log" | grep -E '"(ok|framesPerSecond)"|plugin ' || true
failed=0
need() { [ "$(grep -cE "$2" "$work/log")" -ge "$1" ] || { echo "MISSING ($1 times): $2"; failed=1; }; }
need 1 '"ok": true'
need 1 'plugin HostName: its own host'
need 2 'plugin MQ2Example loaded'
need 1 'NoSuch did not load: .*undefined symbol: no_such_function'
need 1 'NotShared did not load'
need 1 'OldTool was built with Emscripten 3\.'
[ $failed = 0 ] && echo "plugins: all as expected"
exit $failed
