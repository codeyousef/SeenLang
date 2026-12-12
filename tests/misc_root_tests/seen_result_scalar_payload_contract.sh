#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-result-scalar-payload
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURE_DIR="$ROOT_DIR/tests/fixtures/fel-1550"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/result-scalars.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/result-scalars.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved Result scalar artifacts: $WORK_DIR" >&2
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

for fixture in same_module cross_module; do
    for profile in fast release; do
        source_file="$FIXTURE_DIR/$fixture.seen"
        output="$WORK_DIR/$fixture-$profile"
        ir_dir="$WORK_DIR/ir-$fixture-$profile"
        log="$WORK_DIR/$fixture-$profile.log"
        flags=(--no-cache --frozen --target-cpu=x86-64 --jobs 1 --opt-jobs 1
            --emit-module-ir-dir "$ir_dir")
        if [ "$profile" = release ]; then
            flags+=(--release --lto=thin)
        else
            flags+=(--fast)
        fi
        run_compiler check "$source_file" >"$log" 2>&1
        run_compiler compile "$source_file" "$output" "${flags[@]}" \
            >>"$log" 2>&1
        timeout --foreground --kill-after=5s 60s "$output" \
            >>"$log" 2>&1
    done
done

PROVIDER_IR="$(grep -El 'define .*@makeInt32\(' \
    "$WORK_DIR"/ir-cross_module-release/*.ll | head -1)"
CONSUMER_IR="$(grep -El 'define .*@main\(' \
    "$WORK_DIR"/ir-cross_module-release/*.ll | head -1)"
[ -n "$PROVIDER_IR" ] && [ -n "$CONSUMER_IR" ]

# FEL-1550: each provider passes its scalar at the exact LLVM width to the
# Ok constructor, and the consumer's unwrap returns that width: no erased-word
# conversions. Callee spellings are not pinned.
python3 - "$PROVIDER_IR" "$CONSUMER_IR" <<'PYIR'
from pathlib import Path
import re
import sys

provider = Path(sys.argv[1]).read_text()
consumer = Path(sys.argv[2]).read_text()

def body_of(ir, name):
    found = re.findall(r'^define[^\n]*@' + re.escape(name) + r'\([^\n]*\{\n(.*?)^}',
                       ir, re.M | re.S)
    assert len(found) == 1, "missing or duplicate definition: " + name
    return found[0]

widths = {"Float": "double", "Float32": "float", "Int32": "i32", "UInt32": "i32",
          "Int16": "i16", "UInt16": "i16", "Int8": "i8", "UInt8": "i8", "Bool": "i1"}
for seen_type, llvm in widths.items():
    body = body_of(provider, "make" + seen_type)
    assert re.search(r'call i64 @[^ (]+\(' + llvm + r' %', body), \
        "make" + seen_type + " must pass its payload as " + llvm
main = body_of(consumer, "main")
# An unwrap of a temporary or of a local at its last use is lowered to its
# consuming form intoOk (the payload moves out of the Result); either form
# must return the exact payload width.
for seen_type, llvm in widths.items():
    assert re.search(r'call ' + llvm + r' @[^ (]*(unwrap|intoOk)"?\(', main), \
        "unwrap of Result<" + seen_type + "> must return " + llvm
for ir in (provider, consumer):
    assert not re.search(r'call i64 @Ok\(', ir), "erased Ok constructor call"
    assert not re.search(r'call [^@\n]*@Result_(unwrap|unwrapErr|intoOk|intoErr|isErr|isOkay)\(', ir), \
        "erased Result method call"
    assert not re.search(r'bitcast i64 .* to float', ir), "width-invalid Float32 bitcast"
print("PASS: concrete Result scalar payload widths")
PYIR

echo "PASS: FEL-1550 Result scalar payload ABI contract"
