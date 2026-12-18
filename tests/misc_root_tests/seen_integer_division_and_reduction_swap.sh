#!/usr/bin/env bash
# Integer `/` and `%` truncate for literal powers of two as for any divisor,
# `x / x` still traps on zero, and swapped reduction nests keep the exact bits,
# the trap position and the plain path of the source.
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-division-reduction-swap
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
WORK="$(mktemp -d "$SEEN_ARTIFACT_ROOT/division-swap.XXXXXX")"
fail() { echo "FAIL: $*" >&2; exit 1; }
build() { # <source> <name> <flags...>
    local source=$1 name=$2; shift 2
    bash "$ATTESTED" "$COMPILER" compile "$ROOT/$source" "$WORK/$name" --no-cache "$@" \
        >"$WORK/$name.build" 2>&1 || { tail -20 "$WORK/$name.build" >&2; fail "compile $name"; }
}
passes() { # <name> <line>
    "$WORK/$1" >"$WORK/$1.out" 2>&1 || { cat "$WORK/$1.out" >&2; fail "run $1"; }
    grep -Fxq -- "$2" "$WORK/$1.out" || { cat "$WORK/$1.out" >&2; fail "output of $1"; }
}
traps() { # <name> <message part>: prints "before", never "after", and stops
    local status=0
    "$WORK/$1" >"$WORK/$1.out" 2>&1 || status=$?
    [ "$status" -ne 0 ] || fail "$1 did not stop"
    grep -Fxq before "$WORK/$1.out" || fail "$1 lost the output before the trap"
    ! grep -Fxq after "$WORK/$1.out" || fail "$1 ran past the trap"
    grep -Fq -- "$2" "$WORK/$1.out" || { cat "$WORK/$1.out" >&2; fail "trap of $1"; }
}
F=tests/fixtures/reduction-swap
for mode in --fast --release; do
    build tests/codegen/test_integer_division_sign.seen "division$mode" "$mode"
    passes "division$mode" "PASS: integer division truncates for every divisor"
    build tests/codegen/test_self_division_by_zero.seen "self$mode" "$mode"
    traps "self$mode" "integer division by zero"
    build "$F/exact.seen" "exact$mode" "$mode"
    passes "exact$mode" "PASS: swapped reductions keep every bit"
    build "$F/trap.seen" "trap$mode" "$mode"
    traps "trap$mode" "trap.seen:12"
    build "$F/nest.seen" "nest$mode" "$mode"
    passes "nest$mode" "PASS: loop nest versions agree"
    build "$F/nest_trap.seen" "nesttrap$mode" "$mode"
    traps "nesttrap$mode" "nest_trap.seen:11"
    build "$F/empty_divisor.seen" "empty$mode" "$mode"
    passes "empty$mode" "empty 0"
done
# The swap really happened, and only on nests of the shape.
mkdir -p "$WORK/ir"
bash "$ATTESTED" "$COMPILER" compile "$ROOT/$F/exact.seen" "$WORK/ir-only" --fast --no-cache \
    --emit-module-ir-dir "$WORK/ir" --stop-after-ir >"$WORK/ir.log" 2>&1 || fail "emit IR"
[ "$(cat "$WORK"/ir/*.ll | grep -c '; reduction-swap:')" -eq 3 ] || fail "expected three swapped nests"
mkdir -p "$WORK/nest-ir"
bash "$ATTESTED" "$COMPILER" compile "$ROOT/$F/nest.seen" "$WORK/nest-only" --fast --no-cache \
    --emit-module-ir-dir "$WORK/nest-ir" --stop-after-ir >"$WORK/nest-ir.log" 2>&1 || fail "emit nest IR"
# pairs and step qualify; `hidden` shadows its counter and must not.
[ "$(cat "$WORK"/nest-ir/*.ll | grep -c '; loop-nest-version:')" -eq 2 ] || fail "expected two nest versions"
echo "PASS: integer division semantics and exact loop rewrites"
