#!/usr/bin/env bash
# Concurrent seen_gpu_init / seen_gpu_shutdown (tests/compiler_regressions/
# gpu_init_race.c), plain and UBSan, against the real Vulkan device when one
# exists: the old unsynchronised init crashed there in 5 of 5 runs. No TSan
# leg: GPU drivers do not survive TSan, and this capped scope's address-space
# limit disables it (the repo's TSan tests need the provisioned finite TSan
# SDK, see seen_cli_thread_admission.sh).
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-gpu-init-race
if [ "${SEEN_CAPPED_PLATFORM_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" --platform "$SCOPE" -- bash "$0"
fi
bash "$CAP" --verify-platform-active "$SCOPE"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/gpu-init-race.XXXXXX")"
if ! printf '#include <vulkan/vulkan.h>\nint main(void){return vkCreateInstance==0;}\n' |
    clang -x c - -lvulkan -o "$WORK/probe" >/dev/null 2>&1; then
    echo "SKIP: GPU init race needs Vulkan headers and libvulkan"
    exit 0
fi
echo "GPU init race evidence: $WORK"
ulimit -c 0
# Bound Mesa Lavapipe worker threads so software Vulkan stays within the
# verified pids.max=24 task ceiling alongside the racing init/shutdown threads.
export LP_NUM_THREADS=1
for mode in plain undefined; do
    flags=()
    if [ "$mode" != plain ]; then flags=(-fsanitize="$mode" -fno-sanitize-recover=all); fi
    (
        set -x
        clang -std=gnu11 -O1 -g -pthread "${flags[@]}" \
            -I "$ROOT/seen_runtime" "$ROOT/tests/compiler_regressions/gpu_init_race.c" \
            "$ROOT/seen_runtime/seen_runtime.c" "$ROOT/seen_runtime/seen_region.c" \
            -o "$WORK/$mode" -lvulkan -lm -ldl
    ) >"$WORK/$mode.compile.log" 2>&1
    timeout --foreground --kill-after=5s 300s "$WORK/$mode"
done
