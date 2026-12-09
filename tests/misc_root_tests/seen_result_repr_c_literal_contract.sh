#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-result-repr-c-literal
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURE="$ROOT_DIR/tests/fixtures/fel-1573/result_literal.seen"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/result-repr-c-literal.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/result-repr-c-literal.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved Result repr(C) artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

run_compiler() {
    bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

for profile in fast release; do
    output="$WORK_DIR/result-literal-$profile"
    ir_dir="$WORK_DIR/ir-$profile"
    log="$WORK_DIR/result-literal-$profile.log"
    flags=(--no-cache --frozen --target-cpu=x86-64 --jobs 1 --opt-jobs 1
        --emit-module-ir-dir "$ir_dir")
    if [ "$profile" = release ]; then
        flags+=(--release --lto=thin)
    else
        flags+=(--fast)
    fi
    run_compiler check "$FIXTURE" >"$log" 2>&1
    run_compiler compile "$FIXTURE" "$output" "${flags[@]}" >>"$log" 2>&1
    timeout --foreground --kill-after=5s 60s "$output" >>"$log" 2>&1
done

RESULT_IR="$WORK_DIR/result-literal.ll"
find "$WORK_DIR/ir-release" -maxdepth 1 -type f -name '*.ll' -print0 |
    sort -z | xargs -0 cat >"$RESULT_IR"
# FEL-1573: the BFloat16 literal reaches the Result constructor as the
# concrete aggregate, and no function taking the aggregate erases it to an
# eight-byte i64 slot.
python3 - "$RESULT_IR" <<'PYIR'
from pathlib import Path
import re
import sys

ir = Path(sys.argv[1]).read_text()
def body_of(name):
    functions = re.findall(r'^define[^\n]*@' + re.escape(name) +
                           r'\([^\n]*\{\n(.*?)^}', ir, re.M | re.S)
    assert len(functions) == 1, 'missing or duplicate function: ' + name
    return functions[0]

for name in ('sameModuleBits', 'crossModuleBits'):
    body = body_of(name)
    load = re.search(r'(%[\w.]+) = load %BFloat16, ptr (%[\w.]+)', body)
    assert load, 'literal payload was not loaded as concrete BFloat16: ' + name
    call = re.search(r'(?:tail )?call i64 @([^ (]+)\(%BFloat16 ' +
                     re.escape(load[1]) + r'\)', body)
    assert call, 'Result constructor did not receive the concrete aggregate: ' + name
    assert load.start() < call.start(), 'payload must be materialized before constructor'

takers = re.findall(r'^define[^\n]*\(([^\n]*%BFloat16 [^\n]*)\)[^\n]*\{\n(.*?)^}', ir, re.M | re.S)
assert takers, 'no function takes the concrete BFloat16 aggregate'
for _, body in takers:
    assert not re.search(r'store i64 %value\.arg', body), 'aggregate parameter erased to i64'
    for aggregate in re.findall(r'(%[\w.]+) = load %BFloat16, ptr', body):
        assert not re.search(r'store i64 ' + re.escape(aggregate) + r'(?:,|\s)', body), \
            'aggregate replacement erased to an eight-byte class slot'

print('PASS: same/cross-module concrete Result constructor keeps the aggregate payload')
PYIR

echo "PASS: FEL-1573 repr(C) Result literal contract"
