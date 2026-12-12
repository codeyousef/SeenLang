#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
source "$ROOT_DIR/scripts/seen_cache_args.sh"
SEEN_BIN=${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-unimported-extension-contract
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$SEEN_BIN" -- bash "$0" "$@"
fi
SEEN_BIN="${SEEN_CAPPED_REGRESSION_COMPILER:-$SEEN_BIN}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$SEEN_BIN"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
RELEASE_TARGET_CPU=${SEEN_RELEASE_CPU_BASELINE:-x86-64}
case "$RELEASE_TARGET_CPU" in
    x86-64|x86-64-v3) ;;
    *)
        echo "FAIL: unsupported extension contract CPU baseline: $RELEASE_TARGET_CPU" >&2
        exit 2
        ;;
esac
BASELINE_CHECKER="$ROOT_DIR/scripts/check_x86_executable_baseline.sh"
INVALID="$ROOT_DIR/tests/fixtures/fel-1535/unimported_extension.seen"
VALID="$ROOT_DIR/tests/fixtures/fel-1535/imported_extension.seen"
WORK_DIR=$(mktemp -d "$SEEN_ARTIFACT_ROOT/unimported-extension-contract.XXXXXX")
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$WORK_DIR" in
            "$SEEN_ARTIFACT_ROOT"/unimported-extension-contract.*)
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    [ "$(dirname -- "$WORK_DIR")" = "$SEEN_ARTIFACT_ROOT" ] || return 1
                rm -rf -- "$WORK_DIR" ;;
            *) return 1 ;;
        esac
    else echo "Preserved failed FEL-1535 artifacts: $WORK_DIR" >&2; fi
}
trap cleanup EXIT

run_seen() {
    bash "$ATTESTED_SEEN" "$SEEN_BIN" "$@"
}

if run_seen check "$INVALID" >"$WORK_DIR/check-invalid.log" 2>&1; then
    echo "FAIL: unimported extension-style call passed check" >&2
    exit 1
fi
grep -Fq 'E009' "$WORK_DIR/check-invalid.log"
grep -Fq 'unresolved function `lines`' "$WORK_DIR/check-invalid.log"

if run_seen compile "$INVALID" "$WORK_DIR/invalid" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork \
    --target-cpu "$RELEASE_TARGET_CPU" \
    >"$WORK_DIR/compile-invalid.log" 2>&1; then
    echo "FAIL: unimported extension-style call compiled" >&2
    exit 1
fi
grep -Fq 'unresolved function `lines`' "$WORK_DIR/compile-invalid.log"
test ! -e "$WORK_DIR/invalid"

# Run the positive in both ownership modes even when the enclosing group
# supplied the internal legacy switch. The fast and release binaries below
# execute the default and explicit arguments and check receiver evaluation.
env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$SEEN_BIN" check "$VALID" \
    >"$WORK_DIR/check-valid-strict.log" 2>&1
if env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$SEEN_BIN" check \
    "$ROOT_DIR/tests/fixtures/fel-1535/consumed_receiver.seen" >"$WORK_DIR/check-move.log" 2>&1; then
    echo "FAIL: consuming an imported receiver allowed further use" >&2
    exit 1
fi
grep -Fq 'E_OWNERSHIP_USE_AFTER_MOVE' "$WORK_DIR/check-move.log"
if env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$SEEN_BIN" check \
    "$ROOT_DIR/tests/fixtures/fel-1535/wrong_receiver.seen" >"$WORK_DIR/check-wrong-receiver.log" 2>&1; then
    echo "FAIL: imported function accepted an unrelated receiver" >&2
    exit 1
fi
grep -Fq 'E_UNKNOWN_METHOD' "$WORK_DIR/check-wrong-receiver.log"

if run_seen check "$ROOT_DIR/tests/fixtures/fel-1535/wrong_argument.seen" \
    >"$WORK_DIR/check-wrong-argument.log" 2>&1; then
    echo "FAIL: imported receiver call accepted an incompatible explicit argument" >&2
    exit 1
fi
grep -Fq 'E015' "$WORK_DIR/check-wrong-argument.log"

# Function parameter defaults are restricted to constant values. A call is
# equally invalid in either spelling; the two source lines must each fail.
if run_seen check "$ROOT_DIR/tests/fixtures/fel-1535/parameter_call_defaults.seen" \
    >"$WORK_DIR/check-parameter-defaults.log" 2>&1; then
    echo "FAIL: nonconstant parameter defaults were accepted" >&2
    exit 1
fi
test "$(grep -c 'E_DEFAULT_NOT_CONSTANT' "$WORK_DIR/check-parameter-defaults.log")" -ge 2

env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$SEEN_BIN" check "$VALID" >"$WORK_DIR/check-valid.log" 2>&1
env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$SEEN_BIN" compile "$VALID" "$WORK_DIR/valid-fast" --fast --no-cache --no-fork \
    --target-cpu "$RELEASE_TARGET_CPU" --emit-module-ir-dir "$WORK_DIR/valid-fast-ir" \
    >"$WORK_DIR/compile-fast.log" 2>&1
bash "$BASELINE_CHECKER" "$RELEASE_TARGET_CPU" "$WORK_DIR/valid-fast"
timeout --kill-after=5s 120s "$WORK_DIR/valid-fast"
env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$SEEN_BIN" compile "$VALID" "$WORK_DIR/valid-release" --release --lto thin \
    --no-fork --no-cache --target-cpu "$RELEASE_TARGET_CPU" --emit-module-ir-dir "$WORK_DIR/valid-release-ir" \
    >"$WORK_DIR/compile-release.log" 2>&1
bash "$BASELINE_CHECKER" "$RELEASE_TARGET_CPU" "$WORK_DIR/valid-release"
timeout --kill-after=5s 120s "$WORK_DIR/valid-release"

python3 -I "$ROOT_DIR/tests/misc_root_tests/extension_call_ir.py" \
    "$WORK_DIR/valid-fast-ir/seen_module_0.ll" "$WORK_DIR/valid-release-ir/seen_module_0.ll"

# A same-named free function in the graph cannot turn real Array methods
# into unimported extensions. Keep the rejected String.lines control above.
COLLISION="$ROOT_DIR/tests/fixtures/fel-1535/array_collision.seen"
run_seen check "$COLLISION" >"$WORK_DIR/collision-check.log" 2>&1
for profile in fast release; do
    flags=(--fast)
    if [ "$profile" = release ]; then flags=(--release --lto thin); fi
    run_seen compile "$COLLISION" "$WORK_DIR/collision-$profile" "${flags[@]}" \
        ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork --target-cpu "$RELEASE_TARGET_CPU" \
        >"$WORK_DIR/collision-$profile.compile.log" 2>&1
    bash "$BASELINE_CHECKER" "$RELEASE_TARGET_CPU" "$WORK_DIR/collision-$profile"
    timeout --kill-after=5s 120s "$WORK_DIR/collision-$profile"
done

echo "PASS: FEL-1535 extension-style import contract"
