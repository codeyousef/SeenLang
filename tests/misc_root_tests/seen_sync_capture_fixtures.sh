#!/usr/bin/env bash
# Share/parallel_for capture rules: programs the compiler must reject with
# a specific error code, and accepted controls that must compile and run.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
FIXTURES="$ROOT_DIR/tests/fixtures/sync"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-sync-capture-fixtures
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- \
        bash "$0" "$@"
fi
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ARTIFACT_ROOT="$SEEN_ARTIFACT_ROOT"
TMP_DIR="$(mktemp -d "$ARTIFACT_ROOT/seen-sync-capture.XXXXXX")"
cleanup() {
    case "$TMP_DIR" in
        "$ARTIFACT_ROOT"/seen-sync-capture.*)
            [ -d "$TMP_DIR" ] && [ ! -L "$TMP_DIR" ] || return 1
            rm -rf -- "$TMP_DIR"
            ;;
        *) echo "refusing to remove unexpected test path: $TMP_DIR" >&2; return 1 ;;
    esac
}
trap cleanup EXIT

run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }

expect_rejection() {
    local name="$1" code="$2"
    if run_compiler check "$FIXTURES/$name.seen" >"$TMP_DIR/$name.log" 2>&1; then
        echo "FAIL: $name.seen was accepted; expected $code" >&2
        exit 1
    fi
    grep -Fq "$code" "$TMP_DIR/$name.log" || {
        echo "FAIL: $name.seen was rejected without $code" >&2
        cat "$TMP_DIR/$name.log" >&2
        exit 1
    }
}

expect_rejection send-share-invalid E_PROPERTY_MUTABLE_FIELD
expect_rejection foundation-name-spoof-invalid E_PROPERTY_FIELD
expect_rejection parallel-capture-bare-field E_CAPTURE_FIELD
expect_rejection parallel-capture-mutable-global E_CAPTURE_MUTABLE
expect_rejection parallel-capture-call-unshareable E_CAPTURE_SHARE
# FEL-3165 rule C3: a closure stored in a Send job captures only Send values.
expect_rejection closure-task-capture-not-send E_CAPTURE_SEND
expect_rejection closure-task-function-value E_CAPTURE_SEND
# FEL-3122: a parallel_for body that writes a per-thread mutable global
# through calls (an assignment two calls away, a method's receiver write).
expect_rejection parallel-call-global-write E_TASK_GLOBAL_WRITE
for callee in record note; do
    grep -Fq "calls \`$callee\`, which writes the mutable global" \
        "$TMP_DIR/parallel-call-global-write.log" || {
        echo "FAIL: the call to $callee in parallel_for was not reported" >&2
        cat "$TMP_DIR/parallel-call-global-write.log" >&2
        exit 1
    }
done
# The same per-thread writes as parallel-call-global-ok, each just outside
# its `unsafe` block: only writes lexically inside `unsafe` are deliberate.
expect_rejection parallel-call-global-unsafe-outside E_TASK_GLOBAL_WRITE
for callee in remember bump keep log place; do
    grep -Fq "calls \`$callee\`, which writes the mutable global" \
        "$TMP_DIR/parallel-call-global-unsafe-outside.log" || {
        echo "FAIL: the write outside unsafe in $callee was not reported" >&2
        cat "$TMP_DIR/parallel-call-global-unsafe-outside.log" >&2
        exit 1
    }
done
# Unknown effects (a call that runs a function value) in a parallel_for body
# of a program with a per-thread global writer, and executor-task closures
# stored in a @send job: written directly, through a call, as a named function.
expect_rejection parallel-unknown-effects-global-write E_TASK_GLOBAL_WRITE
grep -Fq "calls \`apply\`, whose effects cannot be worked out" \
    "$TMP_DIR/parallel-unknown-effects-global-write.log" || {
    echo "FAIL: the opaque call in parallel_for was not reported" >&2
    cat "$TMP_DIR/parallel-unknown-effects-global-write.log" >&2
    exit 1
}
expect_rejection task-closure-global-write E_TASK_GLOBAL_WRITE
for expected in "\`Job.run\` (run by an executor task on a worker thread) writes the mutable global \`completed\`" \
    "\`Job.run\` (run by an executor task on a worker thread) calls \`markDone\`, which writes" \
    "function value stored in \`Job.run\` (run by an executor task on a worker thread), which writes"; do
    grep -Fq "$expected" "$TMP_DIR/task-closure-global-write.log" || {
        echo "FAIL: task closure write not reported: $expected" >&2
        cat "$TMP_DIR/task-closure-global-write.log" >&2
        exit 1
    }
done
grep -Fq "capture 'tally' of type '" "$TMP_DIR/parallel-capture-call-unshareable.log" &&
    ! grep -Fq "of type 'Unknown'" "$TMP_DIR/parallel-capture-call-unshareable.log" || {
    echo "FAIL: a call-initialised capture was not typed from its callee" >&2
    cat "$TMP_DIR/parallel-capture-call-unshareable.log" >&2
    exit 1
}

run_compiler compile "$FIXTURES/parallel-capture-explicit-field.seen" \
    "$TMP_DIR/explicit-field" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/explicit-field.log" 2>&1
"$TMP_DIR/explicit-field"
run_compiler compile "$FIXTURES/parallel-capture-immutable-global.seen" \
    "$TMP_DIR/immutable-global" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/immutable-global.log" 2>&1
"$TMP_DIR/immutable-global" | LC_ALL=C sort -n >"$TMP_DIR/immutable-global.out"
printf '7\n8\n9\n10\n' | cmp -s - "$TMP_DIR/immutable-global.out" || {
    echo "FAIL: immutable-global capture printed the wrong values" >&2
    exit 1
}
run_compiler compile "$FIXTURES/parallel-capture-call-results.seen" \
    "$TMP_DIR/call-results" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/call-results.log" 2>&1 || {
    cat "$TMP_DIR/call-results.log" >&2
    echo "FAIL: call-initialised Share captures were rejected" >&2
    exit 1
}
"$TMP_DIR/call-results" | LC_ALL=C sort -n >"$TMP_DIR/call-results.out"
printf '1111\n1112\n1113\n1114\n' | cmp -s - "$TMP_DIR/call-results.out" || {
    echo "FAIL: call-initialised captures printed the wrong values" >&2
    exit 1
}
run_compiler compile "$FIXTURES/closure-task-capture-send.seen" \
    "$TMP_DIR/closure-task-send" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/closure-task-send.log" 2>&1 || {
    cat "$TMP_DIR/closure-task-send.log" >&2
    echo "FAIL: a Send job closure capturing Send values was rejected" >&2
    exit 1
}
[ "$("$TMP_DIR/closure-task-send")" = 42 ] || {
    echo "FAIL: a Send job closure printed the wrong value" >&2
    exit 1
}
run_compiler compile "$FIXTURES/parallel-call-global-ok.seen" \
    "$TMP_DIR/call-global-ok" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/call-global-ok.log" 2>&1 || {
    cat "$TMP_DIR/call-global-ok.log" >&2
    echo "FAIL: parallel_for calls to synchronised, read-only or unsafe per-thread globals were rejected (every write form, unsafe body, unsafe fun)" >&2
    exit 1
}
[ "$("$TMP_DIR/call-global-ok")" = 10 ] || {
    echo "FAIL: parallel_for workers did not combine through the synchronised global" >&2
    exit 1
}
run_compiler compile "$FIXTURES/parallel-unknown-effects-ok.seen" \
    "$TMP_DIR/unknown-effects-ok" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/unknown-effects-ok.log" 2>&1 || {
    cat "$TMP_DIR/unknown-effects-ok.log" >&2
    echo "FAIL: opaque calls were rejected in a program with no per-thread global writer" >&2
    exit 1
}
[ "$("$TMP_DIR/unknown-effects-ok" | tr '\n' ' ')" = "10 7 " ] || {
    echo "FAIL: parallel-unknown-effects-ok printed the wrong values" >&2
    exit 1
}
echo "PASS: Share, Send and parallel_for capture rules reject eleven programs by code and accept six controls"
