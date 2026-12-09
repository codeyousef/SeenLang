#!/usr/bin/env bash
# Guard the shared compiled-fixture harness (scripts/compiled_fixture_support.sh)
# that most acceptance scripts use: failures keep their exact status, logs stay
# isolated, and missing, malformed or stale metadata never runs an executable.
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-compiled-fixture-harness
COMPILER="${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }

# Exact compiler/executable failure status under conditional callers.
(
    TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/compiled-fixture-status.XXXXXX")"
    FIXTURE_REUSE_OBJECTS=1
    FIXTURE_ARTIFACT_PREFIX=compiled-fixture-status
    source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
    probe="$ROOT_DIR/tests/fixtures/compiled-fixture-policy/exit_status.seen"
    compile_fixture fast exit-status "$probe"
    run_fixture fast exit-status pass
    status=0
    if run_fixture fast exit-status fail; then status=0; else status=$?; fi
    [ "$status" = 23 ] || { echo "FAIL: conditional fixture execution returned $status instead of 23" >&2; exit 1; }
    if rg -Fq 'PASS: fixture status probe' "$TMP_DIR/exit-status-fast.log"; then
        echo 'FAIL: failed execution log retained an earlier PASS' >&2; exit 1
    fi
    invalid="$ROOT_DIR/tests/fixtures/compiled-fixture-policy/compile_error_rejected.seen"
    expected=0
    if run_compiler compile "$invalid" "$TMP_DIR/expected-failure" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --frozen > "$TMP_DIR/expected-compiler-failure.log" 2>&1; then
        echo 'FAIL: deliberately invalid source compiled' >&2; exit 1
    else expected=$?; fi
    case "$expected" in 0|124|125|126|137|143) echo "FAIL: invalid compiler failure baseline $expected" >&2; exit 1 ;; esac
    status=0
    if compile_case fast exit-status "$invalid" stale; then status=0; else status=$?; fi
    [ "$status" = "$expected" ] || { echo "FAIL: conditional compile/run returned $status instead of compiler status $expected" >&2; exit 1; }
    status=0
    if run_fixture fast exit-status stale; then status=0; else status=$?; fi
    [ "$status" = "$expected" ] || { echo "FAIL: ignored compiler failure admitted a stale artifact (status $status)" >&2; exit 1; }
    if rg -Fq 'stale executable ran' "$TMP_DIR/00-active.log"; then
        echo 'FAIL: compiler failure executed an existing artifact' >&2; exit 1
    fi
    echo 'PASS: fixture failures preserve exact status and isolated logs under conditional callers'
)

# Real compiled fixture clones and metadata rejection.
(
    TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/fixture-metadata.XXXXXX")"
    FIXTURE_REUSE_OBJECTS=1
    FIXTURE_ARTIFACT_PREFIX=fixture-metadata
    source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
    fail() { printf 'FAIL: compiled fixture metadata: %s\n' "$*" >&2; exit 1; }

    compile_fixture fast probe "$ROOT_DIR/tests/fixtures/compiled-fixture-policy/exit_status.seen"

    copy_probe() {
        local name=$1 suffix
        for suffix in '' .log .compile.log .compile.status; do
            cp -- "$TMP_DIR/probe-fast$suffix" "$TMP_DIR/$name-fast$suffix"
        done
        cmp -- "$TMP_DIR/probe-fast" "$TMP_DIR/$name-fast"
    }

    copy_probe clone
    run_fixture fast clone pass
    grep -Fxq 'PASS: fixture status probe' "$TMP_DIR/clone-fast.log"

    for missing in log status; do
        name="missing-$missing"
        copy_probe "$name"
        rm -- "$TMP_DIR/$name-fast.compile.$missing"
        status=0
        run_fixture fast "$name" >"$TMP_DIR/$name.rejection.log" 2>&1 || status=$?
        expected=1
        if [ "$missing" = status ]; then expected=126; fi
        [ "$status" -eq "$expected" ] || fail "$name returned $status, expected $expected"
        [ ! -e "$TMP_DIR/$name-fast.run.status" ] || fail "$name reached execution"
    done

    copy_probe invalid-status
    printf 'not-a-status\n' > "$TMP_DIR/invalid-status-fast.compile.status"
    status=0
    run_fixture fast invalid-status >"$TMP_DIR/invalid-status.rejection.log" 2>&1 || status=$?
    [ "$status" -eq 126 ] || fail 'malformed compile status was accepted'
    [ ! -e "$TMP_DIR/invalid-status-fast.run.status" ] || fail 'malformed status reached execution'

    copy_probe missing-binary
    rm -- "$TMP_DIR/missing-binary-fast"
    status=0
    run_fixture fast missing-binary >"$TMP_DIR/missing-binary.rejection.log" 2>&1 || status=$?
    [ "$status" -eq 127 ] || fail 'stale successful metadata hid a missing executable'

    status=0
    compile_fixture fast rejected "$ROOT_DIR/tests/fixtures/compiled-fixture-policy/compile_error_rejected.seen" || status=$?
    [ "$status" -ne 0 ] || fail 'invalid source compiled successfully'
    [ ! -e "$TMP_DIR/rejected-fast" ] || fail 'failed compilation produced an executable'
    grep -Fq 'unknown_fixture_status_symbol' "$TMP_DIR/rejected-fast.compile.log"
    compiled_status=$status
    status=0
    run_fixture fast rejected >"$TMP_DIR/rejected.rejection.log" 2>&1 || status=$?
    [ "$status" -eq "$compiled_status" ] || fail 'failed compile status was not preserved'
    [ ! -e "$TMP_DIR/rejected-fast.run.status" ] || fail 'rejected compilation reached execution'

    run_fixture fast clone pass
    grep -Fxq 'PASS: fixture status probe' "$TMP_DIR/clone-fast.log"
    echo 'PASS: real compiled fixture clones preserve evidence and reject missing, malformed and stale metadata'
)
