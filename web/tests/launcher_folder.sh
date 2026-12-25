#!/bin/bash
# The launcher's folder as the program's file system, in headless Chromium (docs/web.md "The launcher"), with
# Emscripten's emcc in PATH and Go.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); root=$here/../..
work=$(mktemp -d); pids=()
trap 'kill "${pids[@]}" 2>/dev/null || true; wait 2>/dev/null || true; rm -rf "$work"' EXIT
mkdir "$work/program"
(cd "$here/../launcher" && go build -o "$work/Hailstone" .)
em++ -std=c++20 -O1 -pthread -fwasm-exceptions -isystem"$(dirname "$(command -v emcc)")/system/lib/wasmfs" -I"$root/src" \
  "$here/launcher_folder.cpp" "$root/src/platform/web/launcher_folder.cpp" -sWASMFS -sPROXY_TO_PTHREAD -sEXIT_RUNTIME \
  -sALLOW_MEMORY_GROWTH -Wno-pthreads-mem-growth -sPTHREAD_POOL_SIZE=6 -o "$work/program/test.js"
cat > "$work/program/index.html" <<'H'
<html lang="en"><title>test</title><script>
var Module = { launcher: true, print: text => console.log(text), printErr: text => console.log(text) };
</script><script src="test.js"></script></html>
H
"$work/Hailstone" --no-browser --data "$work" > "$work/address" & pids+=($!)
for _ in $(seq 50); do [ -s "$work/address" ] && break; sleep 0.1; done
"${CHROMIUM:-chromium}" --headless=new --user-data-dir="$work/profile" --no-first-run --disable-gpu --enable-logging=stderr \
  "$(cat "$work/address")" 2> "$work/log" & pids+=($!)
for _ in $(seq 300); do grep -q 'launcher folder: ' "$work/log" && break; sleep 0.1; done
grep -oE '(FAILED line [^"]*|launcher folder: [A-Za-z]+)' "$work/log" || tail -20 "$work/log"
grep -q 'launcher folder: ok' "$work/log"
