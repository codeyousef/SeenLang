#!/usr/bin/env bash
# Cheap CI preflight: catch syntax and invocation-mode mistakes before any
# minutes-long compiler bootstrap starts.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/.." && pwd -P)"
cd -- "$ROOT_DIR"

python3 scripts/check_ci_invocation_modes.py "$ROOT_DIR"

status=0
while IFS= read -r script; do
    if ! bash -n "$script" 2>/dev/null; then
        echo "FAIL: shell syntax error: $script" >&2
        bash -n "$script" >&2 || true
        status=1
    fi
done < <(git ls-files '*.sh')
[ "$status" -eq 0 ] || exit 1

# Runtime ownership regressions must fail before the minutes-long bootstrap.
# The contract test compiles directly against seen_runtime.c and exercises the
# string view/ownership protocol, including array assignment from a dead
# C-call thunk frame.
PREFLIGHT_WORK="$(mktemp -d "${TMPDIR:-/tmp}/seen-preflight.XXXXXX")"
cleanup_preflight() {
    rm -rf -- "$PREFLIGHT_WORK"
}
trap cleanup_preflight EXIT

CC_BIN="${CC:-clang}"
if ! command -v "$CC_BIN" >/dev/null 2>&1; then
    CC_BIN=cc
fi
"$CC_BIN" -std=gnu11 -O1 -g -Wall -Wextra -Werror -pthread \
    -DSEEN_STRING_TEST_RC=1 -I "$ROOT_DIR/seen_runtime" -c \
    "$ROOT_DIR/tests/compiler_regressions/seen_string_value_contract.c" \
    -o "$PREFLIGHT_WORK/seen_string_value_contract.o"
"$CC_BIN" -O1 -g -pthread \
    "$PREFLIGHT_WORK/seen_string_value_contract.o" \
    "$ROOT_DIR/seen_runtime/seen_runtime.c" \
    "$ROOT_DIR/seen_runtime/seen_region.c" \
    -o "$PREFLIGHT_WORK/seen_string_value_contract" -lm -ldl
timeout --foreground --kill-after=5s 120s \
    "$PREFLIGHT_WORK/seen_string_value_contract"

echo "PASS: CI preflight (script modes, shell syntax, runtime string contract)"
