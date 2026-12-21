#!/usr/bin/env bash
# Operators on every pair of number types, every implicit number conversion in
# every place a value is stored, and inherited methods for every kind of value.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
COMPILER="${COMPILER:-$ROOT/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT/scripts/run_capped_regression.sh"
SCOPE=seen-value-matrix
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED="$ROOT/scripts/run_attested_seen.sh"
mkdir -p "$ROOT/.seen/agent-tools"
WORK="$(mktemp -d "$ROOT/.seen/agent-tools/value-matrix.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT

status=0
for area in operators conversions inheritance; do
    python3 "$ROOT/tests/fixtures/value-matrix/generate.py" "$area" "$WORK/$area.seen" "$WORK/$area.txt"
    if ! bash "$ATTESTED" "$COMPILER" compile "$WORK/$area.seen" "$WORK/$area" \
        --no-cache --fast >"$WORK/log" 2>&1; then
        tail -n 20 "$WORK/log" >&2
        echo "FAIL: $area does not compile" >&2
        status=1
        continue
    fi
    "$WORK/$area" >"$WORK/got" || { echo "FAIL: $area exited with an error" >&2; status=1; }
    if diff "$WORK/$area.txt" "$WORK/got" >"$WORK/diff"; then
        echo "$area: $(wc -l <"$WORK/$area.txt") cases match"
    else
        head -n 20 "$WORK/diff" >&2
        echo "FAIL: $area: wrong values" >&2
        status=1
    fi
done
exit "$status"
