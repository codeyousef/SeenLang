#!/usr/bin/env bash
# A program function named like a C library, runtime or standard library
# function never replaces it, and wins over a builtin of the same name.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-native-names
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/native-names.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

cat >"$WORK/want" <<'WANT'
37 10 1.75
100 a text of some length 99
mine 5
4<x>
true false true
4 3
12 2 4
false true
false true
2 0
WANT
for mode in --fast --release; do
    bash "$ROOT/scripts/run_attested_seen.sh" "$COMPILER" compile \
        "$ROOT/tests/fixtures/native-names/names.seen" "$WORK/names" --no-cache "$mode" \
        >"$WORK/log" 2>&1 || { tail -n 20 "$WORK/log" >&2; fail "compile names.seen $mode"; }
    "$WORK/names" >"$WORK/got" 2>"$WORK/err" ||
        { tail -n 5 "$WORK/err" >&2; fail "names.seen $mode exited with an error"; }
    diff -u "$WORK/want" "$WORK/got" || fail "names.seen $mode: wrong output"
done
echo "PASS: program functions keep their own names apart from the C library, the runtime and builtins"
