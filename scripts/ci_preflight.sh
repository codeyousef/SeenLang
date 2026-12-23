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

echo "PASS: CI preflight (script modes and shell syntax)"
