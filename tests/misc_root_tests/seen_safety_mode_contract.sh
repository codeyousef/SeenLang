#!/usr/bin/env bash
# FEL-3125: one memory-safety rule set, the temporary internal migration
# switch, and the shared ownership kernel (design sections 3.1, 3.9 and 8).
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-safety-mode
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

# --tier quick|verify is the Stage-1 acceptance tier that runs this contract
# (scripts/seen_stage1_acceptance.sh passes its own --tier). Run on its own,
# or from CI, the contract has no tier and runs every step.
TIER=""
case "${1:-}" in
    --tier) TIER="${2:-}"; [ $# -ge 2 ] && shift 2 ;;
    --tier=*) TIER="${1#--tier=}"; shift ;;
esac
case "$TIER" in
    ""|quick|verify) ;;
    *) echo "ERROR: --tier must be quick or verify" >&2; exit 2 ;;
esac

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- \
        bash "$0" ${TIER:+--tier "$TIER"}
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
FIXTURES="$ROOT_DIR/tests/fixtures/safety-mode"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/safety-mode.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/safety-mode.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved safety-mode artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() { echo "FAIL: safety mode contract: $*" >&2; exit 1; }

# $1 is the internal switch value for this compiler invocation: new
# memory-safety tests run with 0 (all rules); 1 selects the older rules.
run_compiler() {
    local unmigrated=$1
    shift
    SEEN_INTERNAL_UNMIGRATED_TESTS="$unmigrated" \
        timeout --foreground --kill-after=10s 900s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

compile_and_run() {
    local source=$1 name=$2 expected=$3
    local binary="$WORK_DIR/$name" log="$WORK_DIR/$name.log"
    run_compiler 0 compile "$source" "$binary" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        --jobs 1 --opt-jobs 1 >"$log" 2>&1 ||
        { tail -n 30 "$log" >&2; fail "$name did not compile"; }
    SEEN_INTERNAL_UNMIGRATED_TESTS=0 \
        timeout --foreground --kill-after=5s 120s "$binary" >>"$log" 2>&1 ||
        { tail -n 30 "$log" >&2; fail "$name failed at run time"; }
    grep -Fxq "$expected" "$log" || fail "$name did not print: $expected"
}

expect_rejected() {
    local unmigrated=$1 source=$2 name=$3 code=$4
    local log="$WORK_DIR/$name.log"
    if run_compiler "$unmigrated" check "$source" >"$log" 2>&1; then
        fail "$name was accepted"
    fi
    grep -Fq "$code" "$log" ||
        { tail -n 30 "$log" >&2; fail "$name was rejected without $code"; }
}

# Steps 1 and 2 compile compiler sources: test_ownership_rules (79 modules)
# and safety_stub_interfaces (105 modules), uncached. Together they take
# about 12 minutes under build load, which does not fit the 1800 s quick-tier
# acceptance budget (scripts/safe_rebuild.sh) after the groups before this
# contract. The verify tier, which full rebuilds also run, and a standalone or
# CI run keep both; the quick tier runs every other step.
if [ "$TIER" != quick ]; then
# 1. Shared ownership kernel (work item S).
compile_and_run "$ROOT_DIR/tests/memory/test_ownership_rules.seen" \
    ownership-rules 'PASS: ownership rules kernel'

# 2. The published module surface still links and answers.
compile_and_run "$ROOT_DIR/compiler_seen/tests/safety_stub_interfaces.seen" \
    safety-interfaces 'safety module interfaces: ok'
#    The same binary under the internal switch: every module is unmigrated.
SEEN_INTERNAL_UNMIGRATED_TESTS=1 timeout --foreground --kill-after=5s 120s \
    "$WORK_DIR/safety-interfaces" >"$WORK_DIR/safety-interfaces-switch.log" 2>&1 ||
    { cat "$WORK_DIR/safety-interfaces-switch.log" >&2;
      fail "module surface under the internal switch"; }
fi

# 3. Default rules: an unannotated parameter borrows.
compile_and_run "$FIXTURES/happy/default_borrow.seen" default-borrow \
    'PASS: default parameter convention borrows'
compile_and_run "$FIXTURES/happy/explicit_borrow.seen" explicit-borrow \
    "PASS: explicit borrow and ref keep the caller's value"

# 4. The internal switch keeps the borrow default: both calls of the same
#    source are accepted under it too.
log="$WORK_DIR/default-borrow-unmigrated.log"
run_compiler 1 check "$FIXTURES/happy/default_borrow.seen" >"$log" 2>&1 ||
    { tail -n 30 "$log" >&2; fail "default-borrow-unmigrated was rejected"; }
#    An unannotated parameter whose body consumes it still takes the value:
#    using the argument again is rejected.
expect_rejected 0 "$FIXTURES/invalid/inferred_consume.seen" \
    inferred-consume E_OWNERSHIP_USE_AFTER_MOVE

# 5. own and move parameters take the value with and without the switch.
for fixture in own_moves move_moves; do
    for unmigrated in 0 1; do
        expect_rejected "$unmigrated" "$FIXTURES/invalid/$fixture.seen" \
            "$fixture-$unmigrated" E_OWNERSHIP_USE_AFTER_MOVE
    done
done

# 6. No user-facing safety knob exists.
for removed in '--safety=legacy' '--safety=strict' '--safety=warn'; do
    log="$WORK_DIR/removed-flag.log"
    if run_compiler 0 check "$FIXTURES/happy/explicit_borrow.seen" \
        "$removed" >"$log" 2>&1; then
        fail "$removed was accepted"
    fi
done
# The help text is the compiler's stdout. The capped runner's own
# memory_guard banner goes to stderr and names this scope
# ("seen-safety-mode"), so it must not be part of what is checked.
help_log="$WORK_DIR/help.log"
run_compiler 0 --help >"$help_log" 2>"$WORK_DIR/help.stderr.log" ||
    fail "--help failed (see $WORK_DIR/help.stderr.log)"
if grep -Eiq 'safety|UNMIGRATED' "$help_log"; then
    fail "--help mentions a safety knob or the internal switch"
fi
if grep -v '^memory_guard\[' "$WORK_DIR/help.stderr.log" |
    grep -Eiq 'safety|UNMIGRATED'; then
    fail "--help mentions a safety knob or the internal switch on stderr"
fi

echo "PASS: safety mode contract${TIER:+ ($TIER tier)}"
