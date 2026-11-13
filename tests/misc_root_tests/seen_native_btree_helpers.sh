#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-native-btree-helpers
if [ "${SEEN_CAPPED_PLATFORM_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" --platform "$SCOPE" -- bash "$0"
fi
bash "$CAP" --verify-platform-active "$SCOPE"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/native-btree.XXXXXX")"
echo "Ordered-map helper evidence: $WORK"
export SEEN_STRING_RC=1
for mode in plain undefined address; do
    flags=()
    if [ "$mode" != plain ]; then flags=(-fsanitize="$mode" -fno-sanitize-recover=all); fi
    (
        set -x
        clang -std=gnu11 -O1 -g -pthread "${flags[@]}" \
        -I "$ROOT/seen_runtime" "$ROOT/tests/compiler_regressions/native_btree_helpers.c" \
        "$ROOT/seen_runtime/seen_region.c" -o "$WORK/$mode" -lm -ldl
    ) >"$WORK/$mode.compile.log" 2>&1
    if [ "$mode" = address ]; then
        bash "$ROOT/scripts/run_asan_in_hard_memory_scope.sh" \
            --target-root "$WORK" --compile-log "$WORK/$mode.compile.log" -- "$WORK/$mode"
    else
        timeout --foreground --kill-after=5s 180s "$WORK/$mode"
    fi
done

for invalid in remove position duplicate; do
    status=0
    timeout --foreground --kill-after=5s 30s "$WORK/plain" "$invalid" >"$WORK/$invalid.log" 2>&1 || status=$?
    [ "$status" -eq 134 ] && grep -Fq 'Seen runtime error:' "$WORK/$invalid.log" || {
        echo "FAIL: invalid ordered-map $invalid did not reach its runtime precondition (status=$status)" >&2
        exit 1
    }
done
