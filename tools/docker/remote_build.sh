#!/bin/bash
# A Linux package built natively on another machine over SSH (docs/ci.md "Builds on another machine"): the nightly's
# linux-arm64 on an arm64 machine, rather than hours under QEMU here.
#   tools/docker/remote_build.sh HOST linux-arm64|linux-x64 [--no-test]
# HOST is user@address, reached with a key (no password prompt). It needs git, rsync and rootless podman there, and
# nothing else: the build runs in the release image (linux.Dockerfile, as tools/docker/build.sh builds it), so the
# package runs on the same distributions as one built here.
#
# HEAD of this checkout is pushed to HOST:hailstone-remote/src (a clone kept between runs, with its build folder and
# ccache), built there with linux_build.sh, tested there (hailstone_tests in 8 parts at once in the image, without
# the game folder and without the cases that start the real CEF helper, as the nightly's Linux x64 tests), installed,
# and the install comes back to dist/<platform>/hailstone, the tests' logs to REMOTE_LOGS.
#   CPUS         the build's jobs and the container's CPU limit (default: all of HOST's cores, at most 20)
#   CMAKE_ARGS   extra configure options, split at whitespace
#   SYMBOLS_DIR  where the symbol files come back to, as <version>/<platform>/ (default release-symbols)
#   REMOTE_LOGS  where the test logs come back to (default build-<platform>-remote-logs)
# Exits 3 when HOST cannot be reached (a caller may treat that as "not built"), 1 when the build fails, 2 when tests
# fail.
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1
usage="usage: tools/docker/remote_build.sh HOST linux-arm64|linux-x64 [--no-test]"
host=${1:?$usage}
platform=${2:?$usage}
test=1
if [ "${3:-}" = --no-test ]; then test=0; elif [ -n "${3:-}" ]; then echo "$usage"; exit 1; fi
case $platform in linux-arm64) arch=aarch64 ;; linux-x64) arch=x86_64 ;; *) echo "$usage"; exit 1 ;; esac
logs=${REMOTE_LOGS:-build-$platform-remote-logs}
symbols=${SYMBOLS_DIR:-release-symbols}
dir=hailstone-remote/src

ssh_opts=(-o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=30)
remote() { ssh "${ssh_opts[@]}" "$host" "$@"; }

machine=$(remote uname -m 2>/dev/null) || { echo "remote_build: cannot reach $host"; exit 3; }
[ "$machine" = "$arch" ] || { echo "remote_build: $host is $machine, not $arch"; exit 1; }
remote 'command -v podman && command -v git && command -v rsync' > /dev/null ||
    { echo "remote_build: $host needs podman, git and rsync"; exit 1; }

# The commit, pushed as a branch the clone never has checked out (its HEAD stays detached), so any ref here works,
# one GitHub does not have too. git's folder comes along: cmake/BuildInfo.cmake reads the version line from it.
commit=$(git rev-parse HEAD)
remote "[ -d $dir/.git ] || git init -q $dir" || exit 1
GIT_SSH_COMMAND="ssh ${ssh_opts[*]}" git push -q --force "$host:$dir" "$commit:refs/heads/remote-build" ||
    { echo "remote_build: pushing to $host failed"; exit 1; }

cpus=${CPUS:-$(remote nproc)}
[ "$cpus" -gt 20 ] && cpus=20
# Every remote step is one script; a failed step stops it with the step's exit code. ssh joins its arguments into one
# command line for the remote shell, which splits it again, so each argument goes quoted (CMAKE_ARGS holds spaces).
# shellcheck disable=SC2016
remote "bash -s -- $(printf '%q ' "$dir" "$platform" "$cpus" "$test" "${CMAKE_ARGS:-}")" << 'EOF'
set -uo pipefail
dir=$1 platform=$2 cpus=$3 test=$4
read -ra cmake_args <<< "$5"
cd "$dir" || exit 1
git checkout -q -f --detach remote-build || exit 1
git clean -q -ffdx -e "/build-$platform" -e /.docker || exit 1
image=hailstone-compose-linux:24.04-${platform#linux-}
[ "$platform" = linux-x64 ] && image=hailstone-compose-linux:24.04
echo "== remote_build: image $image"
podman build -q -t "$image" -f tools/docker/linux.Dockerfile tools/docker > /dev/null || exit 1
mkdir -p ".docker/ccache/$platform" remote-logs
src=$(pwd -P)
# As compose.yaml's x-build: the checkout at its own path, the owner's user (keep-id: the files stay theirs), a CPU
# limit ninja's jobs follow. The tests run unconfined, as compose.yaml's *-test services: Chromium's sandbox makes user
# namespaces.
run() {
    podman run --rm --userns=keep-id --cpus "$cpus" -v "$src:$src" -w "$src" -e HOME=/tmp \
        -e "CCACHE_DIR=$src/.docker/ccache/$platform" -e "JOBS=$cpus" -e EQ_GAME_DIR= "$@"
}
echo "== remote_build: build ($cpus jobs)"
run "$image" tools/docker/linux_build.sh "build-$platform" ${cmake_args[@]+"${cmake_args[@]}"} || exit 1
if [ "$test" = 1 ]; then
    echo "== remote_build: hailstone_tests"
    run --security-opt seccomp=unconfined "$image" bash -c '
        pids=()
        for k in 1 2 3 4 5 6 7 8; do
            HAILSTONE_TEST_SHARD=$k/8 "$1/hailstone_tests" \
                "-tce=browser host: the CEF helper*,browser host: CEF'\''s other processes*" > "remote-logs/tests-$k.log" 2>&1 &
            pids+=("$!")
        done
        bad=0
        for p in "${pids[@]}"; do wait "$p" || bad=1; done
        exit $bad' _ "build-$platform"
    rc=$?
    grep -ho "test cases: *[0-9]* | *[0-9]* passed | *[0-9]* failed" remote-logs/tests-*.log |
        awk -F"|" '{gsub(/[^0-9]/,"",$1); gsub(/[^0-9]/,"",$3); n=$1; f+=$3} END {print "== remote_build: tests: " n " cases, " f " failed"}'
    [ "$rc" = 0 ] || exit 2
fi
echo "== remote_build: install"
rm -rf "dist/$platform"
run "$image" cmake --install "build-$platform" --prefix "dist/$platform/hailstone" > /dev/null || exit 1
EOF
rc=$?
mkdir -p "$logs"
rsync -a -e "ssh ${ssh_opts[*]}" "$host:$dir/remote-logs/" "$logs/" 2> /dev/null
[ "$rc" = 0 ] || { echo "remote_build: failed on $host (exit $rc)"; exit "$rc"; }

rm -rf "dist/$platform"
mkdir -p "dist/$platform"
rsync -a -e "ssh ${ssh_opts[*]}" "$host:$dir/dist/$platform/hailstone" "dist/$platform/" ||
    { echo "remote_build: copying the install back failed"; exit 1; }
echo "installed dist/$platform/hailstone"
# The symbol files, as build.sh's keep_symbols: never part of dist/, so never in a download.
version=$(remote cat "$dir/build-$platform/symbols/version.txt" 2> /dev/null)
if [ -n "$version" ]; then
    to="$symbols/$version/$platform"
    rm -rf "$to"
    mkdir -p "$to"
    rsync -a -e "ssh ${ssh_opts[*]}" --include='*.debug' --include='*.pdb' --exclude='*' \
        "$host:$dir/build-$platform/symbols/" "$to/" && echo "kept symbols in $to"
else
    echo "warning: no build-$platform/symbols/version.txt on $host, symbols not kept"
fi
