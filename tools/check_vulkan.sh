#!/bin/bash
# Hidden-window Vulkan cases only. See docs/ci.md "Vulkan validation runs".
set -euo pipefail

usage() {
  echo "Usage: tools/check_vulkan.sh [--logs DIR] [--timeout SECONDS] [--gpu-assisted] [--skip-missing-layer] [BUILD_DIR]"
}
modes=(core sync)
logs=
limit=300
skip_missing=0
while [ $# -gt 0 ]; do
  case "$1" in
    --logs) logs=${2:?missing log directory}; shift 2 ;;
    --timeout) limit=${2:?missing timeout}; shift 2 ;;
    --gpu-assisted) modes=(core sync gpu-assisted); shift ;;
    --skip-missing-layer) skip_missing=1; shift ;;
    -h|--help) usage; exit 0 ;;
    -*) usage >&2; exit 2 ;;
    *) break ;;
  esac
done
if [ $# -gt 1 ] || ! [[ $limit =~ ^[1-9][0-9]*$ ]]; then usage >&2; exit 2; fi
build=${1:-build}
tests=$build/hailstone_tests
shaders=${HAILSTONE_TEST_SHADER_DIR:-$build/shaders}
if [ ! -x "$tests" ] || [ ! -s "$shaders/zone.vert.spv" ]; then
  echo "Missing hailstone_tests or compiled shaders. Build the hailstone_tests target first." >&2
  exit 2
fi
if [ -z "$logs" ]; then logs=$(mktemp -d "$build/vulkan-checks.XXXXXX"); fi
mkdir -p "$logs"
echo "Vulkan logs in $logs" >&2

# Ask the layer itself for its startup settings. Old SDKs list feature names, newer ones list
# enabled checks. Verify both which pass ran and that sync and GPU instrumentation stayed separate.
mode_active() {
  local log=$1 sync=$2 gpu=$3
  local sync_pattern='Current Enables:.*ENABLE_SYNCHRONIZATION_VALIDATION_EXT| - Synchronization$'
  local gpu_pattern='Current Enables:.*ENABLE_GPU_ASSISTED_EXT| - GPU-AV$'
  grep -aqE 'Current Disables:| - Core Checks$' "$log" || return 1
  if grep -aqE 'Current Disables:.*DISABLE_(ALL|CORE_CHECKS)_EXT' "$log"; then return 1; fi
  if grep -aqE "$sync_pattern" "$log"; then [ "$sync" = 1 ] || return 1; else [ "$sync" = 0 ] || return 1; fi
  if grep -aqE "$gpu_pattern" "$log"; then [ "$gpu" = 1 ] || return 1; else [ "$gpu" = 0 ] || return 1; fi
  if [ "$gpu" = 1 ] && grep -aiqE '(GPU-AV|GPU.assisted validation).*(aborted|disabled|not supported|failed to initialize)' "$log"; then
    return 1
  fi
  return 0
}

failed=0
for mode in "${modes[@]}"; do
  log=$logs/$mode.log
  sync=0 gpu=0 rc=0
  if [ "$mode" = sync ]; then sync=1; fi
  if [ "$mode" = gpu-assisted ]; then gpu=1; fi
  # Legacy enables/disables override the separate settings. Keep the settings local to each run.
  env -u VK_LAYER_ENABLES -u VK_LAYER_DISABLES -u HAILSTONE_TEST_SHARD \
    HAILSTONE_TEST_SHADER_DIR="$shaders" HAILSTONE_TEST_LOG=1 HAILSTONE_TEST_TRACE=1 \
    VK_LAYER_VALIDATE_CORE=1 VK_LAYER_VALIDATE_SYNC="$sync" VK_LAYER_GPUAV_ENABLE="$gpu" \
    VK_LAYER_REPORT_FLAGS=info,warn,error VK_LAYER_LOG_FILENAME=stdout \
    VK_LAYER_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG \
    timeout -k 10 "$limit" "$tests" -tc='Vulkan renderer*' --no-colors > "$log" 2>&1 || rc=$?

  # Any new renderer case joins this filter. Guard against empty or stale binaries that run only
  # the policy tests. The renderer currently registers two policy and five device cases.
  cases=$(grep -acF '[test] Vulkan renderer:' "$log" || true)
  warnings=$(grep -acF '[warn] vulkan:' "$log" || true)
  if [ "$rc" != 0 ] || [ "$cases" -lt 7 ] || ! grep -aqF '[doctest] Status: SUCCESS' "$log"; then
    echo "FAIL Vulkan $mode ($cases cases, exit $rc, $mode.log)"
  elif grep -aqE '\[error\] vulkan:|Validation Error:' "$log"; then
    echo "FAIL Vulkan $mode (validation errors, $mode.log)"
  elif grep -aqF 'validation requested but VK_LAYER_KHRONOS_validation is not installed' "$log"; then
    if [ "$mode" = core ] && [ "$skip_missing" = 1 ]; then
      echo "SKIP Vulkan validation (VK_LAYER_KHRONOS_validation missing)"
      exit 77
    fi
    echo "FAIL Vulkan $mode (VK_LAYER_KHRONOS_validation missing, $mode.log)"
    exit 1
  elif ! grep -aq 'Vulkan instance extensions: .*VK_EXT_debug_utils' "$log" || ! mode_active "$log" "$sync" "$gpu"; then
    echo "FAIL Vulkan $mode (could not confirm requested validation, $mode.log)"
  else
    echo "PASS Vulkan $mode ($cases cases, $warnings validation warnings)"
    continue
  fi
  failed=1
done
exit "$failed"
