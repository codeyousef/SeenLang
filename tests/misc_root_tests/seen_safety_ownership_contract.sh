#!/usr/bin/env bash
# FEL-3117 / FEL-3127: ownership checker (work item O) and local type
# resolution (work item T1) of docs/design/memory-safety-model.md.
#
# The checkers are exercised twice:
#   1. Directly, through compiler_seen/tests/safety_ownership_driver.seen,
#      which calls resolveLocalTypes and checkOwnershipModule on each fixture.
#      This half does not depend on the temporary unmigrated-module list.
#   2. End to end, through `seen check` and `seen compile` with all rules.
#
# Fixture headers:
#   // EXPECT: <code>            the diagnostic code that must be reported
#   // EXPECT-TEXT: <fragment>   text the diagnostic must contain
#   // OUTPUT: <stdout line>     happy fixtures: exact program output
#   // CHECK-ONLY: <reason>       happy fixture checked, not compiled
#   // LANGUAGE: <code>           keyword language of the fixture (default en)
#   // TYPE: <function> <name> <type identity>   resolved local type
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-safety-ownership
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
INVALID="$ROOT_DIR/tests/fixtures/safety-own/invalid"
HAPPY="$ROOT_DIR/tests/fixtures/safety-own/happy"
TYPES="$ROOT_DIR/tests/fixtures/safety-types"
UNRESOLVED="$ROOT_DIR/tests/fixtures/safety-own/unresolved"
DRIVER_SOURCE="$ROOT_DIR/compiler_seen/tests/safety_ownership_driver.seen"
MODULE=project.fixture
fail() { echo "FAIL: safety ownership contract: $*" >&2; exit 1; }

# Fixture-shape checks.
invalid_count=0
for source in "$INVALID"/*.seen; do
    grep -Eq '^// EXPECT: E_[A-Z_]+$' "$source" ||
        fail "$(basename "$source") names no expected code"
    invalid_count=$((invalid_count + 1))
done
[ "$invalid_count" -ge 30 ] || fail "expected at least 30 invalid fixtures"
for code in E_OWNERSHIP_USE_AFTER_MOVE E_OWNERSHIP_POSSIBLY_MOVED \
    E_OWNERSHIP_MOVE_FROM_PLACE E_DROP_NOT_OWNER; do
    grep -lFxq "// EXPECT: $code" "$INVALID"/*.seen ||
        fail "no invalid fixture expects $code"
done
for source in "$HAPPY"/*.seen; do
    grep -Eq '^// OUTPUT: ' "$source" ||
        fail "$(basename "$source") names no expected output"
done
# Calls that only look like take/replace/swap stay unresolved (E009).
for source in "$UNRESOLVED"/*.seen; do
    grep -Fxq '// EXPECT: E009' "$source" ||
        fail "$(basename "$source") must expect E009"
done
grep -lFxq '// EXPECT: E_OWNERSHIP_TYPE_UNRESOLVED' "$TYPES"/*.seen ||
    fail "no type fixture expects E_OWNERSHIP_TYPE_UNRESOLVED"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
export SEEN_DATA_PATH="$ROOT_DIR/languages"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/safety-ownership.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/safety-ownership.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved safety ownership artifacts: $WORK_DIR" >&2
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

# The same, with every memory-safety rule applied to the program.
run_strict() {
    run_compiler "$@"
}

show() { sed -n '1,40p' "$1" >&2; }

# has_code <code> <log>: the log reports error[<code>]. Driver-stage
# diagnostics are coloured, so compare without ANSI escapes.
has_code() {
    sed -E 's/\x1b\[[0-9;]*m//g' "$2" | grep -Fq "error[$1]"
}

# ---- Half 1: the checkers, called directly ----

DRIVER="$WORK_DIR/safety_ownership_driver"
run_compiler compile "$DRIVER_SOURCE" "$DRIVER" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    --jobs 1 --opt-jobs 1 >"$WORK_DIR/driver.compile.log" 2>&1 ||
    { show "$WORK_DIR/driver.compile.log"; fail "driver did not compile"; }

# Keyword language of a fixture (`// LANGUAGE: ar`), English by default.
fixture_language() {
    local language
    language="$(sed -n 's|^// LANGUAGE: ||p' "$1" | head -n 1)"
    printf '%s' "${language:-en}"
}

# drive <log> <args...>: run the driver; it must parse every file.
drive() {
    local log=$1
    shift
    timeout --foreground --kill-after=5s 120s "$DRIVER" "$@" >"$log" 2>&1 ||
        { show "$log"; fail "driver failed on $*"; }
    if grep -q '^PARSE-ERROR' "$log"; then
        show "$log"
        fail "fixture did not parse: $*"
    fi
}

# expect_diagnostics <source> <log>: every EXPECT code and EXPECT-TEXT
# fragment of the fixture is reported, with a source position.
expect_diagnostics() {
    local source=$1 log=$2 name code text
    name="$(basename "$source")"
    while IFS= read -r code; do
        grep -Eq "^DIAG $code [1-9][0-9]*:[1-9][0-9]* " "$log" ||
            { show "$log"; fail "$name: expected $code with a position"; }
    done < <(sed -n 's|^// EXPECT: ||p' "$source")
    while IFS= read -r text; do
        grep -Fq -- "$text" "$log" ||
            { show "$log"; fail "$name: expected text '$text'"; }
    done < <(sed -n 's|^// EXPECT-TEXT: ||p' "$source")
}

# Only the expected codes may appear for an invalid fixture: a second,
# unrelated diagnostic would mean the checker misreads the program.
expect_only_expected_codes() {
    local source=$1 log=$2 code
    while IFS= read -r code; do
        grep -Fxq "// EXPECT: $code" "$source" ||
            { show "$log"; fail "$(basename "$source"): unexpected $code"; }
    done < <(sed -n 's|^DIAG \([A-Z_0-9]*\) .*|\1|p' "$log" | sort -u)
}

for source in "$INVALID"/*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/invalid-$name.log"
    drive "$log" --language "$(fixture_language "$source")" "$source"
    expect_diagnostics "$source" "$log"
    expect_only_expected_codes "$source" "$log"
done

for source in "$HAPPY"/*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/happy-$name.log"
    drive "$log" --language "$(fixture_language "$source")" "$source"
    grep -Fxq 'DONE 0' "$log" ||
        { show "$log"; fail "$name: a correct program was rejected"; }
    # A fixture whose operation is not lowered yet is checked only.
    if grep -q '^// CHECK-ONLY: ' "$source"; then continue; fi
    run_strict compile "$source" "$WORK_DIR/happy-$name" --fast \
        --language "$(fixture_language "$source")" \
        ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 >"$WORK_DIR/happy-$name.compile.log" \
        2>&1 || { show "$WORK_DIR/happy-$name.compile.log";
            fail "$name did not compile"; }
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/happy-$name" \
        >"$WORK_DIR/happy-$name.out" 2>&1 ||
        { show "$WORK_DIR/happy-$name.out"; fail "$name failed at run time"; }
    expected="$(sed -n 's|^// OUTPUT: ||p' "$source" | head -n 1)"
    grep -Fxq -- "$expected" "$WORK_DIR/happy-$name.out" ||
        { show "$WORK_DIR/happy-$name.out";
            fail "$name: expected output '$expected'"; }
done

types_checked=0
for source in "$TYPES"/*.seen; do
    name="$(basename "$source" .seen)"
    # Other contracts keep fixtures here too; this loop owns the ones with
    # TYPE or EXPECT headers.
    grep -Eq '^// (TYPE|EXPECT): ' "$source" || continue
    log="$WORK_DIR/types-$name.log"
    drive "$log" --types "$source"
    if grep -q '^// EXPECT: ' "$source"; then
        expect_diagnostics "$source" "$log"
        expect_only_expected_codes "$source" "$log"
    else
        grep -Fxq 'DONE 0' "$log" ||
            { show "$log"; fail "$name: resolvable program was rejected"; }
    fi
    while read -r function binding identity; do
        awk -v f="$MODULE::$function" -v n="$binding" -v t="$identity" '
            $1 == "TYPE" && $2 == f && $3 == n {
                rest = $5
                for (i = 6; i <= NF; i++) rest = rest " " $i
                if (rest == t) found = 1
            }
            END { exit found ? 0 : 1 }' "$log" ||
            { grep -F " $binding " "$log" >&2 || true;
                fail "$name: $function.$binding is not $identity"; }
        types_checked=$((types_checked + 1))
    done < <(sed -n 's|^// TYPE: ||p' "$source")
done
[ "$types_checked" -ge 30 ] || fail "expected at least 30 resolved types"

# Audit resolver fixes must also execute with their inferred ABI, rather
# than passing only table assertions from the standalone type driver.
for inferred_fixture in array_factory_inference nested_generic_returns     generic_callback_conventions generic_method_receiver_arguments consuming_wrapper_types \
    builtin_intrinsic_results; do
    inferred_source="$TYPES/$inferred_fixture.seen"
    run_strict compile "$inferred_source" "$WORK_DIR/$inferred_fixture" \
        --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
        >"$WORK_DIR/$inferred_fixture.compile.log" 2>&1 || {
        show "$WORK_DIR/$inferred_fixture.compile.log"
        fail "$inferred_fixture did not compile"; }
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$inferred_fixture" \
        >"$WORK_DIR/$inferred_fixture.out" 2>&1 || {
        show "$WORK_DIR/$inferred_fixture.out"
        fail "$inferred_fixture failed at run time"; }
    expected="$(sed -n 's|^// OUTPUT: ||p' "$inferred_source" | head -n 1)"
    grep -Fxq "$expected" "$WORK_DIR/$inferred_fixture.out" ||
        fail "$inferred_fixture result missing"
done

# ---- Half 2: end to end through `seen check` ----

for source in "$INVALID"/*.seen "$TYPES"/unresolved_*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/check-$name.log"
    if run_strict check "$source" --language "$(fixture_language "$source")" \
        >"$log" 2>&1; then
        fail "$name was accepted by seen check"
    fi
    while IFS= read -r code; do
        has_code "$code" "$log" ||
            { show "$log"; fail "$name: seen check did not report $code"; }
    done < <(sed -n 's|^// EXPECT: ||p' "$source")
    grep -Fq "$(basename "$source"):" "$log" ||
        fail "$name: diagnostic has no source position"
done
for source in "$UNRESOLVED"/*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/check-unresolved-$name.log"
    if run_strict check "$source" >"$log" 2>&1; then
        fail "$name was accepted by seen check"
    fi
    has_code E009 "$log" ||
        { show "$log"; fail "$name: expected E009, not a later failure"; }
done
# take/replace/swap declared in core.option (@ownership_operation) need
# the standard library, so they are checked end to end only.
STDLIB_OPS="$ROOT_DIR/tests/fixtures/safety-own/stdlib"
run_strict compile "$STDLIB_OPS/unimported_replace.seen" \
    "$WORK_DIR/unimported-replace" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$WORK_DIR/unimported-replace.compile.log" 2>&1 ||
    { show "$WORK_DIR/unimported-replace.compile.log";
        fail "an unimported replace shadowed the ownership intrinsic"; }
timeout --foreground --kill-after=5s 60s "$WORK_DIR/unimported-replace" \
    >"$WORK_DIR/unimported-replace.out" 2>&1 ||
    { show "$WORK_DIR/unimported-replace.out"; fail "ownership replace did not execute"; }
grep -Fxq 'PASS: unimported replace leaves ownership intrinsic visible' \
    "$WORK_DIR/unimported-replace.out" ||
    { show "$WORK_DIR/unimported-replace.out"; fail "ownership replace output"; }
log="$WORK_DIR/stdlib-declared-invalid.log"
if run_strict check "$STDLIB_OPS/declared_take_not_nullable.seen" >"$log" 2>&1
then
    fail "core.option ownershipTake on a non-nullable place was accepted"
fi
has_code E_OWNERSHIP_TAKE_NOT_NULLABLE "$log" ||
    { show "$log"; fail "core.option ownershipTake skipped the take rules"; }
run_strict compile "$STDLIB_OPS/declared_operations.seen" \
    "$WORK_DIR/stdlib-declared" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$WORK_DIR/stdlib-declared.compile.log" 2>&1 ||
    { show "$WORK_DIR/stdlib-declared.compile.log";
        fail "core.option operations did not compile"; }
timeout --foreground --kill-after=5s 60s "$WORK_DIR/stdlib-declared" \
    >"$WORK_DIR/stdlib-declared.out" 2>&1 ||
    { show "$WORK_DIR/stdlib-declared.out";
        fail "core.option operations reached their fallback bodies"; }
grep -Fxq "old=3 now=4 taken=5 left=0 swapped=2,1" \
    "$WORK_DIR/stdlib-declared.out" ||
    { show "$WORK_DIR/stdlib-declared.out"; fail "core.option operations"; }
# The fallbacks must not collide with str.string's replace or with a
# program's own take/swap (a shared native symbol fails at link time).
run_strict compile "$STDLIB_OPS/coexist.seen" "$WORK_DIR/stdlib-coexist" \
    --release ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$WORK_DIR/stdlib-coexist.compile.log" 2>&1 ||
    { show "$WORK_DIR/stdlib-coexist.compile.log";
        fail "core.option and str.string did not link together"; }
timeout --foreground --kill-after=5s 60s "$WORK_DIR/stdlib-coexist" \
    >"$WORK_DIR/stdlib-coexist.out" 2>&1 ||
    { show "$WORK_DIR/stdlib-coexist.out"; fail "coexist fixture failed"; }
grep -Fxq "text=a-b taken=9 swapped=5 old=2" "$WORK_DIR/stdlib-coexist.out" ||
    { show "$WORK_DIR/stdlib-coexist.out"; fail "coexist fixture output"; }

log="$WORK_DIR/check-crossmodule.log"
run_strict check "$ROOT_DIR/tests/fixtures/safety-own/crossmodule/main.seen" \
    >"$log" 2>&1 || { show "$log"; fail "cross-module factories rejected"; }
# An extern forward declaration of a Seen method in another module takes the
# definition's ownership: callers hand the entry over, so it drops once.
EXTERN_FORWARD="$ROOT_DIR/tests/fixtures/safety-own/extern-forward"
run_strict compile "$EXTERN_FORWARD/main.seen" "$WORK_DIR/extern-forward" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 >"$WORK_DIR/extern-forward.compile.log" 2>&1 ||
    { show "$WORK_DIR/extern-forward.compile.log"; fail "extern forward fixture did not compile"; }
timeout --foreground --kill-after=5s 60s "$WORK_DIR/extern-forward" \
    >"$WORK_DIR/extern-forward.out" 2>&1 ||
    { show "$WORK_DIR/extern-forward.out"; fail "extern forward fixture failed at run time"; }
grep -Fxq "total=55 drops=10" "$WORK_DIR/extern-forward.out" ||
    { show "$WORK_DIR/extern-forward.out"; fail "extern forward fixture output"; }
RAW_OWNER="$ROOT_DIR/tests/fixtures/safety-own/raw-owner-instance"
log="$WORK_DIR/check-raw-owner-instance.log"
run_strict check "$RAW_OWNER/main.seen" >"$log" 2>&1 ||
    { show "$log"; fail "raw-owner pair rejected in a concrete generic instance"; }
run_strict compile "$RAW_OWNER/main.seen" "$WORK_DIR/raw-owner-instance" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 >"$WORK_DIR/raw-owner-instance.compile.log" 2>&1 ||
    { show "$WORK_DIR/raw-owner-instance.compile.log"; fail "raw-owner instance did not compile"; }
timeout --foreground --kill-after=5s 60s "$WORK_DIR/raw-owner-instance" \
    >"$WORK_DIR/raw-owner-instance.out" 2>&1 ||
    { show "$WORK_DIR/raw-owner-instance.out"; fail "raw-owner instance failed at run time"; }
grep -Fxq "value=9 drops=1" "$WORK_DIR/raw-owner-instance.out" ||
    { show "$WORK_DIR/raw-owner-instance.out"; fail "raw-owner instance output"; }
for source in "$HAPPY"/*.seen; do
    name="$(basename "$source" .seen)"
    log="$WORK_DIR/check-happy-$name.log"
    run_strict check "$source" --language "$(fixture_language "$source")" \
        >"$log" 2>&1 ||
        { show "$log"; fail "$name was rejected by seen check"; }
done

echo "PASS: ownership checker and local type resolution (direct and end to end)"
