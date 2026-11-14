#!/usr/bin/env bash
# Narrow scalar fields keep the LLVM type of their Seen type (UInt16 is i16,
# Float32 is float) in every expression consumer, and call arguments take the
# declared width of a numeric parameter. Covers signed/unsigned 8/16/32-bit
# and Float32 fields through direct, repr(C), Array element and imported paths.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-narrow-scalar-abi
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
FIXTURE="$ROOT_DIR/tests/fixtures/narrow-scalar-abi/main.seen"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/narrow-scalar-abi.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/narrow-scalar-abi.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved narrow scalar ABI artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

run_compiler() {
    timeout --foreground --kill-after=10s 900s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

for profile in fast release; do
    binary="$WORK_DIR/narrow-$profile"
    log="$WORK_DIR/narrow-$profile.log"
    flags=(--no-cache --frozen --target-cpu=x86-64 --jobs 1 --opt-jobs 1
        --emit-module-ir-dir "$WORK_DIR/narrow-$profile-ir")
    if [ "$profile" = release ]; then
        flags+=(--release --lto=thin)
    else
        flags+=(--fast)
    fi
    run_compiler check "$FIXTURE" >"$log" 2>&1 || {
        tail -n 40 "$log" >&2; exit 1; }
    run_compiler compile "$FIXTURE" "$binary" "${flags[@]}" >>"$log" 2>&1 || {
        tail -n 40 "$log" >&2; exit 1; }
    status=0
    timeout --foreground --kill-after=5s 60s "$binary" >>"$log" 2>&1 || status=$?
    if [ "$status" -ne 0 ]; then
        echo "FAIL: $profile narrow scalar fixture exited with status $status" >&2
        tail -n 20 "$log" >&2
        exit 1
    fi
    grep -Fxq 'PASS: narrow scalar fields keep their expression ABI' "$log"
done

echo 'PASS: narrow scalar expression ABI'
