#!/usr/bin/env bash
# FEL-3110/FEL-3112: a serial (--no-fork) build of a large graph must not keep
# every module's AST in the compiler process. The runtime never collects ASTs,
# so Pass 1b and Pass 2 run each module in one isolated worker at a time, and
# generic discovery runs in a forked pre-scan so the parent reparses only the
# modules that use generic lowering. The parent's live bytes across generic
# preparation and IR generation must stay flat, generics spread across modules
# must still lower correctly, and the object manifest must be written.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-no-fork-serial-memory
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/no-fork-serial-memory.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/no-fork-serial-memory.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved no-fork serial memory artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() {
    echo "FAIL: FEL-3110 no-fork serial memory: $*" >&2
    exit 1
}

# Check uses a separate convention worker. Parent-only compile traces cannot
# detect temporary allocation amplification while that worker closes aliases
# and emits global footprints for one large function. Keep this source strict:
# each alias is an independent Copy field value, rather than an owner alias.
CHECK_SOURCE="$WORK_DIR/footprint_check.seen"
CHECK_LOG="$WORK_DIR/check.log"
CHECK_RSS="$WORK_DIR/check.max-rss-kib"
{
    echo 'class FootprintRoot { var value: Int }'
    for index in $(seq 0 127); do
        printf 'let footprintRoot%03d = FootprintRoot{value: %d}\n' "$index" "$index"
    done
    for index in $(seq 0 127); do
        printf 'fun observe%03d(value: Int) r: Int { return value }\n' "$index"
    done
    echo 'fun scan(again: Bool) r: Int {'
    echo '    unsafe {'
    echo '        var total = 0'
    for index in $(seq 0 127); do
        printf '        var alias%03d = footprintRoot%03d.value\n' "$index" "$index"
    done
    echo '        while again {'
    for index in $(seq 0 127); do
        # Eight-element cycles require multiple passes: each call precedes
        # the alias rebinding that exposes another possible global root.
        next=$((index / 8 * 8 + (index + 1) % 8))
        printf '            total = total + observe%03d(alias%03d)\n' "$index" "$index"
        printf '            alias%03d = alias%03d\n' "$index" "$next"
    done
    echo '        }'
    echo '        return total'
    echo '    }'
    echo '}'
    echo 'fun main() r: Int { return scan(false) }'
} >"$CHECK_SOURCE"
# A fresh Python recorder starts exactly one child tree. Linux wait4 accounts
# for the maximum RSS of that child and its waited-for descendants, including
# the isolated convention worker; it is not the aggregate simultaneous RSS.
# Keep every process in the inherited hard memory/time scope. The recorder
# preserves a failed command's status, including termination by signal.
CHECK_RECORDER="$WORK_DIR/record-child-peak-rss.py"
cat >"$CHECK_RECORDER" <<'PYTHON'
import os
import signal
import sys

if sys.platform not in ("linux", "darwin"):
    raise SystemExit("unsupported host units for child peak RSS: " + sys.platform)
if len(sys.argv) < 3:
    raise SystemExit("usage: record-child-peak-rss.py OUTPUT COMMAND [ARG ...]")
pid = os.fork()
if pid == 0:
    try:
        os.execvp(sys.argv[2], sys.argv[2:])
    except OSError as error:
        print("peak RSS child exec failed: " + str(error), file=sys.stderr, flush=True)
        os._exit(127)
while True:
    try:
        _, status, usage = os.wait4(pid, 0)
        break
    except InterruptedError:
        continue
peak = usage.ru_maxrss
if sys.platform == "darwin":
    peak = (peak + 1023) // 1024
with open(sys.argv[1], "w", encoding="ascii") as output:
    output.write(str(int(peak)) + "\n")
if os.WIFSIGNALED(status):
    terminated_by = os.WTERMSIG(status)
    if terminated_by not in (signal.SIGKILL, signal.SIGSTOP):
        signal.signal(terminated_by, signal.SIG_DFL)
    os.kill(os.getpid(), terminated_by)
    os._exit(128 + terminated_by)
os._exit(os.WEXITSTATUS(status))
PYTHON
# Use the inherited aggregate cap. Record actual peak RSS for calibration;
# do not substitute an unmeasured per-process threshold for containment.
if ! python3 "$CHECK_RECORDER" "$CHECK_RSS" \
    bash "$ATTESTED_SEEN" \
    "$COMPILER" check "$CHECK_SOURCE" >"$CHECK_LOG" 2>&1; then
    tail -n 80 "$CHECK_LOG" >&2
    fail "strict single-function footprint check failed"
fi
check_rss=$(cat "$CHECK_RSS")
case "$check_rss" in
    ''|*[!0-9]*) fail "check peak RSS is missing or invalid: $check_rss" ;;
esac
[ "$check_rss" -gt 0 ] || fail "check peak RSS must be positive"
echo "Check footprint peak RSS: $check_rss KiB (inherited aggregate cap)"

MODULES=64
PROJECT="$WORK_DIR/project"
mkdir -p "$PROJECT/src/parts" "$PROJECT/tests"
{
    echo 'manifest-version = 1'
    echo
    echo '[project]'
    echo 'name = "serial_fixture"'
    echo 'version = "0.1.0"'
    echo 'language = "en"'
    echo 'modules = ['
    for index in $(seq 0 $((MODULES - 1))); do
        printf '    "src/parts/part_%02d.seen",\n' "$index"
    done
    echo '    "src/generic_box.seen",'
    echo '    "src/generic_user.seen",'
    echo ']'
    echo
    echo '[build]'
    echo 'targets = ["native"]'
    echo
    echo '[dependencies]'
} >"$PROJECT/Seen.toml"

# Enough body per module that a retained AST is visible in the live bytes.
for index in $(seq 0 $((MODULES - 1))); do
    {
        for fn in $(seq 0 39); do
            printf 'fun part%02dStep%02d(value: Int) r: Int {\n' "$index" "$fn"
            echo '    var total = value'
            echo '    var step = 0'
            echo '    while step < 8 {'
            echo '        if total % 3 == 0 { total = total + step * 2 }'
            echo '        else if total % 3 == 1 { total = total - step }'
            echo '        else { total = total + 1 }'
            echo '        step = step + 1'
            echo '    }'
            echo '    return total'
            echo '}'
            echo
        done
        printf 'pub fun part%02d() r: Int {\n' "$index"
        printf '    return part%02dStep00(%d) %% 7\n' "$index" "$index"
        echo '}'
    } >"$PROJECT/src/parts/part_$(printf '%02d' "$index").seen"
done

# Generic class and function defined in one module and specialized from
# another: the pre-scan must keep both modules for the parent's discovery.
cat >"$PROJECT/src/generic_box.seen" <<'SEEN'
class GenericBox<T> {
    var value: T
    fun read() r: T { return this.value }
}

pub fun pickSecond<T>(first: T, second: T) r: T {
    return second
}
SEEN
cat >"$PROJECT/src/generic_user.seen" <<'SEEN'
import serial_fixture.generic_box.{GenericBox, pickSecond}

class Pair { var left: Int }

pub fun genericTotal() r: Int {
    let box = GenericBox<Int>{value: 40}
    let pair = GenericBox<Pair>{value: Pair{left: 2}}
    let total = box.read() + pair.read().left
    return pickSecond<Int>(0, total)
}
SEEN

{
    echo 'import serial_fixture.generic_user.{genericTotal}'
    for index in $(seq 0 $((MODULES - 1))); do
        printf 'import serial_fixture.parts.part_%02d.{part%02d}\n' \
            "$index" "$index"
    done
    echo
    echo 'fun main() r: Int {'
    echo '    var total = 0'
    for index in $(seq 0 $((MODULES - 1))); do
        printf '    total = total + part%02d()\n' "$index"
    done
    echo '    if total < 0 { return 1 }'
    echo '    if genericTotal() != 42 { return 3 }'
    echo '    return 0'
    echo '}'
} >"$PROJECT/tests/main.seen"

"$COMPILER" pkg fetch "$PROJECT" >/dev/null || fail "project lock generation failed"

TRACE="$WORK_DIR/trace.jsonl"
LOG="$WORK_DIR/compile.log"
MANIFEST="$WORK_DIR/objects.tsv"
(
    cd "$PROJECT"
    SEEN_TRACE_BUILD="$TRACE" bash "$ATTESTED_SEEN" "$COMPILER" compile \
        tests/main.seen "$WORK_DIR/out" --fast --no-cache --no-fork \
        --frozen --object-manifest "$MANIFEST" \
        >"$LOG" 2>&1
) || { tail -n 80 "$LOG" >&2; fail "serial compile failed"; }

grep -Fq 'Large project worker pool: IR 1 jobs' "$LOG" ||
    fail "--no-fork large graph did not use one isolated IR worker"
[ -s "$MANIFEST" ] || fail "object manifest was not written"
manifest_parts=$(grep -c '/src/parts/part_' "$MANIFEST" || true)
[ "$manifest_parts" -eq "$MODULES" ] ||
    fail "object manifest lists $manifest_parts of $MODULES project modules"

# Object-manifest mode leaves linking to the caller, so link a second serial
# build to prove generics spread across modules still lower correctly.
(
    cd "$PROJECT"
    bash "$ATTESTED_SEEN" "$COMPILER" compile tests/main.seen \
        "$WORK_DIR/program" --fast --no-cache --no-fork --frozen \
        >"$WORK_DIR/link.log" 2>&1
) || { tail -n 40 "$WORK_DIR/link.log" >&2; fail "linked serial compile failed"; }
program_status=0
"$WORK_DIR/program" || program_status=$?
[ "$program_status" -eq 0 ] ||
    fail "serial program exited $program_status (3 means generic lowering is wrong)"

discovery=$(grep -F '"phase":"generic aggregate discovery"' "$TRACE" | tail -n 1)
case "$discovery" in
    *mode=worker*) ;;
    *) fail "generic discovery did not use the forked pre-scan: $discovery" ;;
esac
reparsed=$(printf '%s\n' "$discovery" | sed -n 's/.*reparsed=\([0-9][0-9]*\).*/\1/p')
[ -n "$reparsed" ] && [ "$reparsed" -lt 16 ] ||
    fail "generic discovery reparsed ${reparsed:-?} modules; expected only generic users"

phase_used() {
    sed -n "s/.*\"phase\":\"$1\".*mem_used=\([0-9][0-9]*\).*/\1/p" "$TRACE" |
        tail -n 1
}
checked=$(phase_used 'lexical semantic check')
discovered=$(phase_used 'generic aggregate discovery')
before=$(phase_used 'generic aggregate preparation')
after=$(phase_used 'ir generation and object cache')
[ -n "$checked" ] && [ -n "$discovered" ] && [ -n "$before" ] &&
    [ -n "$after" ] || fail "build trace lacks phase memory"
generic_growth=$((discovered - checked))
# Reparsing every full body in the parent retained about 210 MiB here; the
# pre-scan leaves under 1 MiB. Declaration registration after discovery is
# needed by code generation and is not covered by this limit.
generic_limit=$((16 * 1024 * 1024))
[ "$generic_growth" -le "$generic_limit" ] ||
    fail "parent grew $generic_growth bytes in generic discovery (limit $generic_limit)"
growth=$((after - before))
# In-process generation retained every module AST: about 1.4 GiB of parent
# growth for this fixture. One worker per module leaves about 20 MiB.
limit=$((64 * 1024 * 1024))
[ "$growth" -le "$limit" ] ||
    fail "parent grew $growth bytes across IR generation (limit $limit)"

# FEL-3112: every phase that materialized a closed generic function demand
# reparsed the whole defining module, once per demand, and a parsed module is
# never freed. Function templates are copied like class templates now, so the
# parses before IR generation must not grow with the number of demands. Each
# Demand class is an owned, ABI-sensitive argument, so every call is its own
# demand; the bulky defining module makes a retained reparse costly.
demand_parses() {
    local count=$1
    local dir="$WORK_DIR/demands-$count"
    mkdir -p "$dir/src" "$dir/tests"
    {
        echo 'manifest-version = 1'
        echo
        echo '[project]'
        echo 'name = "demand_fixture"'
        echo 'version = "0.1.0"'
        echo 'language = "en"'
        echo 'modules = ['
        echo '    "src/generic_fns.seen",'
        echo ']'
        echo
        echo '[build]'
        echo 'targets = ["native"]'
        echo
        echo '[dependencies]'
    } >"$dir/Seen.toml"
    {
        echo 'pub fun pickFirst<T>(first: T, second: T) r: T { return first }'
        for fn in $(seq 0 31); do
            printf 'pub fun filler%02d(value: Int) r: Int {\n' "$fn"
            echo '    var total = value'
            echo '    var step = 0'
            echo '    while step < 8 {'
            echo '        if total % 3 == 0 { total = total + step * 2 }'
            echo '        else { total = total + 1 }'
            echo '        step = step + 1'
            echo '    }'
            echo '    return total'
            echo '}'
        done
    } >"$dir/src/generic_fns.seen"
    {
        echo 'import demand_fixture.generic_fns.{pickFirst}'
        for index in $(seq 0 $((count - 1))); do
            printf 'class Demand%02d { var value: Int }\n' "$index"
        done
        echo 'fun main() r: Int {'
        echo '    var total = 0'
        for index in $(seq 0 $((count - 1))); do
            printf '    total = total + pickFirst<Demand%02d>(Demand%02d{value: %d}, Demand%02d{value: 0}).value\n' \
                "$index" "$index" "$((index + 1))" "$index"
        done
        printf '    if total != %d { return 1 }\n' "$((count * (count + 1) / 2))"
        echo '    return 0'
        echo '}'
    } >"$dir/tests/main.seen"
    "$COMPILER" pkg fetch "$dir" >/dev/null || fail "demand fixture lock generation failed"
    (
        cd "$dir"
        SEEN_TRACE_BUILD="$dir/trace.jsonl" bash "$ATTESTED_SEEN" "$COMPILER" compile \
            tests/main.seen "$dir/program" --fast --no-cache --frozen \
            >"$dir/compile.log" 2>&1
    ) || { tail -n 40 "$dir/compile.log" >&2; fail "demand fixture ($count) compile failed"; }
    "$dir/program" || fail "demand fixture ($count) lowered pickFirst wrongly"
    sed -n 's/.*"phase":"generic aggregate preparation".*parses=\([0-9][0-9]*\).*/\1/p' \
        "$dir/trace.jsonl" | tail -n 1
}
few_parses=$(demand_parses 2)
many_parses=$(demand_parses 18)
[ -n "$few_parses" ] && [ -n "$many_parses" ] ||
    fail "build trace lacks the generic preparation parse count"
# Before templates, each extra demand cost about four whole-module parses
# (64 here); now 16 extra demands must cost fewer than one parse each.
[ $((many_parses - few_parses)) -lt 16 ] ||
    fail "16 more generic function demands cost $((many_parses - few_parses)) more module parses ($few_parses -> $many_parses)"

echo "PASS: FEL-3110/FEL-3112 no-fork serial build keeps parent memory flat (generic $generic_growth, IR $growth bytes over $MODULES modules; demand parses $few_parses -> $many_parses)"
