#!/usr/bin/env bash
# An operator after `value as T` applies to the cast value. `as Int < limit`
# was read as a generic type, which dropped the comparison and the code after it.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-cast-operators
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED="$ROOT/scripts/run_attested_seen.sh"
CASES="$ROOT/tests/fixtures/cast-operators"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/cast-operators.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
bash "$ATTESTED" "$COMPILER" compile "$CASES/operators.seen" "$WORK/operators" --fast --no-cache \
    >"$WORK/log" 2>&1 || { tail -n 20 "$WORK/log" >&2; echo "FAIL: operators.seen did not compile" >&2; exit 1; }
"$WORK/operators" >"$WORK/out"
diff -u "$CASES/operators.out" "$WORK/out" || { echo "FAIL: an operator after a cast is wrong" >&2; exit 1; }
echo "PASS: operators after a cast apply to the cast value"
