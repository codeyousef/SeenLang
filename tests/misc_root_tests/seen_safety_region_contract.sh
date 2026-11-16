#!/usr/bin/env bash
# FEL-3120: regions of the memory-safety model (design section 3.7).
#
# Positive half: region blocks compile and run, memory allocated inside a
# region returns to the baseline at its end on every exit path, a cyclic
# graph needs no frees, nested regions release independently, and promote
# copies values out.
# Negative half: every escape path, outer mutation and non-region type is
# rejected with its diagnostic code (tests/fixtures/safety-region/invalid,
# first line `// expect: <code>`).
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-safety-region
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
MEMORY_TESTS="$ROOT_DIR/tests/memory"
FIXTURES="$ROOT_DIR/tests/fixtures/safety-region"
SOURCES="$ROOT_DIR/compiler_seen/src"
fail() { echo "FAIL: safety region contract: $*" >&2; exit 1; }

# Static half: needs no compiler, so it also runs in the required CI lane.
for code in E_REGION_ESCAPE E_REGION_OUTER_MUTATION E_REGION_DROP_TYPE; do
    grep -Fq "\"$code\"" "$SOURCES/typechecker/region_checker.seen" ||
        fail "region checker never reports $code"
    grep -Flq "// expect: $code" "$FIXTURES"/invalid/*.seen ||
        fail "no negative fixture expects $code"
done
grep -Fq 'checkRegionsModule(program,' \
    "$SOURCES/typechecker/lexical_semantic.seen" ||
    fail "checkLexicalSemanticModule does not call the region checker"
grep -Fq 'modules.push("typechecker.region_checker")' \
    "$SOURCES/main_compiler.seen" ||
    fail "region checker is missing from the compiler module list"
grep -Fq 'fun resolveRegionBindings(' \
    "$SOURCES/typechecker/region_checker.seen" ||
    fail "region binding query is missing"
for symbol in seen_region_scope_enter seen_region_scope_exit \
    seen_region_outside_begin seen_region_outside_end; do
    grep -Fq "@$symbol(" "$SOURCES/codegen/ir_stmt_gen.seen" ||
        fail "codegen never emits $symbol"
    grep -Fq "@$symbol(" "$SOURCES/codegen/ir_decl_feature_runtime.seen" ||
        fail "codegen never declares $symbol"
done
for fixture in escape_return escape_assign_outer_binding \
    escape_assign_outer_field escape_push_outer_collection escape_global \
    escape_closure escape_thread outer_mutation_push drop_type_nested_outside \
    drop_type_c_resource; do
    [ -f "$FIXTURES/invalid/$fixture.seen" ] ||
        fail "missing negative fixture $fixture"
done
for test in test_region_baseline test_region_cycle test_region_early_exit \
    test_region_nested test_region_containers; do
    [ -f "$MEMORY_TESTS/$test.seen" ] || fail "missing $test.seen"
done
grep -Fq 'seen_safety_region_contract.sh' \
    "$ROOT_DIR/scripts/seen_stage1_acceptance.sh" || fail "Stage-1 wiring"

if [ "${SEEN_SAFETY_REGION_STATIC_ONLY:-0}" = 1 ]; then
    echo "PASS: safety region contract (static half)"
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
# These are new-style tests: they never run as unmigrated modules.
unset SEEN_INTERNAL_UNMIGRATED_TESTS
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/safety-region.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/safety-region.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved safety region artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

run_compiler() {
    timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

# The checker and allocation routing run for every module that is not on the
# temporary unmigrated list (typechecker/safety_mode.seen). While that module
# is still the stub of the safety-stubs tag every module is unmigrated: the
# negative fixtures cannot be rejected and regions do not route. The contract
# then asserts exactly that state instead of passing silently.
GATE=strict
if grep -Fq 'Stub: every module is unmigrated' \
    "$SOURCES/typechecker/safety_mode.seen"; then
    GATE=stub
fi

# run_positive <name> <source> <pass line>: compile, run, require the PASS
# line; with routing active also require the ROUTED line, without it the
# UNROUTED line.
run_positive() {
    local name=$1 source=$2 pass_line=$3 routed_required=$4
    local log="$WORK_DIR/$name.log"
    run_compiler compile "$source" "$WORK_DIR/$name" --fast --no-cache \
        --jobs 1 --opt-jobs 1 >"$log" 2>&1 ||
        { sed -n '1,80p' "$log" >&2; fail "$name did not compile"; }
    timeout --foreground --kill-after=5s 120s "$WORK_DIR/$name" \
        >"$WORK_DIR/$name.out" 2>&1 ||
        { cat "$WORK_DIR/$name.out" >&2; fail "$name failed at run time"; }
    if [ "$routed_required" = 1 ]; then
        if [ "$GATE" = strict ]; then
            grep -q '^ROUTED: ' "$WORK_DIR/$name.out" ||
                { cat "$WORK_DIR/$name.out" >&2; fail "$name: region did not route allocation"; }
        else
            grep -q '^UNROUTED: ' "$WORK_DIR/$name.out" ||
                { cat "$WORK_DIR/$name.out" >&2; fail "$name: an unmigrated module routed its region"; }
            return 0
        fi
    fi
    grep -Fxq "$pass_line" "$WORK_DIR/$name.out" ||
        { cat "$WORK_DIR/$name.out" >&2; fail "$name: missing '$pass_line'"; }
}

run_positive region_baseline "$MEMORY_TESTS/test_region_baseline.seen" \
    'PASS: region allocation returns memory to the baseline' 1
run_positive region_cycle "$MEMORY_TESTS/test_region_cycle.seen" \
    'PASS: cyclic graph inside a region needs no frees and no checks' 1
run_positive region_early_exit "$MEMORY_TESTS/test_region_early_exit.seen" \
    'PASS: region is released on return, break, continue and fall-through' 1
run_positive region_nested "$MEMORY_TESTS/test_region_nested.seen" \
    'PASS: nested regions release independently' 1
run_positive region_containers "$MEMORY_TESTS/test_region_containers.seen" \
    'PASS: runtime containers live in regions and heap containers survive them' 1
# `region <strategy> { }` and `region <name> { }` used to parse the word as
# the first statement of the body (undefined symbol at link time).
run_positive region_lifetime_ok "$ROOT_DIR/tests/test_region_lifetime_ok.seen" \
    'Region lifetime OK test passed' 0
run_positive accepted_patterns "$FIXTURES/happy/accepted_patterns.seen" \
    'PASS: region checker accepts Copy results, promote and borrows' 0
# R5: user destructors run once at region exit, in reverse creation order,
# before the region's memory is released.
run_positive region_drop_order "$FIXTURES/happy/region_drop_order.seen" \
    'PASS: region destructors run once in reverse creation order' 0
run_positive region_drop_reads_peer "$FIXTURES/happy/region_drop_reads_peer.seen" \
    'PASS: a region destructor reads another region object' 0
run_positive region_drop_creation_order "$FIXTURES/happy/region_drop_creation_order.seen" \
    'PASS: region destructors follow creation order, not declaration' 0
# outside { } needs the parser of the safety-syntax work item.
if grep -Fq '"Outside"' "$SOURCES/parser/real_parser.seen"; then
    run_positive outside_block "$FIXTURES/happy/outside_block.seen" \
        'PASS: outside block allocates in the enclosing allocator' 0
fi

if [ "$GATE" = stub ]; then
    echo "NOTE: safety_mode.seen is the safety-stubs stub: every module is" \
        "unmigrated, so the region checker and routing are unreachable." >&2
    echo "PASS: region blocks compile and run unrouted (gate stub)"
    exit 0
fi

# AddressSanitizer pass over the runtime tests: region enter/exit, routed
# allocation, release no-ops and heap containers grown during a region must
# not touch freed or foreign memory. (ASan sees a region chunk as one heap
# block, so it cannot see misuse inside a live region; the escape checker is
# what rules that out.)
for test in test_region_baseline test_region_cycle test_region_early_exit \
    test_region_nested test_region_containers; do
    asan_log="$WORK_DIR/$test-asan.log"
    run_compiler compile "$MEMORY_TESTS/$test.seen" "$WORK_DIR/$test-asan" \
        --fast --sanitize=address --no-cache --target-cpu=x86-64 --jobs 1 \
        --opt-jobs 1 >"$asan_log" 2>&1 ||
        { sed -n '1,60p' "$asan_log" >&2; fail "$test did not compile with ASan"; }
    timeout --foreground --kill-after=5s 300s \
        bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
            --compile-log "$asan_log" -- "$WORK_DIR/$test-asan" \
            >>"$asan_log" 2>&1 ||
        { tail -n 60 "$asan_log" >&2; fail "$test failed under ASan"; }
    grep -q '^PASS: ' "$asan_log" ||
        { tail -n 40 "$asan_log" >&2; fail "$test printed no PASS under ASan"; }
done

# Region destructors under ASan: each runs exactly once and before any region
# memory is released.
for fixture in region_drop_order region_drop_reads_peer region_drop_creation_order; do
    asan_log="$WORK_DIR/$fixture-asan.log"
    run_compiler compile "$FIXTURES/happy/$fixture.seen" "$WORK_DIR/$fixture-asan" \
        --fast --sanitize=address --no-cache --target-cpu=x86-64 --jobs 1 \
        --opt-jobs 1 >"$asan_log" 2>&1 ||
        { sed -n '1,60p' "$asan_log" >&2; fail "$fixture did not compile with ASan"; }
    timeout --foreground --kill-after=5s 300s \
        bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
            --compile-log "$asan_log" -- "$WORK_DIR/$fixture-asan" \
            >>"$asan_log" 2>&1 ||
        { tail -n 60 "$asan_log" >&2; fail "$fixture failed under ASan"; }
    grep -q '^PASS: ' "$asan_log" ||
        { tail -n 40 "$asan_log" >&2; fail "$fixture printed no PASS under ASan"; }
done

# The same binary source compiled as an unmigrated module keeps the old
# unrouted region: routing without the escape check would be unsound.
unmigrated_log="$WORK_DIR/unmigrated.log"
SEEN_INTERNAL_UNMIGRATED_TESTS=1 run_compiler compile \
    "$MEMORY_TESTS/test_region_baseline.seen" "$WORK_DIR/unmigrated" \
    --fast --no-cache --jobs 1 --opt-jobs 1 >"$unmigrated_log" 2>&1 ||
    { sed -n '1,80p' "$unmigrated_log" >&2; fail "unmigrated build failed"; }
timeout --foreground --kill-after=5s 120s "$WORK_DIR/unmigrated" \
    >"$WORK_DIR/unmigrated.out" 2>&1 ||
    { cat "$WORK_DIR/unmigrated.out" >&2; fail "unmigrated run failed"; }
grep -q '^UNROUTED: ' "$WORK_DIR/unmigrated.out" ||
    fail "a module on the unmigrated list routed its region"

negatives=0
for source in "$FIXTURES"/invalid/*.seen; do
    name="$(basename "$source" .seen)"
    code="$(sed -n '1s|^// expect: ||p' "$source")"
    [ -n "$code" ] || fail "$name names no expected code"
    # outside { } fixtures need the safety-syntax parser.
    if grep -Eq '^[[:space:]]*outside[[:space:]]*\{' "$source" &&
        ! grep -Fq '"Outside"' "$SOURCES/parser/real_parser.seen"; then
        continue
    fi
    log="$WORK_DIR/invalid-$name.log"
    if run_compiler check "$source" >"$log" 2>&1; then
        sed -n '1,30p' "$log" >&2
        fail "$name was accepted"
    fi
    grep -Fq "$code" "$log" ||
        { sed -n '1,40p' "$log" >&2; fail "$name: expected $code"; }
    grep -Fq "$(basename "$source"):" "$log" ||
        fail "$name: diagnostic has no source position"
    negatives=$((negatives + 1))
done
[ "$negatives" -ge 20 ] || fail "expected at least 20 negative fixtures"

echo "PASS: regions route allocation, release on every exit path and reject $negatives escapes"
