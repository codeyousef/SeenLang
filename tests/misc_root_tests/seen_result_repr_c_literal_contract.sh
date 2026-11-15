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
# The concrete Result clone stores a contiguous typed Array payload. Check
# both producers through the actual selected constructor and store method;
# the old erased malloc(2)/@Ok(i64) protocol is no longer this representation.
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
    constructor = body_of(call[1])
    # The concrete Ok builds its Result directly: the aggregate parameter is
    # spilled and appended to typed contiguous Array storage.
    pushes = re.findall(r'call i64 @seen_arr_push_typed\(ptr [^,]+, ptr (%[\w.]+), i64 [^)]+\)', constructor)
    assert pushes, 'Result payload did not enter typed contiguous Array storage: ' + name
    assert any(re.search(r'store %BFloat16 [^,]+, ptr ' + re.escape(ptr) + r'(?:\s|$)', constructor)
               for ptr in pushes), 'typed push did not read the concrete aggregate spill: ' + name
    assert not re.search(r'store i64 %value\.arg', constructor), 'aggregate parameter erased to i64'
    assert '@seen_inline_storage_alloc(' in constructor, 'concrete Result header was not allocated'

# The existing-slot branch (local.storeOk in main) uses the concrete
# storeOk, which keeps the aggregate and replaces it through descriptor-sized
# Array storage.
stores = re.findall(r'^define[^\n]*@([^ (]+__storeOk)\(ptr [^,]*, %BFloat16 [^\n]*\{\n', ir, re.M)
assert stores, 'no concrete Result<BFloat16, Int>.storeOk was emitted'
for store_name in set(stores):
    store = body_of(store_name)
    spill = re.search(r'store %BFloat16 (%[\w.]+), ptr (%[\w.]+)', store)
    assert spill, 'storeOk did not preserve its concrete payload'
    assert not re.search(r'store i64 %value\.arg', store), 'aggregate parameter erased to i64'
    for aggregate in re.findall(r'(%[\w.]+) = load %BFloat16, ptr', store):
        assert not re.search(r'store i64 ' + re.escape(aggregate) + r'(?:,|\s)', store), \
            'aggregate replacement erased to an eight-byte class slot'
    assert re.search(r'call void @Array_set\(ptr [^,]+, i64 [^,]+, ptr (%[\w.]+)\)', store), \
        'existing Result payload replacement did not use descriptor-sized Array storage'

print('PASS: same/cross-module concrete Result constructor and typed payload storage dataflow')
PYIR

echo "PASS: FEL-1573 repr(C) Result literal contract"
