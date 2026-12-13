#!/usr/bin/env bash
# FEL-3121: null safety is on by default and integer overflow is defined.
#
# User programs must stop with a message and a source location when a null
# object handle is dereferenced (field access, method call, indexing), wrap on
# integer overflow at the default -O3 pipeline, stop on division by zero, and
# There is no opt-out flag for null traps, and
# `--panic-on-overflow` turns overflow into a trap. At compile time, null is
# only a value of `T?`, a `T?` must be checked before use (smart casts, `?.`,
# `?:`), and a local must be assigned on every path before it is read. The
# run-time null trap is the defence for code the checker does not cover yet;
# its fixtures live in the repository's unmigrated test tree on purpose.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-safety-defaults
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURES="$ROOT_DIR/tests/fixtures/fel-3121"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/safety-defaults.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/safety-defaults.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved safety-defaults artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: FEL-3121 safety defaults: $*" >&2
    exit 1
}

# Every fixture compiles with all 0.23 rules on. Null through a non-nullable
# type is rejected at compile time (null_field, null_method, null_index,
# null_chain); the run-time null trap stays reachable only through unsafe code
# that turns a null raw pointer into an object handle (null_unsafe_*).

# compile <name> <output-tag> [compiler flags...]
compile() {
    local name=$1 tag=$2
    shift 2
    if ! \
        timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" compile "$FIXTURES/$name.seen" \
        "$WORK_DIR/$tag" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} "$@" >"$WORK_DIR/$tag.compile.log" 2>&1; then
        tail -n 60 "$WORK_DIR/$tag.compile.log" >&2
        fail "$name did not compile ($*)"
    fi
}

# run <output-tag>: records stdout, stderr and the exit status.
run() {
    local tag=$1 status=0
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$tag" \
        >"$WORK_DIR/$tag.out" 2>"$WORK_DIR/$tag.err" || status=$?
    echo "$status" >"$WORK_DIR/$tag.status"
}

expect_out() {
    grep -Fxq -- "$2" "$WORK_DIR/$1.out" ||
        { cat "$WORK_DIR/$1.out" "$WORK_DIR/$1.err" >&2
          fail "$1: missing output line: $2"; }
}

refuse_out() {
    if grep -Fq -- "$2" "$WORK_DIR/$1.out"; then
        cat "$WORK_DIR/$1.out" >&2
        fail "$1: continued past the trap: $2"
    fi
}

# expect_trap <output-tag> <stderr text>: aborted with the message.
expect_trap() {
    local tag=$1 text=$2 status
    status=$(cat "$WORK_DIR/$tag.status")
    grep -Fq -- "$text" "$WORK_DIR/$tag.err" ||
        { cat "$WORK_DIR/$tag.out" "$WORK_DIR/$tag.err" >&2
          fail "$tag: expected trap message: $text (exit $status)"; }
    [ "$status" -eq 134 ] || fail "$tag: expected abort status 134, got $status"
}

# expect_rejected <name> <diagnostic code>: the compiler refuses the program.
expect_rejected() {
    local name=$1 code=$2
    if \
        timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" compile "$FIXTURES/$name.seen" \
        "$WORK_DIR/$name" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$WORK_DIR/$name.compile.log" 2>&1; then
        fail "$name compiled, expected $code"
    fi
    grep -Fq -- "$code" "$WORK_DIR/$name.compile.log" ||
        { tail -n 40 "$WORK_DIR/$name.compile.log" >&2
          fail "$name: rejected without $code"; }
    [ ! -e "$WORK_DIR/$name" ] || fail "$name: rejected program left a binary"
}

# expect_rejected_at <name> <code> <line:column>...: rejected with exactly one
# <code> diagnostic per listed source position, and no other error.
expect_rejected_at() {
    local name=$1 code=$2 position count
    shift 2
    expect_rejected "$name" "$code"
    count=$(sed 's/\x1b\[[0-9;]*m//g' "$WORK_DIR/$name.compile.log" | grep -c '^error\[' || true)
    [ "$count" -eq "$#" ] ||
        { tail -n 40 "$WORK_DIR/$name.compile.log" >&2
          fail "$name: expected $# error(s), got $count"; }
    for position in "$@"; do
        grep -Fq -- "fel-3121/$name.seen:$position" "$WORK_DIR/$name.compile.log" ||
            { tail -n 40 "$WORK_DIR/$name.compile.log" >&2
              fail "$name: no $code at $position"; }
    done
}

# --- Null through a non-nullable type is a compile-time error -------------
expect_rejected_at null_field E_NULL_NOT_ALLOWED 9:5
expect_rejected_at null_method E_NULL_NOT_ALLOWED 16:5
expect_rejected_at null_index E_NULL_NOT_ALLOWED 9:5 21:5
expect_rejected_at null_chain E_NULL_NOT_ALLOWED 8:5

# --- Null handles made in unsafe code trap at run time --------------------
compile null_unsafe_field null_field
run null_field
expect_out null_field "present balance: 40"
expect_out null_field "before null field access"
refuse_out null_field "after null field access"
expect_trap null_field \
    "PANIC: null dereference: field access on a null object at seenlang/tests/fixtures/fel-3121/null_unsafe_field.seen:29"

compile null_unsafe_method null_method
run null_method
expect_out null_method "live bump: 11"
expect_out null_method "before null method call"
refuse_out null_method "after null method call"
expect_trap null_method \
    "PANIC: null dereference: method call on a null object at seenlang/tests/fixtures/fel-3121/null_unsafe_method.seen:36"

compile null_unsafe_index null_index
run null_index
expect_out null_index "real element: 11"
expect_out null_index "before null indexing"
refuse_out null_index "after null indexing"
expect_trap null_index \
    "PANIC: null dereference: indexing on a null object at seenlang/tests/fixtures/fel-3121/null_unsafe_index.seen:23"

compile null_unsafe_chain null_chain
run null_chain
expect_out null_chain "second: 2"
expect_out null_chain "before null chain"
refuse_out null_chain "after null chain"
expect_trap null_chain \
    "PANIC: null dereference: field access on a null object at seenlang/tests/fixtures/fel-3121/null_unsafe_chain.seen:20"

# --- The release pipeline traps too ---------------------------------------
compile null_unsafe_field null_field_release --release
run null_field_release
expect_out null_field_release "present balance: 40"
refuse_out null_field_release "after null field access"
expect_trap null_field_release \
    "PANIC: null dereference: field access on a null object at seenlang/tests/fixtures/fel-3121/null_unsafe_field.seen:29"

# --- Integer overflow wraps deterministically at -O3 ----------------------
compile overflow_wrap overflow_wrap
run overflow_wrap
[ "$(cat "$WORK_DIR/overflow_wrap.status")" -eq 0 ] ||
    { cat "$WORK_DIR/overflow_wrap.err" >&2; fail "overflow_wrap did not exit 0"; }
expect_out overflow_wrap "min: -9223372036854775808"
expect_out overflow_wrap "steps until wrap: 6"
expect_out overflow_wrap "negation class: 1"
expect_out overflow_wrap "negated min: -9223372036854775808"
expect_out overflow_wrap "abs of min is negative: yes"
expect_out overflow_wrap "max + 1 < max: yes"
expect_out overflow_wrap "scale twice: 12884901888"
expect_out overflow_wrap "count down: 5"
expect_out overflow_wrap "min / -1: -9223372036854775808"
expect_out overflow_wrap "min % -1: 0"
expect_out overflow_wrap "max * 2: -2"
expect_out overflow_wrap "min - 1: 9223372036854775807"

# The release pipeline must agree with the default one.
compile overflow_wrap overflow_wrap_release --release
run overflow_wrap_release
cmp -s "$WORK_DIR/overflow_wrap.out" "$WORK_DIR/overflow_wrap_release.out" ||
    { diff "$WORK_DIR/overflow_wrap.out" "$WORK_DIR/overflow_wrap_release.out" >&2 || true
      fail "release build wraps differently from the default build"; }

# --- --panic-on-overflow traps -------------------------------------------
compile overflow_panic overflow_panic --panic-on-overflow
run overflow_panic
expect_out overflow_panic "before overflow"
refuse_out overflow_panic "after overflow"
expect_trap overflow_panic "PANIC: integer overflow in add"

# The checked build (--checked) traps overflow too; --release stays wrapping.
compile overflow_panic overflow_panic_checked --checked
run overflow_panic_checked
refuse_out overflow_panic_checked "after overflow"
expect_trap overflow_panic_checked "PANIC: integer overflow in add"

compile overflow_panic overflow_panic_default
run overflow_panic_default
expect_out overflow_panic_default "steps: 6"
expect_out overflow_panic_default "after overflow"

# The audited test_overflow_panic program (test audit 2026-11): it used to
# produce IR that opt rejected under --panic-on-overflow.
OVERFLOW_PANIC_TEST="$ROOT_DIR/tests/misc_root_tests/test_overflow_panic.seen"
for mode in trap wrap; do
    flags=()
    [ "$mode" = trap ] && flags=(--panic-on-overflow)
    timeout --foreground --kill-after=00s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" compile "$OVERFLOW_PANIC_TEST" \
        "$WORK_DIR/audit_overflow_$mode" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} "${flags[@]}" \
        >"$WORK_DIR/audit_overflow_$mode.compile.log" 2>&1 ||
        { tail -n 40 "$WORK_DIR/audit_overflow_$mode.compile.log" >&2
          fail "test_overflow_panic.seen did not compile ($mode)"; }
    run "audit_overflow_$mode"
done
expect_out audit_overflow_trap "Max Int: 9223372036854775807"
refuse_out audit_overflow_trap "Result after overflow"
expect_trap audit_overflow_trap "PANIC: integer overflow in add: 9223372036854775807 + 1"
expect_out audit_overflow_wrap "Result after overflow: -9223372036854775808"

# --- Wrapping-by-design code never traps ---------------------------------
# Hashes, random generators and wrapping*/saturating* use the runtime
# wrapping primitives, so the checked build prints exactly the default
# build's values (pinned against an independent model of 64-bit wrapping).
compile wrapping_checked wrapping_checked_default
compile wrapping_checked wrapping_checked_checked --checked
for tag in wrapping_checked_default wrapping_checked_checked; do
    status=0
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$tag" \
        "$WORK_DIR/$tag.hash-input" >"$WORK_DIR/$tag.out" \
        2>"$WORK_DIR/$tag.err" || status=$?
    [ "$status" -eq 0 ] ||
        { cat "$WORK_DIR/$tag.out" "$WORK_DIR/$tag.err" >&2
          fail "$tag exited $status"; }
done
cmp -s "$WORK_DIR/wrapping_checked_default.out" \
    "$WORK_DIR/wrapping_checked_checked.out" ||
    { diff "$WORK_DIR/wrapping_checked_default.out" \
        "$WORK_DIR/wrapping_checked_checked.out" >&2 || true
      fail "checked build changed wrapping-by-design results"; }
expect_out wrapping_checked_checked "wrappingMul: 2859235813007982803"
expect_out wrapping_checked_checked "wrappingNeg: -9223372036854775808"
expect_out wrapping_checked_checked "saturatingSub: 9223372036854775807"
expect_out wrapping_checked_checked "hashInt: 7974579925684584448"
expect_out wrapping_checked_checked "hashString: -5158029265088547939"
expect_out wrapping_checked_checked "combineHashes: 1172065857891757398"
expect_out wrapping_checked_checked "pcg 3: 1933899226229937945"
expect_out wrapping_checked_checked "lcg 3: -596853068"
expect_out wrapping_checked_checked "xorshift 3: -7739807504440814400"
expect_out wrapping_checked_checked "file hash: -5428274291685864053"
expect_out wrapping_checked_checked "done"

# --- Division by zero traps ----------------------------------------------
compile div_zero div_zero
run div_zero
expect_out div_zero "ratio: 25"
expect_out div_zero "remainder: 2"
expect_out div_zero "before division by zero"
refuse_out div_zero "after division by zero"
expect_trap div_zero "PANIC: integer division by zero at seenlang/tests/fixtures/fel-3121/div_zero.seen:3"

# --- Compile-time rejections ---------------------------------------------
# expect_rejections <name> <code> <count>: every line marked BAD is reported.
expect_rejections() {
    local name=$1 code=$2 expected=$3 found
    expect_rejected "strict/$name" "$code"
    found=$(grep -c -- "$code" "$WORK_DIR/strict/$name.compile.log" || true)
    [ "$found" -ge "$expected" ] ||
        { cat "$WORK_DIR/strict/$name.compile.log" >&2
          fail "$name: expected $expected $code diagnostics, found $found"; }
}
mkdir -p "$WORK_DIR/strict"
expect_rejections nullable_unchecked E_NULLABLE_UNCHECKED 1
grep -Fq "'found' has type" "$WORK_DIR/strict/nullable_unchecked.compile.log" ||
    fail "nullable diagnostic does not name the binding"
expect_rejections null_not_allowed E_NULL_NOT_ALLOWED 7
expect_rejections null_declared_option E_NULL_NOT_ALLOWED 1
expect_rejections nullable_misuse E_NULLABLE_UNCHECKED 7
grep -Fq "copy it to a local" "$WORK_DIR/strict/nullable_misuse.compile.log" ||
    fail "nullable field-chain diagnostic lacks its hint"
expect_rejections uninit_read E_UNINITIALIZED_READ 1
grep -Fq "'total' may be read before it is assigned" "$WORK_DIR/strict/uninit_read.compile.log" ||
    fail "definite-assignment diagnostic does not name the local"
expect_rejections uninit_paths E_UNINITIALIZED_READ 4

expect_rejections field_paths_bad E_NULLABLE_UNCHECKED 5
expect_rejections short_circuit_nullable_bad E_NULLABLE_UNCHECKED 9
if timeout --foreground --kill-after=10s 120s \
    bash "$ATTESTED_SEEN" "$COMPILER" check "$FIXTURES/strict/short_circuit_nullable_bad.seen" \
    >"$WORK_DIR/short-circuit-bad.check.log" 2>&1; then
    fail "check accepted invalid short-circuit narrowing"
fi
for log in "$WORK_DIR/short-circuit-bad.check.log" "$WORK_DIR/strict/short_circuit_nullable_bad.compile.log"; do
    awk '
        NR == FNR { if (/\/\/ BAD:/) expected[FNR] = 1; next }
        /error\[E_NULLABLE_UNCHECKED\]/ { nullable = 1; next }
        nullable && / --> .*short_circuit_nullable_bad[.]seen:[0-9]+:[0-9]+/ {
            count = split($0, parts, ":")
            delete expected[parts[count - 1]]
        }
        { nullable = 0 }
        END { for (line in expected) { print "Missing nullable diagnostic at line " line; missing = 1 }; exit missing }
    ' "$FIXTURES/strict/short_circuit_nullable_bad.seen" "$log" ||
        { cat "$log" >&2; fail "missing short-circuit narrowing diagnostic"; }
done
timeout --foreground --kill-after=10s 120s \
    bash "$ATTESTED_SEEN" "$COMPILER" check "$FIXTURES/strict/short_circuit_nullable.seen" \
    >"$WORK_DIR/short-circuit.check.log" 2>&1 ||
    { cat "$WORK_DIR/short-circuit.check.log" >&2; fail "check rejected valid short-circuit narrowing"; }
compile strict/short_circuit_nullable short_circuit_nullable
run short_circuit_nullable
[ "$(cat "$WORK_DIR/short_circuit_nullable.status")" -eq 0 ] || fail "short-circuit runtime result"
expect_out short_circuit_nullable "PASS: nullable short-circuit operands"

# --- Accepted forms ---------------------------------------------------------
compile strict/smart_cast smart_cast
run smart_cast
[ "$(cat "$WORK_DIR/smart_cast.status")" -eq 0 ] ||
    { cat "$WORK_DIR/smart_cast.out" "$WORK_DIR/smart_cast.err" >&2; fail "smart_cast did not exit 0"; }
expect_out smart_cast "sum: 60"
expect_out smart_cast "sum empty: 0"
expect_out smart_cast "first: 30 -1"
expect_out smart_cast "second via path: 20"
expect_out smart_cast "third via path: 30"
expect_out smart_cast "safe some: 9"
expect_out smart_cast "safe none: null"
expect_out smart_cast "elvis: 30"
expect_out smart_cast "elvis kept: 9"
expect_out smart_cast "unwrap or self: 10 9"
expect_out smart_cast "describe: node 9 9 / none"
expect_out smart_cast "holder: 20"
expect_out smart_cast "reset: null"
expect_out smart_cast "reset: none"
expect_out smart_cast "passed null: -1"
expect_out smart_cast "returned null: none"
expect_out smart_cast "field null: none"
expect_out smart_cast "PASS: smart casts"

compile strict/never_smart_cast never_smart_cast
run never_smart_cast
expect_out never_smart_cast "after abort: 7"
expect_out never_smart_cast "after never: 8"
expect_out never_smart_cast "PASS: never-returning calls end the branch"

compile strict/uninit_ok uninit_ok
run uninit_ok
expect_out uninit_ok "both: 1 2"
expect_out uninit_ok "early: 8 -1"
expect_out uninit_ok "forever: 8"
expect_out uninit_ok "nested: both a none"
expect_out uninit_ok "PASS: definite assignment"

# --- --panic-on-overflow coverage ------------------------------------------
compile strict/overflow_cover overflow_cover --panic-on-overflow
for case_name in neg abs shl i32 u8; do
    status=0
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/overflow_cover" "$case_name" \
        >"$WORK_DIR/overflow_$case_name.out" 2>"$WORK_DIR/overflow_$case_name.err" || status=$?
    [ "$status" -eq 134 ] ||
        { cat "$WORK_DIR/overflow_$case_name.out" "$WORK_DIR/overflow_$case_name.err" >&2
          fail "--panic-on-overflow did not trap for $case_name (exit $status)"; }
    if grep -Fq "done: $case_name" "$WORK_DIR/overflow_$case_name.out"; then
        fail "--panic-on-overflow continued after $case_name"
    fi
done
grep -Fq "PANIC: integer overflow in neg" "$WORK_DIR/overflow_neg.err" || fail "neg trap message"
grep -Fq "PANIC: integer overflow in abs" "$WORK_DIR/overflow_abs.err" || fail "abs trap message"
grep -Fq "PANIC: shift amount out of range" "$WORK_DIR/overflow_shl.err" || fail "shift trap message"
grep -Fq "PANIC: integer overflow in add" "$WORK_DIR/overflow_i32.err" || fail "Int32 trap message"
grep -Fq "PANIC: integer overflow in sub" "$WORK_DIR/overflow_u8.err" || fail "UInt8 trap message"
# Without the flag the same operations wrap (shift counts are masked).
compile strict/overflow_cover overflow_wraps
for case_name in neg abs shl i32 u8; do
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/overflow_wraps" "$case_name" \
        >"$WORK_DIR/wraps_$case_name.out" 2>&1 ||
        { cat "$WORK_DIR/wraps_$case_name.out" >&2; fail "$case_name trapped without the flag"; }
done
expect_out wraps_neg "neg: -9223372036854775808"
expect_out wraps_abs "abs: -9223372036854775808"
expect_out wraps_shl "shl: 64"
expect_out wraps_i32 "i32: -2147483296"
expect_out wraps_u8 "u8: 254"

# Field paths stay narrowed until written or passed to a writer.
compile strict/field_paths_ok narrow_paths
run narrow_paths
expect_out narrow_paths "empty last: -1"
expect_out narrow_paths "sum: 12"
expect_out narrow_paths "last: 505"
expect_out narrow_paths "first two: 34"
expect_out narrow_paths "tail weight: 10"
expect_out narrow_paths "walked: 12"
expect_out narrow_paths "PASS: field path narrowing"
compile strict/field_paths_es narrow_paths_es --language es
run narrow_paths_es
expect_out narrow_paths_es "suma: 16"
expect_out narrow_paths_es "EXITO: estrechamiento"

# Option members inside a null guard: the box's own members unless the class
# declares the same name.
compile strict/option_members option_members
run option_members
expect_out option_members "unwrap: 4"
expect_out option_members "isSome: yes"
expect_out option_members "direct: 4"
expect_out option_members "class value: 30"

# A `T?` result that is either a stored object or null.
compile strict/nullable_lookup nullable_lookup
run nullable_lookup
expect_out nullable_lookup "found: bob 6"
expect_out nullable_lookup "missing: null"
expect_out nullable_lookup "chosen: guest"
expect_out nullable_lookup "visits: 3"
expect_out nullable_lookup "stored: 6"

# --- Corpus regressions ------------------------------------------------------
# A class field holding null, read into a local and compared with null.
compile strict/tree_parent_pointers tree_strict
run tree_strict
expect_out tree_strict "checksum=130294287"
# A field assignment through an element of an array literal of objects.
compile strict/array_literal_fields array_literal
run array_literal
expect_out array_literal "hits: 5 7 2"
expect_out array_literal "text: off"
expect_out array_literal "total: 25"

compile ../../p2/test_null_safety p2_null_safety
run p2_null_safety
[ "$(cat "$WORK_DIR/p2_null_safety.status")" -eq 0 ] ||
    { cat "$WORK_DIR/p2_null_safety.out" "$WORK_DIR/p2_null_safety.err" >&2
      fail "tests/p2/test_null_safety.seen did not exit 0"; }
expect_out p2_null_safety "PASS: null_safety"

echo "PASS: FEL-3121 null traps, defined overflow, division and initialization defaults"
