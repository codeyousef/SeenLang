#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-native-option-owned-handle
if [ "${SEEN_CAPPED_PLATFORM_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" --platform "$SCOPE" -- bash "$0"
fi
bash "$CAP" --verify-platform-active "$SCOPE"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/native-option-owned-handle.XXXXXX")"
trap 'status=$?; [ "$status" -ne 0 ] || rm -rf -- "$WORK"; exit "$status"' EXIT
for mode in plain undefined address; do
    flags=()
    if [ "$mode" != plain ]; then flags=(-fsanitize="$mode" -fno-sanitize-recover=all); fi
    (
        set -x
        clang -std=gnu11 -O1 -g -pthread "${flags[@]}" \
            -I "$ROOT/seen_runtime" "$ROOT/tests/compiler_regressions/native_option_owned_handle.c" \
            "$ROOT/seen_runtime/seen_region.c" -o "$WORK/$mode" -lm -ldl
    ) >"$WORK/$mode.compile.log" 2>&1
    if [ "$mode" = address ]; then
        bash "$ROOT/scripts/run_asan_in_hard_memory_scope.sh" \
            --target-root "$WORK" --compile-log "$WORK/$mode.compile.log" -- "$WORK/$mode" valid
    else
        timeout --foreground --kill-after=5s 180s "$WORK/$mode" valid
    fi
    for invalid in null-slot empty-slot none null-payload bad-tag detach-empty detach-none detach-null-payload detach-bad-tag; do
        status=0
        if [ "$mode" = address ]; then
            bash "$ROOT/scripts/run_asan_in_hard_memory_scope.sh" \
                --target-root "$WORK" --compile-log "$WORK/$mode.compile.log" -- "$WORK/$mode" "$invalid" \
                >"$WORK/$mode-$invalid.log" 2>&1 || status=$?
        else
            timeout --foreground --kill-after=5s 180s "$WORK/$mode" "$invalid" \
                >"$WORK/$mode-$invalid.log" 2>&1 || status=$?
        fi
        case "$status" in
            0) echo "FAIL: owned nullable $invalid precondition was accepted" >&2; exit 1 ;;
            124|125|126|127|137|143) exit "$status" ;;
        esac
        case "$invalid" in
            detach-*) function=seen_option_detach_owned_handle ;;
            *) function=seen_option_take_owned_handle ;;
        esac
        grep -Fq "$function requires an owned Some class handle" "$WORK/$mode-$invalid.log"
    done
done
