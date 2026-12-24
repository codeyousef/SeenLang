#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
SEEN_BIN=${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-cuda-after-bounded-array-release
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$SEEN_BIN" -- bash "$0" "$@"
fi
SEEN_BIN="${SEEN_CAPPED_REGRESSION_COMPILER:-$SEEN_BIN}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$SEEN_BIN"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { bash "$ATTESTED_SEEN" "$SEEN_BIN" "$@"; }
TEST_ROOT="${SEEN_ARTIFACT_ROOT:?}/fel-1581"
mkdir -p "$TEST_ROOT"
cp -R "$ROOT_DIR/tests/fixtures/fel-1581" "$TEST_ROOT/cuda-project"
cp -R "$ROOT_DIR/tests/fixtures/fel-1581-hosted" "$TEST_ROOT/hosted-project"
# The copied project lives below the artifact root, where the fixture's
# repository-relative package paths do not resolve. Point them at this checkout
# and drop any workspace cache copied with the fixture.
if [ -d "$TEST_ROOT/cuda-project/.seen" ]; then
    chmod -R u+w "$TEST_ROOT/cuda-project/.seen" 2>/dev/null || true
    rm -rf "$TEST_ROOT/cuda-project/.seen"
fi
sed -i "s|\.\./\.\./\.\./packages/|$ROOT_DIR/packages/|g" \
    "$TEST_ROOT/cuda-project/Seen.toml"

check_ir_case() {
    local mode=$1
    local ir_dir="$TEST_ROOT/ir-$mode"
    shift
    (
        cd "$TEST_ROOT/cuda-project"
        PATH="$SEEN_BOUNDED_TOOLCHAIN_DIR:$ROOT_DIR/tests/fixtures/fel-1581/no-cuda-tools:$PATH" \
        SEEN_ATTESTED_SEEN_PATH="$SEEN_BOUNDED_TOOLCHAIN_DIR:$ROOT_DIR/tests/fixtures/fel-1581/no-cuda-tools:$PATH" \
        run_compiler compile src/main.seen "$TEST_ROOT/ir-only-$mode" "$@" \
            --target-cpu=x86-64 --no-cache --no-fork \
            --emit-module-ir-dir "$ir_dir" --stop-after-ir
    )

    grep -REq 'call void @seen_arr_free\(ptr ' "$ir_dir" || {
        echo "FAIL: Array.free did not use the budget-aware runtime release" >&2
        exit 1
    }
    grep -REq 'define hidden .*@(__seen_module_[0-9a-f]+_)?remove\(' "$ir_dir" || {
        echo "FAIL: env.remove was not hidden from native symbol interposition" >&2
        exit 1
    }

    test ! -e "$TEST_ROOT/ir-only-$mode"
}

check_hosted_executable() {
    local mode=$1
    local output="$TEST_ROOT/hosted-$mode"
    shift
    (
        cd "$TEST_ROOT/hosted-project"
        run_compiler compile src/main.seen "$output" "$@" \
            --target-cpu=x86-64 ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork
    )

    # Non-exported Seen functions must not satisfy same-named native ABI
    # references. libcuda calls libc remove(3); a defined dynamic `remove`
    # would reinterpret char* as SeenString and corrupt the allocator.
    if readelf --dyn-syms --wide "$output" |
        awk '$7 != "UND" && $8 == "remove" { found = 1 } END { exit !found }'; then
        echo "FAIL: non-exported Seen remove function escaped into the dynamic ABI" >&2
        exit 1
    fi
    timeout --kill-after=5s 120s "$output"
}

run_cuda_case() {
    local mode=$1
    local output="$TEST_ROOT/cuda-$mode"
    shift
    (
        cd "$TEST_ROOT/cuda-project"
        run_compiler compile src/main.seen "$output" "$@" \
            --target-cpu=x86-64 ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork
    )
    if readelf --dyn-syms --wide "$output" |
        awk '$7 != "UND" && $8 == "remove" { found = 1 } END { exit !found }'; then
        echo "FAIL: CUDA executable exported Seen env.remove" >&2
        exit 1
    fi
    timeout --kill-after=5s 120s "$output"
}

check_ir_case fast
check_ir_case release --release --lto=thin
check_hosted_executable fast
check_hosted_executable release --release --lto=thin

if [ "${SEEN_FEL_1581_REQUIRE_CUDA:-0}" != 1 ]; then
    echo "PASS: FEL-1581 hosted IR, ELF, and allocator contracts (set SEEN_FEL_1581_REQUIRE_CUDA=1 for hardware execution)"
else
    run_cuda_case fast
    run_cuda_case release --release --lto=thin
    echo "PASS: bounded array accounting and CUDA initialization in fast and release modes"
fi
