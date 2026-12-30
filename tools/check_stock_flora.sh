#!/usr/bin/env bash
# Compare a classic and a heightmap zone on the same Linux GPU and driver.
# Pass two Hailstone build directories, each with its own runtime and modules.
set -euo pipefail
: "${EQ_GAME_DIR:?set EQ_GAME_DIR to a read-only game asset folder}"
[[ $# == 2 ]] || { echo "usage: $0 baseline-build candidate-build" >&2; exit 2; }
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT

capture() {
    local build dir zone
    build=$(realpath "$1")
    dir=$scratch/$2
    mkdir -p "$dir"
    for zone in qeytoqrg moors; do
        # Give the tile workers time to fill the distance bands before counting.
        HAILSTONE_DATA_DIR="$dir" LD_LIBRARY_PATH="$build:${LD_LIBRARY_PATH:-}" \
            "$build/hailstone/hailstone" --game-dir "$EQ_GAME_DIR" --zone "$zone" \
            --lighting modern --time-type 1 --time 11 --frame-dt 0.016667 \
            --flora-distance 2400 --no-vsync --frames 900 --screenshot "$dir/$zone.png" \
            >"$dir/$zone.log" 2>&1 || { tail -20 "$dir/$zone.log" >&2; return 1; }
        sed -n 's/.*flora: the last frame drew \([0-9]*\) plants.*/\1/p' "$dir/$zone.log" >"$dir/$zone.count"
        test -s "$dir/$zone.png"
        grep -qxE '[1-9][0-9]*' "$dir/$zone.count"
        printf '%s %s %s plants\n' "$2" "$zone" "$(cat "$dir/$zone.count")"
    done
}

capture "$1" before
capture "$2" after
for zone in qeytoqrg moors; do
    cmp "$scratch/before/$zone.png" "$scratch/after/$zone.png"
    cmp "$scratch/before/$zone.count" "$scratch/after/$zone.count"
done
