#!/usr/bin/env bash
# Floating point is strict IEEE 754 by default: no fast-math flags, no
# multiply-add fusion, at the default -O3 pipeline and under --release.
# `@fast_math` relaxes one function; `--fast-math` relaxes the whole program.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-float-strict
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURE="$ROOT_DIR/tests/fixtures/float-strict/main.seen"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/float-strict.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/float-strict.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved float-strict artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: strict floating point: $*" >&2
    exit 1
}

build_and_run() {
    local tag=$1 argument
    shift
    local cache_flags=(${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"})
    for argument in "$@"; do
        # A cache hit emits no LLVM IR; the IR assertions need fresh codegen.
        [ "$argument" != --emit-llvm ] || cache_flags=(--no-cache)
    done
    bash "$ATTESTED_SEEN" "$COMPILER" compile "$FIXTURE" "$WORK_DIR/$tag" \
        ${cache_flags[@]+"${cache_flags[@]}"} "$@" >"$WORK_DIR/$tag.compile.log" 2>&1 ||
        { tail -n 60 "$WORK_DIR/$tag.compile.log" >&2; fail "compile $tag"; }
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$tag" \
        >"$WORK_DIR/$tag.out" 2>&1 || true
}

expect_strict() {
    local tag=$1
    grep -Fxq "PASS: float strict" "$WORK_DIR/$tag.out" ||
        { cat "$WORK_DIR/$tag.out" >&2; fail "$tag is not strict"; }
    [ "$(grep -c ': strict$' "$WORK_DIR/$tag.out")" -eq 9 ] ||
        { cat "$WORK_DIR/$tag.out" >&2; fail "$tag: expected nine strict checks"; }
}

# Default pipeline: strict results, and the raw IR carries no relaxing flag
# outside the one decorated function.
build_and_run default --emit-llvm
expect_strict default
IR="$WORK_DIR/default.module0.ll"
[ -s "$IR" ] || fail "raw module IR was not emitted"
awk '/^define /{inside = ($0 ~ /@sumRelaxed\(/)} !inside' "$IR" >"$WORK_DIR/strict.ll"
if grep -E '= *(call|fadd|fsub|fmul|fdiv|frem|fneg|fcmp) +(fast|nnan|ninf|nsz|arcp|contract|afn|reassoc) ' \
    "$WORK_DIR/strict.ll" >"$WORK_DIR/flagged.txt"; then
    head -n 5 "$WORK_DIR/flagged.txt" >&2
    fail "fast-math flags outside @fast_math"
fi
if grep -Eq 'call [a-z ]*double @llvm\.fmuladd' "$WORK_DIR/strict.ll"; then
    fail "multiply-add fusion requested by default"
fi
if grep -Eq '"(unsafe-fp-math|no-nans-fp-math|no-infs-fp-math|no-signed-zeros-fp-math|approx-func-fp-math)"="true"' "$IR"; then
    fail "fast-math function attributes present"
fi
grep -Eq 'f(add|sub|mul|div) double' "$WORK_DIR/strict.ll" ||
    fail "expected plain floating-point instructions in the IR"

# The decorator relaxes exactly its own function.
awk '/^define /{inside = ($0 ~ /@sumRelaxed\(/)} inside' "$IR" >"$WORK_DIR/relaxed.ll"
grep -Eq 'fadd fast double' "$WORK_DIR/relaxed.ll" ||
    fail "@fast_math did not relax its function"

# Release/ThinLTO code generation must not fuse or relax either.
build_and_run release --release
expect_strict release

# The explicit whole-program opt-in relaxes the IR.
build_and_run fast --fast-math --emit-llvm
grep -Eq 'f(add|mul) fast double' "$WORK_DIR/fast.module0.ll" ||
    fail "--fast-math did not relax the program"

echo "PASS: floating point is strict IEEE 754 by default; @fast_math and --fast-math opt in"
