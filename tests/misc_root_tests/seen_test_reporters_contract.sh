#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
C="$ROOT/scripts/check_test_reporters.py"; H="$ROOT/tests/fixtures/test-001e/happy"
fail(){ echo "FAIL: test reporters: $*" >&2; exit 1; }
python3 "$ROOT/tests/runner/test_reporters_unit.py" >/dev/null || fail units
for pair in 'human report.txt' 'json report.json' 'junit report.xml'; do set -- $pair; python3 "$C" --format "$1" --validate "$H/$2" --fuzz-seconds "${SEEN_TEST_001E_FUZZ_SECONDS:-1}" --seed 1101 --benchmark-limit-ms 10 >/dev/null 2>"$ROOT/.seen/test-001e-$1.err" || fail "$1"; grep -Fq seed=1101 "$ROOT/.seen/test-001e-$1.err" || fail seed; done
[ -z "$(jobs -pr)" ] || fail cleanup
echo "PASS: human JSON and JUnit reporter contract"
