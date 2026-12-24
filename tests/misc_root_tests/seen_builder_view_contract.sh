#!/usr/bin/env bash
# FEL-3123: StringBuilder.view() over the contiguous builder buffer. The view
# reads the bytes in place, and the reference check rejects mutating the
# builder while a view of it is live (E_BORROW_CONFLICT; the check comes from
# safety/borrow and safety/values, so the negative case needs a compiler that
# includes them).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-builder-view-contract

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- \
        bash "$0" "$@"
fi

COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURES="$ROOT_DIR/tests/fixtures/fel-3123-builder-view"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/builder-view.XXXXXX")"
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$WORK_DIR" in
            "$SEEN_ARTIFACT_ROOT"/builder-view.*)
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] && rm -rf -- "$WORK_DIR" ;;
            *) status=1 ;;
        esac
    else
        echo "Preserved builder view artifacts: $WORK_DIR" >&2
    fi
    exit "$status"
}
trap cleanup EXIT
fail() { echo "FAIL: FEL-3123 builder view: $*" >&2; exit 1; }

seen() {
    timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

# 1. A view reads the bytes in place, before and after growth and reuse,
#    in the fast build and under ASan/UBSan.
for flags in "--fast" "--fast --sanitize address" "--fast --sanitize undefined"; do
    label=$(printf '%s' "$flags" | tr -c 'a-z' '_')
    binary="$WORK_DIR/view_reads$label"
    # shellcheck disable=SC2086
    seen compile "$FIXTURES/happy/view_reads.seen" "$binary" $flags ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        >"$WORK_DIR/compile$label.log" 2>&1 ||
        { tail -n 30 "$WORK_DIR/compile$label.log" >&2; fail "view_reads did not compile ($flags)"; }
    if [ "$flags" = "--fast --sanitize address" ]; then
        ASAN_OPTIONS=detect_leaks=0 timeout --foreground --kill-after=5s 120s \
            bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
            --target-root "$WORK_DIR" --compile-log "$WORK_DIR/compile$label.log" -- "$binary" \
            >"$WORK_DIR/run$label.log" 2>&1 ||
            { tail -n 30 "$WORK_DIR/run$label.log" >&2; fail "view_reads failed at run time ($flags)"; }
    else
        ASAN_OPTIONS=detect_leaks=0 timeout --foreground --kill-after=5s 120s "$binary" \
            >"$WORK_DIR/run$label.log" 2>&1 ||
            { tail -n 30 "$WORK_DIR/run$label.log" >&2; fail "view_reads failed at run time ($flags)"; }
    fi
    grep -Fxq "PASS: StringBuilder.view() reads the builder's bytes in place" \
        "$WORK_DIR/run$label.log" || fail "view_reads did not pass ($flags)"
done

# 1b. A let-bound view is not copied, but every consumer that keeps the
#     String (field, owning parameter, array, var, returned clone) holds its
#     own copy after the builder is reused (0.24 WP-4A), in the fast build
#     and under ASan/UBSan.
for flags in "--fast" "--fast --sanitize address" "--fast --sanitize undefined"; do
    label=$(printf '%s' "$flags" | tr -c 'a-z' '_')
    binary="$WORK_DIR/view_binding$label"
    # shellcheck disable=SC2086
    seen compile "$FIXTURES/happy/view_binding_escapes.seen" "$binary" $flags ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        >"$WORK_DIR/compile_binding$label.log" 2>&1 ||
        { tail -n 30 "$WORK_DIR/compile_binding$label.log" >&2; fail "view_binding_escapes did not compile ($flags)"; }
    if [ "$flags" = "--fast --sanitize address" ]; then
        timeout --foreground --kill-after=5s 120s \
            bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
            --target-root "$WORK_DIR" --compile-log "$WORK_DIR/compile_binding$label.log" -- "$binary" \
            >"$WORK_DIR/run_binding$label.log" 2>&1 ||
            { tail -n 30 "$WORK_DIR/run_binding$label.log" >&2; fail "view_binding_escapes failed at run time ($flags)"; }
    else
        timeout --foreground --kill-after=5s 120s "$binary" \
            >"$WORK_DIR/run_binding$label.log" 2>&1 ||
            { tail -n 30 "$WORK_DIR/run_binding$label.log" >&2; fail "view_binding_escapes failed at run time ($flags)"; }
    fi
    grep -Fxq "PASS: a let-bound builder view copies only where it escapes" \
        "$WORK_DIR/run_binding$label.log" || fail "view_binding_escapes did not pass ($flags)"
done
# The binding itself takes no copy: viewLength's IR has no String take.
ir_dir="$WORK_DIR/view_binding_ir"
mkdir -p "$ir_dir"
seen compile "$FIXTURES/happy/view_binding_escapes.seen" "$WORK_DIR/view_binding_ir.bin" \
    --fast --no-cache --emit-module-ir-dir "$ir_dir" --stop-after-ir \
    >"$WORK_DIR/compile_binding_ir.log" 2>&1 ||
    { tail -n 30 "$WORK_DIR/compile_binding_ir.log" >&2; fail "view_binding_escapes IR did not compile"; }
body=$(awk '/^define .*@viewLength\(/{p=1} p{print} p&&/^}/{exit}' "$ir_dir"/*.ll)
[ -n "$body" ] || fail "viewLength was not found in the emitted IR"
if printf '%s\n' "$body" | grep -Eq '@__seen_str_take|@seen_str_own_view'; then
    printf '%s\n' "$body" >&2
    fail "a let-bound builder view was copied"
fi

# 2. Mutating the builder while a view is live is rejected.
log="$WORK_DIR/mutate_while_view_live.log"
if seen check "$FIXTURES/invalid/mutate_while_view_live.seen" >"$log" 2>&1; then
    fail "mutate_while_view_live was accepted"
fi
grep -Fq E_BORROW_CONFLICT "$log" ||
    { tail -n 30 "$log" >&2; fail "mutate_while_view_live was rejected without E_BORROW_CONFLICT"; }

echo "PASS: StringBuilder.view() reads in place; let-bound views copy only on escape; mutation under a live view is rejected"
