#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
F="$ROOT/tests/fixtures/p0-gate0-001"; C="$ROOT/scripts/check_gate0_certification.py"
WORK="$ROOT/.seen/p0-gate0-001-contract"
fail(){ echo "FAIL: P0-GATE0-001 contract: $*" >&2; exit 1; }
rm -rf -- "$WORK"; mkdir -p -- "$WORK"; trap 'rm -rf -- "$WORK"' EXIT
python3 -m py_compile "$C" "$ROOT/tests/runner/test_gate0_certification_unit.py" || fail syntax
python3 "$ROOT/tests/runner/test_gate0_certification_unit.py" >/dev/null || fail unit
python3 "$C" --evidence "$F/happy/evidence.json" >"$WORK/canonical.json" || fail P0-GATE0-001_happy
cmp -s "$F/happy/evidence.json" "$WORK/canonical.json" || fail canonical
if python3 "$C" --evidence "$F/invalid/evidence.json" >/dev/null 2>"$WORK/invalid.err"; then fail P0-GATE0-001_invalid; fi
grep -Fq p0.gate0.001.invalid "$WORK/invalid.err" || fail invalid-code
if python3 "$C" --evidence "$F/limit/evidence.json" >/dev/null 2>"$WORK/limit.err"; then fail P0-GATE0-001_limit; fi
grep -Fq p0.gate0.001.limit "$WORK/limit.err" || fail limit-code
status=0; python3 "$C" --evidence "$F/cancel/evidence.json" --test-cancel-after-read >/dev/null 2>"$WORK/cancel.err" || status=$?
[[ "$status" -eq 130 ]] || fail P0-GATE0-001_cancel
python3 "$C" --evidence "$F/happy/evidence.json" --fuzz-seconds "${SEEN_P0_GATE0_CONTRACT_FUZZ_SECONDS:-1}" --seed 1101 >/dev/null 2>"$WORK/fuzz.err" || fail fuzz
echo "PASS: P0-GATE0-001 certification contract"
