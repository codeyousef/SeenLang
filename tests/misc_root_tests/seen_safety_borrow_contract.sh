#!/usr/bin/env bash
# FEL-3119: reference check contract (design sections 3.3, 3.4, 3.5, 3.9).
# Every fixture under tests/fixtures/safety-borrow/invalid must be rejected
# with the code named on its first line, by a diagnostic that names both
# conflicting uses and suggests a fix; every fixture under happy/ must be
# accepted, and the runnable ones must print their expected line.
#
# Every verdict comes from the real CLI (`seen check`, `seen compile`), run
# with the rules on: the temporary internal switch that test runners set for
# old-style suites (SEEN_INTERNAL_UNMIGRATED_TESTS) is forced off here, so
# the fixtures see exactly what a user's program sees.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-safety-borrow
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
FIXTURES="$ROOT_DIR/tests/fixtures/safety-borrow"
CHECKER="$ROOT_DIR/compiler_seen/src/typechecker/borrow_checker.seen"
LIVENESS="$ROOT_DIR/compiler_seen/src/typechecker/liveness.seen"
CODES="E_BORROW_CONFLICT E_BORROW_EXCLUSIVE_OVERLAP E_BORROW_IMMUTABLE \
E_BORROW_ESCAPES E_BORROW_RETURN_ROOT E_BORROW_MIXED_INIT E_CLOSURE_ESCAPING_BORROW"
fail() { echo "FAIL: safety borrow contract: $*" >&2; exit 1; }

# Static half: needs no compiler, so it also runs in the required CI lane.
invalid_count=0
for fixture in "$FIXTURES"/invalid/*.seen; do
    code="$(sed -n '1s|^// EXPECT: ||p' "$fixture")"
    case " $CODES " in
        *" $code "*) ;;
        *) fail "$(basename "$fixture") names no borrow code on line 1" ;;
    esac
    invalid_count=$((invalid_count + 1))
done
happy_count=0
for fixture in "$FIXTURES"/happy/*.seen; do
    sed -n '1p' "$fixture" | grep -Eq '^// (EXPECT-OUTPUT|CHECK-ONLY): ' ||
        fail "$(basename "$fixture") has no EXPECT-OUTPUT or CHECK-ONLY line"
    happy_count=$((happy_count + 1))
done
for fixture in "$FIXTURES"/traps/*.seen; do
    sed -n '1p' "$fixture" | grep -q '^// EXPECT-TRAP: PANIC: ' ||
        fail "$(basename "$fixture") has no EXPECT-TRAP line"
done
for fixture in "$FIXTURES"/ir/*.seen; do
    sed -n '1p' "$fixture" | grep -Eq '^// EXPECT-IR-CHECKS: [0-9]+$' ||
        fail "$(basename "$fixture") has no EXPECT-IR-CHECKS line"
done
language_count=0
for fixture in "$FIXTURES"/languages/*.seen; do
    lang="$(sed -n '1s|^// LANGUAGE: ||p' "$fixture")"
    [ -n "$lang" ] && [ "$lang" != en ] ||
        fail "$(basename "$fixture") names no non-English language"
    sed -n '2p' "$fixture" | grep -Eq '^// EXPECT: (ok|E_BORROW_[A-Z_]+)$' ||
        fail "$(basename "$fixture") has no EXPECT line"
    language_count=$((language_count + 1))
done
[ "$language_count" -ge 1 ] || fail "no non-English fixture"
[ -f "$FIXTURES/modules/a4_main.seen" ] || fail "no cross-module rule A4 fixture"
# Exactly one runtime definition of the rule A4 panic: seen_link.c (the
# link runtime) in the integrated tree, or the weak fallback in
# seen_runtime.c on a branch without it.
overlap_definitions=0
for runtime_source in "$ROOT_DIR/seen_runtime/seen_runtime.c" \
    "$ROOT_DIR/seen_runtime/seen_link.c"; do
    [ -f "$runtime_source" ] || continue
    if grep -Eq '^void seen_borrow_panic_overlap\(' "$runtime_source"; then
        overlap_definitions=$((overlap_definitions + 1))
    fi
done
[ "$overlap_definitions" -eq 1 ] ||
    fail "expected one definition of seen_borrow_panic_overlap, found $overlap_definitions"
grep -Fq 'disjointnessCheckNeeded' \
    "$ROOT_DIR/compiler_seen/src/codegen/ir_call_args_driver.seen" ||
    fail "code generation does not use the shared rule A4 predicate"
[ "$invalid_count" -ge 40 ] || fail "only $invalid_count invalid fixtures"
[ "$happy_count" -ge 15 ] || fail "only $happy_count happy fixtures"
for code in $CODES; do
    grep -lq "^// EXPECT: $code\$" "$FIXTURES"/invalid/*.seen ||
        fail "no invalid fixture for $code"
    grep -Fq "\"$code\"" "$CHECKER" || fail "checker never reports $code"
done
for symbol in 'fun checkBorrowsModule' 'fun collectBorrowDisjointnessRequests' \
    'fun borrowDisjointnessLoweringAvailable'; do
    grep -Fq "$symbol" "$CHECKER" || fail "checker API: $symbol"
done
grep -Fq 'fun computeFunctionLiveness' "$LIVENESS" || fail "liveness API"
# The rejection of borrow-typed fields replaced the registry's deferral.
if grep -Fq 'need the later borrow' \
    "$ROOT_DIR/compiler_seen/src/typechecker/semantic_registry.seen"; then
    fail "semantic_registry.seen still defers borrow-typed fields"
fi
# A local development switch must never be committed.
if grep -rFq 'SEEN_BORROW_DEV' "$ROOT_DIR/compiler_seen/src"; then
    fail "local development switch SEEN_BORROW_DEV is present in the sources"
fi
grep -Fq 'seen_safety_borrow_contract.sh' \
    "$ROOT_DIR/scripts/seen_stage1_acceptance.sh" || fail "Stage-1 wiring"

if [ "${SEEN_SAFETY_BORROW_STATIC_ONLY:-0}" = 1 ]; then
    echo "PASS: safety borrow contract (static half)"
    exit 0
fi

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
export SEEN_DATA_PATH="$ROOT_DIR/languages"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/safety-borrow.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/safety-borrow.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved safety borrow artifacts: $WORK_DIR" >&2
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

cd "$ROOT_DIR"
# User code gets every memory-safety rule: no unmigrated-test switch here.
export SEEN_INTERNAL_UNMIGRATED_TESTS=0

strip_colour() {
    sed 's/\x1b\[[0-9;]*m//g' "$1"
}

# Codes a rejection fixture may report besides its own: the other
# memory-safety checkers may flag the same bug independently, and a fixture
# can name further codes on an `// ALSO:` line.
extra_allowed() {
    local fixture=$1 extra=$2
    case "$extra" in
        error\[E_OWNERSHIP_*|error\[E_UNSAFE_REQUIRED\]|error\[E_NULLABLE_*) return 0 ;;
    esac
    local code="${extra#error[}"
    code="${code%]}"
    sed -n '1,4p' "$fixture" | grep -E '^// ALSO:' | grep -Fqw "$code"
}

# Rejections, through `seen check`: the expected code, both uses, a position
# and a suggested fix.
for fixture in "$FIXTURES"/invalid/*.seen; do
    name="$(basename "$fixture" .seen)"
    code="$(sed -n '1s|^// EXPECT: ||p' "$fixture")"
    raw="$WORK_DIR/$name.check.raw"
    log="$WORK_DIR/$name.check.log"
    if run_compiler check "$fixture" >"$raw" 2>&1; then
        fail "$name: accepted by seen check"
    fi
    strip_colour "$raw" >"$log"
    grep -Fq "error[$code]" "$log" || {
        sed -n '1,30p' "$log" >&2
        fail "$name: seen check did not report $code"
    }
    for extra in $(grep -o '^error\[[A-Z0-9_]*\]' "$log" | sort -u |
        grep -Fvx "error[$code]" || true); do
        extra_allowed "$fixture" "$extra" ||
            fail "$name: unexpected extra diagnostic $extra"
    done
    block="$(awk -v code="error[$code]" '
        index($0, code) == 1 { on = 1 }
        on { print }
        on && /^  -->/ { exit }' "$log")"
    notes="$(printf '%s\n' "$block" | grep -c '^  note: ' || true)"
    [ "$notes" -ge 2 ] || fail "$name: diagnostic does not name both uses"
    printf '%s\n' "$block" | grep -q '^  help: ' ||
        fail "$name: diagnostic suggests no fix"
    printf '%s\n' "$block" | grep -Eq 'line [0-9]+, column [0-9]+' ||
        fail "$name: diagnostic gives no source position"
done

# Rejections, through `seen compile`: the same code and no executable.
for fixture in "$FIXTURES"/invalid/*.seen; do
    name="$(basename "$fixture" .seen)"
    code="$(sed -n '1s|^// EXPECT: ||p' "$fixture")"
    binary="$WORK_DIR/$name.rejected.bin"
    raw="$WORK_DIR/$name.compile.raw"
    if run_compiler compile "$fixture" "$binary" --fast --no-cache \
        >"$raw" 2>&1; then
        fail "$name: compiled by seen compile"
    fi
    strip_colour "$raw" | grep -Fq "error[$code]" ||
        fail "$name: seen compile did not report $code"
    [ ! -e "$binary" ] || fail "$name: seen compile left an executable"
done

# Keyword languages: conventions are matched by token kind.
for fixture in "$FIXTURES"/languages/*.seen; do
    name="$(basename "$fixture" .seen)"
    lang="$(sed -n '1s|^// LANGUAGE: ||p' "$fixture")"
    expected="$(sed -n '2s|^// EXPECT: ||p' "$fixture")"
    raw="$WORK_DIR/$name.raw"
    status=0
    run_compiler check "$fixture" --language "$lang" >"$raw" 2>&1 || status=$?
    if [ "$expected" = ok ]; then
        [ "$status" -eq 0 ] || { strip_colour "$raw" | sed -n '1,30p' >&2;
            fail "$name: rejected by seen check"; }
    else
        [ "$status" -ne 0 ] || fail "$name: accepted by seen check"
        strip_colour "$raw" | grep -Fq "error[$expected]" ||
            fail "$name: seen check did not report $expected"
    fi
done

# Acceptance, through `seen check`.
for fixture in "$FIXTURES"/happy/*.seen; do
    name="$(basename "$fixture" .seen)"
    raw="$WORK_DIR/$name.check.raw"
    if ! run_compiler check "$fixture" >"$raw" 2>&1; then
        strip_colour "$raw" | sed -n '1,30p' >&2
        fail "$name: a correct program was rejected by seen check"
    fi
done

# The accepted programs still mean what they say: compile, run, compare.
for fixture in "$FIXTURES"/happy/*.seen; do
    name="$(basename "$fixture" .seen)"
    expected="$(sed -n '1s|^// EXPECT-OUTPUT: ||p' "$fixture")"
    [ -n "$expected" ] || continue
    binary="$WORK_DIR/$name.bin"
    if ! run_compiler compile "$fixture" "$binary" --fast --no-cache \
        >"$WORK_DIR/$name.compile.log" 2>&1; then
        tail -n 30 "$WORK_DIR/$name.compile.log" >&2
        fail "$name: does not compile"
    fi
    status=0
    output="$(timeout --foreground --kill-after=5s 30s "$binary" 2>&1)" ||
        status=$?
    [ "$status" -eq 0 ] || fail "$name: exited with status $status: $(
        printf '%s\n' "$output" | tail -n 2 | tr '\n' ' ')"
    actual="$(printf '%s\n' "$output" | tail -n 1)"
    [ "$actual" = "$expected" ] ||
        fail "$name: printed '$actual', expected '$expected'"
done

# Rule A4 at run time: equal indexes stop the program with a clean message.
for fixture in "$FIXTURES"/traps/*.seen; do
    name="$(basename "$fixture" .seen)"
    expected="$(sed -n '1s|^// EXPECT-TRAP: ||p' "$fixture")"
    binary="$WORK_DIR/$name.bin"
    if ! run_compiler compile "$fixture" "$binary" --fast --no-cache \
        >"$WORK_DIR/$name.compile.log" 2>&1; then
        tail -n 30 "$WORK_DIR/$name.compile.log" >&2
        fail "$name: does not compile"
    fi
    status=0
    timeout --foreground --kill-after=5s 30s "$binary" \
        >"$WORK_DIR/$name.out" 2>"$WORK_DIR/$name.err" || status=$?
    [ "$status" -ne 0 ] || fail "$name: exited 0 instead of trapping"
    grep -Fxq "$expected" "$WORK_DIR/$name.err" || {
        cat "$WORK_DIR/$name.err" >&2
        fail "$name: no '$expected' on stderr"
    }
    if [ -s "$WORK_DIR/$name.out" ]; then
        fail "$name: the program kept running after the trap"
    fi
done

# Rule A4 in the generated code: a check only where it can fire.
for fixture in "$FIXTURES"/ir/*.seen; do
    name="$(basename "$fixture" .seen)"
    expected="$(sed -n '1s|^// EXPECT-IR-CHECKS: ||p' "$fixture")"
    ir_dir="$WORK_DIR/$name-ir"
    if ! run_compiler compile "$fixture" "$WORK_DIR/$name.bin" --fast \
        --no-cache --emit-module-ir-dir "$ir_dir" --stop-after-ir \
        >"$WORK_DIR/$name.ir.log" 2>&1; then
        tail -n 30 "$WORK_DIR/$name.ir.log" >&2
        fail "$name: IR was not produced"
    fi
    found="$(cat "$ir_dir"/*.ll | grep -c 'call void @seen_borrow_panic_overlap' || true)"
    [ "$found" = "$expected" ] ||
        fail "$name: $found disjointness checks in the IR, expected $expected"
done

# Rule A4 across modules: run, and exactly one check in the caller's IR.
modules_main="$FIXTURES/modules/a4_main.seen"
expected="$(sed -n '1s|^// EXPECT-OUTPUT: ||p' "$modules_main")"
expected_checks="$(sed -n '2s|^// EXPECT-IR-CHECKS: ||p' "$modules_main")"
if ! run_compiler compile "$modules_main" "$WORK_DIR/a4_main.bin" --fast \
    --no-cache --emit-module-ir-dir "$WORK_DIR/a4_main-ir" \
    >"$WORK_DIR/a4_main.log" 2>&1; then
    tail -n 30 "$WORK_DIR/a4_main.log" >&2
    fail "a4_main: does not compile"
fi
status=0
output="$(timeout --foreground --kill-after=5s 30s "$WORK_DIR/a4_main.bin" 2>&1)" ||
    status=$?
[ "$status" -eq 0 ] || fail "a4_main: exited with status $status"
actual="$(printf '%s\n' "$output" | tail -n 1)"
[ "$actual" = "$expected" ] ||
    fail "a4_main: printed '$actual', expected '$expected'"
found="$(cat "$WORK_DIR/a4_main-ir"/*.ll | grep -c 'call void @seen_borrow_panic_overlap' || true)"
[ "$found" = "$expected_checks" ] ||
    fail "a4_main: $found disjointness checks in the IR, expected $expected_checks"

echo "PASS: safety borrow contract (seen check and seen compile: $invalid_count rejected, $happy_count accepted)"
