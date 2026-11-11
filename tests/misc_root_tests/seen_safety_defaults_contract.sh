#!/usr/bin/env bash
# FEL-3121: null safety is on by default and integer overflow is defined.
#
# User programs must stop with a message and a source location when a null
# object handle is dereferenced (field access, method call, indexing), wrap on
# integer overflow at the default -O3 pipeline, stop on division by zero, and
# start declared-only locals at zero. There is no opt-out: `--null-safety` is
# an accepted no-op and `--panic-on-overflow` turns overflow into a trap. Using
# a `T?` value unchecked, or reading a local before assigning it, is a compile
# error.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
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

# compile <name> <output-tag> [compiler flags...]
compile() {
    local name=$1 tag=$2
    shift 2
    if ! timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" compile "$FIXTURES/$name.seen" \
        "$WORK_DIR/$tag" --no-cache "$@" >"$WORK_DIR/$tag.compile.log" 2>&1; then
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
    if timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" compile "$FIXTURES/$name.seen" \
        "$WORK_DIR/$name" --no-cache >"$WORK_DIR/$name.compile.log" 2>&1; then
        fail "$name compiled, expected $code"
    fi
    grep -Fq -- "$code" "$WORK_DIR/$name.compile.log" ||
        { tail -n 40 "$WORK_DIR/$name.compile.log" >&2
          fail "$name: rejected without $code"; }
    [ ! -e "$WORK_DIR/$name" ] || fail "$name: rejected program left a binary"
}

# --- Null dereference traps by default -----------------------------------
compile null_field null_field
run null_field
expect_out null_field "present balance: 40"
expect_out null_field "before null field access"
refuse_out null_field "after null field access"
expect_trap null_field \
    "PANIC: null dereference: field access on a null object at seenlang/tests/fixtures/fel-3121/null_field.seen:24"

compile null_method null_method
run null_method
expect_out null_method "live bump: 11"
expect_out null_method "before null method call"
refuse_out null_method "after null method call"
expect_trap null_method \
    "PANIC: null dereference: method call on a null object at seenlang/tests/fixtures/fel-3121/null_method.seen:32"

compile null_index null_index
run null_index
expect_out null_index "head value: 3"
expect_out null_index "real element: 11"
expect_out null_index "before null indexing"
refuse_out null_index "after null indexing"
expect_trap null_index \
    "PANIC: null dereference: indexing on a null object at seenlang/tests/fixtures/fel-3121/null_index.seen:31"

compile null_chain null_chain
run null_chain
expect_out null_chain "second: 2"
refuse_out null_chain "after null chain"
expect_trap null_chain \
    "PANIC: null dereference: field access on a null object at seenlang/tests/fixtures/fel-3121/null_chain.seen:12"

# --- The old flag is an accepted no-op; the release pipeline traps too -----
compile null_field null_field_flag --null-safety --release
run null_field_flag
expect_out null_field_flag "present balance: 40"
refuse_out null_field_flag "after null field access"
expect_trap null_field_flag \
    "PANIC: null dereference: field access on a null object at seenlang/tests/fixtures/fel-3121/null_field.seen:24"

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

compile overflow_panic overflow_panic_default
run overflow_panic_default
expect_out overflow_panic_default "steps: 6"
expect_out overflow_panic_default "after overflow"

# --- Division by zero traps ----------------------------------------------
compile div_zero div_zero
run div_zero
expect_out div_zero "ratio: 25"
expect_out div_zero "remainder: 2"
expect_out div_zero "before division by zero"
refuse_out div_zero "after division by zero"
expect_trap div_zero "PANIC: integer division by zero at seenlang/tests/fixtures/fel-3121/div_zero.seen:3"

# --- Compile-time rejections ---------------------------------------------
expect_rejected nullable_unchecked E_NULLABLE_UNCHECKED
grep -Fq "'found' has nullable type" "$WORK_DIR/nullable_unchecked.compile.log" ||
    fail "nullable diagnostic does not name the binding"
[ "$(grep -Fc E_NULLABLE_UNCHECKED "$WORK_DIR/nullable_unchecked.compile.log")" -ge 2 ] ||
    fail "expected both the field and the method use to be reported"
expect_rejected uninit_read E_UNINITIALIZED_READ
grep -Fq "'total' is read before it is assigned" "$WORK_DIR/uninit_read.compile.log" ||
    fail "definite-assignment diagnostic does not name the local"

# --- Checked forms and zero-initialized locals ----------------------------
compile safe_ok safe_ok
run safe_ok
[ "$(cat "$WORK_DIR/safe_ok.status")" -eq 0 ] ||
    { cat "$WORK_DIR/safe_ok.out" "$WORK_DIR/safe_ok.err" >&2; fail "safe_ok did not exit 0"; }
expect_out safe_ok "some sum: 15"
expect_out safe_ok "none is none: yes"
expect_out safe_ok "list sum: 42"
expect_out safe_ok "assigned: 10"
expect_out safe_ok "declared only: 0"
expect_out safe_ok "declared then set: 41"
expect_out safe_ok "PASS: FEL-3121 safe forms"

compile ../../p2/test_null_safety p2_null_safety
run p2_null_safety
[ "$(cat "$WORK_DIR/p2_null_safety.status")" -eq 0 ] ||
    { cat "$WORK_DIR/p2_null_safety.out" "$WORK_DIR/p2_null_safety.err" >&2
      fail "tests/p2/test_null_safety.seen did not exit 0"; }
expect_out p2_null_safety "PASS: null_safety"

echo "PASS: FEL-3121 null traps, defined overflow, division and initialization defaults"
