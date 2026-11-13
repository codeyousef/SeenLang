#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-value-call-boxing
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/value-call-boxing.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=value-call-boxing
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_PACKAGE_CLIENT="$ROOT/.seen/agent-tools/seen-pkg" GOPROXY=off GOSUMDB=off
source "$ROOT/scripts/compiled_fixture_support.sh"
compile_case fast boxing "$ROOT/compiler_seen/tests/value_call_boxing_codegen.seen"
grep -Fxq 'PASS: Value call materialization and Option/Result box ABI' "$TMP_DIR/boxing-fast.log"
compile_case fast inference "$ROOT/compiler_seen/tests/value_count_inference.seen"
grep -Fxq 'PASS: explicit Value free infers one owned count without moving caller copies' "$TMP_DIR/inference-fast.log"
source="$ROOT/tests/fixtures/value-count-inference/main.seen"
run_compiler check "$source" --explain-conventions >"$TMP_DIR/value-counts.check" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" value-counts "$source"
    grep -Fxq 'PASS: annotation-free Value count sinks preserve caller copies' "$TMP_DIR/value-counts-$profile.log"
done
echo 'PASS: guarded Value call and box boundaries'
