#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-generic-reprc-abi
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/generic-reprc-abi.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=generic-reprc-abi
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
for name in fields methods plain pointer_stores; do
    source="$ROOT_DIR/tests/fixtures/reprc-generic-abi/$name.seen"
    run_compiler check "$source" > "$TMP_DIR/$name-check.log" 2>&1
    for profile in fast release undefined address; do
        compile_case "$profile" "$name" "$source"
    done
done
python3 - "$TMP_DIR" <<'PY'
from pathlib import Path
import re
import sys
root = Path(sys.argv[1])
for profile in ('fast', 'release', 'undefined', 'address'):
    modules = [p.read_text() for p in (root / f'methods-{profile}-ir').glob('*.ll')]
    definitions = '\n'.join(modules)
    for method, aggregate in [('GenericSpanProbe_lengthOf', 'Span'),
                              ('GenericSpanProbe_mutableLengthOf', 'MutableSpan')]:
        # Span<UInt8> may be its own concrete class (Span's methods return
        # Result<Span<T>, ...>); that class is named by its hosted identity.
        hosted = '__seen_module_' + ('hosted/aggregate/seen_std.src.inference.span::' + aggregate + '<UInt8>').encode().hex() + '_'
        spelled = '(?:' + aggregate + '|' + re.escape(hosted) + ')'
        assert re.search(r'define[^\n]*@' + method + r'\(ptr[^,]*, %' + spelled + r' ', definitions), method
        assert re.search(r'call[^\n]*@' + method + r'\(ptr[^,]*, %' + spelled + r' ', definitions), method
print('PASS: concrete aggregate method call/definition IR contracts')
PY
# Zero aggregates from __default<T>() and the trusted-source ownership of the
# intrinsic during generic aggregate specialization (compiler unit test).
run_compiler compile "$ROOT_DIR/compiler_seen/tests/generic_aggregate_defaults.seen" \
    "$TMP_DIR/generic-aggregate-defaults" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
    >"$TMP_DIR/generic-aggregate-defaults.compile.log" 2>&1
timeout --foreground --kill-after=5s 60s "$TMP_DIR/generic-aggregate-defaults" \
    >"$TMP_DIR/generic-aggregate-defaults.run.log" 2>&1
grep -Fxq 'PASS: aggregate default constants and intrinsic source ownership' \
    "$TMP_DIR/generic-aggregate-defaults.run.log"
echo 'PASS: generic and plain repr(C) value storage and method ABI'
