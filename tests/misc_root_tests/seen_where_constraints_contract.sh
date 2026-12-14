#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAP="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-where-constraints
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAP" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAP" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
ROOT_DIR="$ROOT"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/where-constraints.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=where-constraints
ATTESTED_SEEN="$ATTESTED"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
export SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages"
export SEEN_PACKAGE_CLIENT="${SEEN_PACKAGE_CLIENT:-$ROOT/.seen/agent-tools/seen-pkg}" GOPROXY=off GOSUMDB=off
source "$ROOT/scripts/compiled_fixture_support.sh"
compile_case fast parser "$ROOT/compiler_seen/tests/parser_where_constraints.seen"
grep -Fxq 'PASS: where constraints stay on functions and methods in full and declaration parsing' "$TMP_DIR/parser-fast.log"
echo 'PASS: function and method where metadata in both frontend passes'
