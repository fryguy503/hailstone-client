#!/bin/sh
# apt-get-rounds <package> ...: installs the packages as apt-get install -y --no-install-recommends does, but downloads
# them first, in rounds: a file the archive refuses (snapshot.ubuntu.com answers 503 now and then, more often when busy,
# and Acquire::Retries' tries can run out) is fetched again in the next round, and what came already stays in apt's
# cache, so a round asks only for what is missing. Then installs, and clears apt's lists as the image steps did.
# Copied into the release images (linux.Dockerfile) as /usr/local/bin/apt-get-rounds.
set -e
export DEBIAN_FRONTEND=noninteractive
rounds=8
round=1
until apt-get update; do
    if [ "$round" -ge "$rounds" ]; then
        echo "apt-get-rounds: the package lists did not come after $rounds rounds" >&2
        exit 1
    fi
    echo "apt-get-rounds: the package lists did not all come (round $round); the next in 30 s" >&2
    round=$((round + 1))
    sleep 30
done
round=1
until apt-get install -y --no-install-recommends --download-only "$@"; do
    if [ "$round" -ge "$rounds" ]; then
        echo "apt-get-rounds: files still missing after $rounds rounds" >&2
        exit 1
    fi
    echo "apt-get-rounds: round $round left files out; the next in 30 s" >&2
    round=$((round + 1))
    sleep 30
done
apt-get install -y --no-install-recommends "$@"
rm -rf /var/lib/apt/lists/*
