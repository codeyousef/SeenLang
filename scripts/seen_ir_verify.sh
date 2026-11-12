#!/bin/bash
# seen_ir_verify.sh — structural LLVM IR validation for the Seen compiler.
#
# Runs llvm-as on every given module (catches malformed IR).
#
# Usage: seen_ir_verify.sh /tmp/seen_module_*.ll
# Exit code: 0 = clean, non-zero = errors found

set -euo pipefail

ERRORS=0

if [ $# -eq 0 ]; then
    echo "Usage: $0 file1.ll [file2.ll ...]"
    exit 1
fi

for ll in "$@"; do
    if [ ! -f "$ll" ]; then
        continue
    fi
    ERRFILE=$(mktemp "${TMPDIR:-/tmp}/seen_verify_XXXXXX.err")
    if ! llvm-as "$ll" -o /dev/null 2>"$ERRFILE"; then
        echo "STRUCTURAL ERROR in $ll:"
        cat "$ERRFILE"
        ERRORS=$((ERRORS + 1))
    fi
    rm -f "$ERRFILE"
done

if [ $ERRORS -gt 0 ]; then
    echo ""
    echo "llvm-as: $ERRORS file(s) with structural errors"
    exit 1
fi
