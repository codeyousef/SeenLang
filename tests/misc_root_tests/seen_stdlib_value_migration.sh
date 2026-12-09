#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-stdlib-value-migration
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
# Development migration probe: this can only add strict checks while the
# source modules still await their fresh evidence-backed list removal.
run_compiler() {
    env -u SEEN_INTERNAL_UNMIGRATED_TESTS \
        SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src.ffi.cinterop,seen_std.src.fs.types,seen_std.src.io.buffered \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/stdlib-value-migration.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=stdlib-value-migration
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
source="$ROOT_DIR/tests/fixtures/stdlib-value-migration/main.seen"
run_compiler check "$source" > "$TMP_DIR/values-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" values "$source"
done
source="$ROOT_DIR/tests/fixtures/stdlib-buffered-migration/main.seen"
run_compiler check "$source" > "$TMP_DIR/buffered-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" buffered "$source"
done
echo 'PASS: strict CString, filesystem and buffered value ownership'
