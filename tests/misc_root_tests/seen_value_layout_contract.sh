#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-value-layout-contract
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
unset SEEN_INTERNAL_UNMIGRATED_TESTS
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/value-layout.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=value-layout
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
# Run the lowering helper contract before native language behavior. A source
# fixture without execution cannot establish callback/state restoration rules.
# Held LocalTypeEnv migration: this compiler test calls compiler modules that
# alias global codegen state (getFeature*Impl getters returning globals, which
# createDeclarationItemContextWithGlobalStateImpl stores), so all-rules
# checking correctly rejects it. Compile it under the unmigrated switch like
# those modules; remove this override with that migration.
run_compiler() { SEEN_INTERNAL_UNMIGRATED_TESTS=1 bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
source="$ROOT_DIR/compiler_seen/tests/inline_value_fields_codegen.seen"
run_compiler check "$source" > "$TMP_DIR/helpers-check.log" 2>&1
compile_case fast helpers "$source"
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
source="$ROOT_DIR/tests/fixtures/value-copy-lifecycle/main.seen"
run_compiler check "$source" > "$TMP_DIR/lifecycle-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" lifecycle "$source"
done
