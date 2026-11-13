#!/usr/bin/env bash
# Every standard-library module must check on its own. Module discovery is
# explicit (a module is compiled only when imported), so a public module no
# internal code imports would otherwise rot unseen. For each seen_std/src
# module a generated program imports it and `seen check` runs on that
# program; all failures are listed, then the script fails if there were any.
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-stdlib-module-check-sweep
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/stdlib-sweep.XXXXXX")"
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$WORK_DIR" in
            "$SEEN_ARTIFACT_ROOT"/stdlib-sweep.*)
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] && rm -rf -- "$WORK_DIR" ;;
            *) status=1 ;;
        esac
    else
        echo "Preserved stdlib sweep artifacts: $WORK_DIR" >&2
    fi
    exit "$status"
}
trap cleanup EXIT

checked=0
failed=0
failures="$WORK_DIR/failures.txt"
: > "$failures"
while IFS= read -r source; do
    relative="${source#"$ROOT_DIR/seen_std/src/"}"
    module="${relative%.seen}"
    module="${module//\//.}"
    label="${module//./_}"
    program="$WORK_DIR/check_$label.seen"
    printf 'import %s\n\nfun main() r: Int {\n    return 0\n}\n' "$module" > "$program"
    log="$WORK_DIR/check_$label.log"
    # The module migration list still applies, but the old-suite switch
    # must not make already migrated modules skip their reference rules.
    status=0
    timeout --foreground --kill-after=5s 300s \
        env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" check "$program" >"$log" 2>&1 || status=$?
    printf '%s\n' "$status" > "$WORK_DIR/check_$label.status"
    if [ "$status" -ne 0 ]; then
        # Stop the queue on containment, timeout, launch or resource failure.
        # Preserve the real status; `if ! timeout` would replace it with 0.
        case "$status" in
            124|125|126|127|137|143)
                cat "$log" >&2
                echo "RESOURCE STOP: stdlib sweep stopped at $module (status $status)" >&2
                exit "$status"
                ;;
        esac
        if grep -qiE 'resource stop:|out of memory|cannot allocate memory|resource temporarily unavailable|cannot fork|fork: retry|failed to create (a )?thread' "$log"; then
            cat "$log" >&2
            echo "RESOURCE STOP: stdlib sweep stopped at $module (status $status)" >&2
            exit "$status"
        fi
        failed=$((failed + 1))
        first="$(sed -E 's/\x1b\[[0-9;]*m//g' "$log" | grep -m1 -E 'error\[|Error' || true)"
        printf '%s: %s\n' "$module" "$first" >> "$failures"
    fi
    checked=$((checked + 1))
done < <(find "$ROOT_DIR/seen_std/src" -type f -name '*.seen' | LC_ALL=C sort)

[ "$checked" -gt 0 ] || { echo "FAIL: stdlib sweep found no modules" >&2; exit 1; }
if [ "$failed" -ne 0 ]; then
    cat "$failures" >&2
    echo "FAIL: $failed of $checked standard-library modules do not check" >&2
    exit 1
fi
echo "PASS: all $checked standard-library modules check on their own"
