#!/usr/bin/env bash
# A generic class with its own drop(), used in a field, inside Option<T> and
# in an Array at two type arguments across modules, calls its specialized
# drop exactly once per instance. Plain and AddressSanitizer runs.
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-generic-class-drop
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
# Full rules: automatic drop runs the specialized drop through every glue site.
unset SEEN_INTERNAL_UNMIGRATED_TESTS
TMP_DIR=$(mktemp -d "$SEEN_ARTIFACT_ROOT/generic-class-drop.XXXXXX")
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=generic-class-drop
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
source="$ROOT_DIR/tests/fixtures/generic-class-drop/main.seen"
for profile in fast address; do
    compile_case "$profile" gdrop "$source"
    grep -Fxq 'PASS: generic class drop() runs once per concrete instance' \
        "$TMP_DIR/gdrop-$profile.log"
done
echo 'PASS: generic class drop is specialized per instance (plain and ASan)'
