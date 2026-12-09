#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-reactor-contract
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
[ "${SEEN_LOW_MEMORY:-0}" = 1 ] && [ "${SEEN_JOBS:-0}" = 1 ] &&
    [ "${SEEN_OPT_JOBS:-0}" = 1 ] || {
    echo "FAIL: reactor contract requires serial low-memory settings" >&2
    exit 126
}

WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/reactor-contract.XXXXXX")"
cleanup() {
    local status=$?
    if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$WORK_DIR" in
            "$SEEN_ARTIFACT_ROOT"/reactor-contract.*)
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
                ;;
            *) status=1 ;;
        esac
    else
        echo "Preserved reactor artifacts: $WORK_DIR" >&2
    fi
    exit "$status"
}
trap cleanup EXIT

compile_c_probe() {
    local label=$1
    shift
    local compile_log="$WORK_DIR/$label.compile.log"
    (
        set -x
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread \
            -I "$ROOT_DIR/seen_runtime" "$@" \
            "$ROOT_DIR/tests/compiler_regressions/reactor_abi_contract.c" \
            "$ROOT_DIR/seen_runtime/reactor_abi.c" -o "$WORK_DIR/$label"
    ) >"$compile_log" 2>&1
    if [ "$label" = address ]; then
        bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
            --compile-log "$compile_log" -- "$WORK_DIR/$label"
    else
        timeout --foreground --kill-after=5s 60s "$WORK_DIR/$label"
    fi
}

compile_c_probe native
compile_c_probe undefined -fsanitize=undefined
compile_c_probe address -fsanitize=address

if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -Werror \
        -I "$ROOT_DIR/seen_runtime" -c \
        "$ROOT_DIR/seen_runtime/reactor_abi.c" \
        -o "$WORK_DIR/reactor-abi-windows.o"
fi

# The Seen-level reactor surface (Reactor.withCapacity, wakeup, timers, owned
# handles, poll batching, blocking pools, backend capability). Each program
# returns nonzero on the first failed check.
run_seen_case() {
    local label=$1 source_file=$2
    local output_file="$WORK_DIR/$label" log_file="$WORK_DIR/$label.log"
    [ -f "$source_file" ] && [ ! -L "$source_file" ] || {
        echo "FAIL: missing reactor test: $source_file" >&2
        exit 1
    }
    bash "$ATTESTED_SEEN" "$COMPILER" compile "$source_file" "$output_file" \
        ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --target-cpu=x86-64 --jobs 1 --opt-jobs 1 --frozen \
        >"$log_file" 2>&1 || {
        echo "FAIL: $label did not compile" >&2
        cat "$log_file" >&2
        exit 1
    }
    timeout --foreground --kill-after=5s 60s "$output_file" >>"$log_file" 2>&1 || {
        echo "FAIL: $label exited with a failed check" >&2
        cat "$log_file" >&2
        exit 1
    }
}

run_seen_case reactor-001a "$ROOT_DIR/tests/compiler_regressions/reactor_001_contract.seen"
rg -Fq "PASS: REACTOR-001A_happy" "$WORK_DIR/reactor-001a.log"
for issue in b c d e f; do
    upper="${issue^^}"
    run_seen_case "reactor-001$issue" "$ROOT_DIR/seen_std/tests/reactor/reactor-001$issue.seen"
    rg -Fq "PASS: REACTOR-001${upper}_happy" "$WORK_DIR/reactor-001$issue.log" || {
        echo "FAIL: REACTOR-001$upper did not report its happy path" >&2
        exit 1
    }
done
# Kqueue and IOCP must report reactor.unsupported_platform where epoll exists.
for issue in g h; do
    upper="${issue^^}"
    run_seen_case "reactor-001$issue" "$ROOT_DIR/seen_std/tests/reactor/reactor-001$issue.seen"
    if [ "$(uname -s)" = Linux ]; then
        rg -Fq "PASS: REACTOR-001$upper " "$WORK_DIR/reactor-001$issue.log" || {
            echo "FAIL: REACTOR-001$upper did not check its backend on an epoll host" >&2
            exit 1
        }
    fi
done

echo "PASS: REACTOR-001 C ABI probe and Seen reactor programs 001A-H"
