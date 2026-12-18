#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-tee-stub-contract
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/tee-stub-contract.XXXXXX")"
FIXTURE_REUSE_OBJECTS=1
FIXTURE_ARTIFACT_PREFIX=tee-stub-contract
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"

# Exercise both sides of the runtime opt-in contract in separate processes.
compile_fixture fast availability "$ROOT_DIR/packages/seen_enclave/tests/tee_availability_gate.seen"
SEEN_TEE_ALLOW_STUB=0 run_fixture fast availability
compile_fixture fast roundtrip "$ROOT_DIR/packages/seen_enclave/tests/tee_stub_roundtrip.seen"
SEEN_TEE_ALLOW_STUB=1 run_fixture fast roundtrip
echo 'PASS: TEE stub requires opt-in and preserves sealed data and attestation'
