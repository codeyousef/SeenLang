#!/usr/bin/env bash
# Every diagnostic code a test expects must still exist in the compiler.
# Codes are raw strings (no catalogue yet), so a renamed or removed code would
# otherwise leave fixtures and contract scripts waiting for a diagnostic that
# can never come. Sources of expected codes:
#   - fixture header lines: `// EXPECT: E_X`, `// EXPECT-ERROR: ... E_X ...`
#   - CODES="..." lists and `grep ... E_X` checks in tests/misc_root_tests
# Static, needs no compiler: it runs in the prebuild gates.
set -euo pipefail

ROOT="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
fail() { echo "FAIL: diagnostic code catalogue: $*" >&2; exit 1; }

known="$(grep -rhoE 'E_[A-Z][A-Z0-9_]+' "$ROOT/compiler_seen/src" | sort -u)"
[ -n "$known" ] || fail "no diagnostic codes found in compiler_seen/src"

expected="$(
    {
        grep -rhE '^// *EXPECT[A-Z-]*:' "$ROOT/tests" | grep -oE '\bE_[A-Z][A-Z0-9_]+' || true
        grep -hE '^[A-Z_]*CODES="|^[[:space:]]*E_[A-Z0-9_]+( E_[A-Z0-9_]+)*[[:space:]\\"]*$' \
            "$ROOT"/tests/misc_root_tests/*.sh | grep -oE '\bE_[A-Z][A-Z0-9_]+' || true
        grep -hE 'grep -[A-Za-z]*q?[A-Za-z]* .?(error\[)?E_[A-Z]' \
            "$ROOT"/tests/misc_root_tests/*.sh | grep -oE '\bE_[A-Z][A-Z0-9_]+' || true
    } | sort -u
)"
[ -n "$expected" ] || fail "no expected codes found in tests (pattern drift?)"

missing="$(comm -13 <(printf '%s\n' "$known") <(printf '%s\n' "$expected"))"
if [ -n "$missing" ]; then
    printf 'Expected by tests but absent from compiler_seen/src:\n%s\n' "$missing" >&2
    while IFS= read -r code; do
        grep -rlE "\\b$code\\b" "$ROOT/tests" | head -3 | sed "s|^$ROOT/|  $code: |" >&2
    done <<< "$missing"
    fail "$(printf '%s\n' "$missing" | wc -l | tr -d ' ') stale diagnostic code(s)"
fi

echo "PASS: diagnostic code catalogue ($(printf '%s\n' "$expected" | wc -l | tr -d ' ') expected codes all exist in the compiler)"
