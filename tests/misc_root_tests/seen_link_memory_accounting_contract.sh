#!/usr/bin/env bash
# Link memory accounting: seen_memory_used_bytes counts live link objects,
# not link slab capacity, which seen_memory_reserved_bytes reports (as for
# pool slabs). A create/free cycle returns used bytes to the baseline taken
# before the first link allocation, and an unfreed link object stays counted.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-link-memory-accounting
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
# The Seen fixture follows the full memory-safety rules.
unset SEEN_INTERNAL_UNMIGRATED_TESTS
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/link-memory-accounting.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK" in
        "$SEEN_ARTIFACT_ROOT"/link-memory-accounting.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK" ] && [ ! -L "$WORK" ] && rm -rf -- "$WORK"
            else
                echo "Preserved link accounting artifacts: $WORK" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

# Runtime level, under the address sanitizer: every size class, cycles and a
# deliberately unfreed object.
(
    set -x
    clang -O1 -g -fsanitize=address -fno-omit-frame-pointer \
    -I "$ROOT_DIR/seen_runtime" \
    "$ROOT_DIR/tests/fixtures/link_memory_accounting_runtime.c" \
    "$ROOT_DIR/seen_runtime/seen_runtime.c" -pthread -ldl -lm \
    -o "$WORK/link-accounting-asan"
) >"$WORK/link-accounting-compile.log" 2>&1
timeout --foreground --kill-after=5s 120s \
    bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
    --target-root "$WORK" --compile-log "$WORK/link-accounting-compile.log" \
    -- "$WORK/link-accounting-asan" \
    >"$WORK/link-accounting.log" 2>&1 || {
        tail -c 32768 "$WORK/link-accounting.log" >&2
        exit 1
    }
grep -Fq 'PASS: link objects are used bytes, link slab capacity is reserve' \
    "$WORK/link-accounting.log"

# Seen level: @linkable objects and links, baseline before the first link.
source="$ROOT_DIR/tests/memory/test_link_memory_accounting.seen"
for profile in fast release; do
    flags=(${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"})
    if [ "$profile" = fast ]; then flags+=(--fast); else flags+=(--release); fi
    binary="$WORK/link-accounting-$profile"
    log="$WORK/link-accounting-$profile.log"
    timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" compile "$source" "$binary" \
        "${flags[@]}" >"$log" 2>&1 || {
            tail -n 60 "$log" >&2
            echo "FAIL: $source did not compile ($profile)" >&2
            exit 1
        }
    timeout --foreground --kill-after=5s 60s "$binary" >>"$log" 2>&1 || {
        tail -n 60 "$log" >&2
        echo "FAIL: link accounting program failed ($profile)" >&2
        exit 1
    }
    grep -Fxq 'checksum=4950' "$log"
    grep -Fxq 'PASS' "$log"
done
echo 'PASS: link memory accounting counts live objects, not slab capacity'
