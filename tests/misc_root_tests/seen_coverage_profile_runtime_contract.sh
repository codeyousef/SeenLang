#!/usr/bin/env bash
# FEL-3133: --coverage binaries must exit cleanly, write a profile the host
# LLVM tools read, and report the counts the program actually executed. Seen
# emits its own __llvm_prf_data records, so their layout must match the raw
# profile version of the linked profile runtime (LLVM 23 changed it).
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-coverage-profile-runtime
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
FIXTURE="$ROOT_DIR/tests/fixtures/fel-3133/coverage_profile_runtime.seen"
FIXTURE_REL="tests/fixtures/fel-3133/coverage_profile_runtime.seen"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/coverage-profile-runtime.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/coverage-profile-runtime.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] && rm -rf -- "$WORK_DIR"
            else
                echo "Preserved coverage artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

fail() { echo "FAIL: coverage profile runtime: $*" >&2; exit 1; }

OPT_TOOL=opt
if [ -n "${SEEN_LLVM_BIN:-}" ] && [ -x "$SEEN_LLVM_BIN/opt" ]; then
    OPT_TOOL="$SEEN_LLVM_BIN/opt"
fi

# The record type LLVM's own instrprof lowering produces for this toolchain.
cat >"$WORK_DIR/probe.ll" <<'EOF'
@__profn_probe = private constant [5 x i8] c"probe"
define void @probe() {
  call void @llvm.instrprof.increment(ptr @__profn_probe, i64 1, i32 1, i32 0)
  ret void
}
declare void @llvm.instrprof.increment(ptr, i64, i32, i32)
EOF
"$OPT_TOOL" -S -passes=instrprof "$WORK_DIR/probe.ll" -o "$WORK_DIR/probe-lowered.ll"
llvm_record=$(sed -n 's/^@__profd_probe = private global \({[^}]*}\) .*/\1/p' \
    "$WORK_DIR/probe-lowered.ll")
[ -n "$llvm_record" ] || fail "could not read the LLVM profile data record type"

source "$ROOT_DIR/scripts/source_coverage_fixture_support.sh"

check_profile() {
    local name=$1 output=$2 profile=$3
    seen_source_coverage_tool llvm-profdata merge -sparse --num-threads=1 \
        "$profile" -o "$WORK_DIR/$name.profdata" ||
        fail "$name: llvm-profdata rejected the raw profile"
    seen_source_coverage_tool llvm-cov export --num-threads=1 "$output" \
        -instr-profile "$WORK_DIR/$name.profdata" >"$WORK_DIR/$name.json" ||
        fail "$name: llvm-cov export failed"
    python3 - "$WORK_DIR/$name.json" "$FIXTURE_REL" <<'EOF' || fail "$name: counts"
import json, sys
report = json.load(open(sys.argv[1]))
source = sys.argv[2]
functions = [f for unit in report["data"] for f in unit["functions"]]
def count(suffix):
    # Seen records are named "<function>:<index within the module>".
    matches = [f for f in functions if f["name"].rsplit(":", 1)[0] == suffix and
               any(name.endswith(source) for name in f["filenames"])]
    if len(matches) != 1:
        raise SystemExit(f"expected one {suffix} record, got {len(matches)}")
    return matches[0]["count"]
expected = {"main": 1, "coverageStep": 7, "coverageNeverCalled": 0}
for suffix, want in expected.items():
    got = count(suffix)
    if got != want:
        raise SystemExit(f"{suffix} executed {got} times, expected {want}")
files = [f for unit in report["data"] for f in unit["files"]
         if f["filename"].endswith(source)]
if len(files) != 1:
    raise SystemExit("fixture source is missing from the coverage report")
lines = files[0]["summary"]["lines"]
if not 0 < lines["covered"] < lines["count"]:
    raise SystemExit(f"implausible line coverage {lines}")
EOF
}

run_case() {
    local name=$1
    shift
    local output="$WORK_DIR/$name"
    local profile="$WORK_DIR/$name.profraw"
    bash "$ATTESTED_SEEN" "$COMPILER" compile "$FIXTURE" "$output" \
        --no-cache --frozen --target-cpu=x86-64 --jobs 1 --opt-jobs 1 \
        --emit-module-ir-dir "$WORK_DIR/$name-ir" "$@" \
        >"$WORK_DIR/$name.log" 2>&1 || {
        cat "$WORK_DIR/$name.log" >&2
        fail "$name: compile failed"
    }
    local seen_record
    seen_record=$(find "$WORK_DIR/$name-ir" -maxdepth 1 -type f -name '*.ll' \
        -exec sed -n 's/^@__seen_cov_data_[0-9]* = private global \({[^}]*}\) .*/\1/p' {} + |
        sort -u)
    [ -n "$seen_record" ] || fail "$name: no Seen coverage data records emitted"
    [ "$seen_record" = "$llvm_record" ] ||
        fail "$name: Seen record '$seen_record' does not match LLVM '$llvm_record'"
    LLVM_PROFILE_FILE="$profile" \
        timeout --foreground --kill-after=5s 60s "$output" \
        >"$WORK_DIR/$name.run" 2>&1 || {
        local status=$?
        cat "$WORK_DIR/$name.run" >&2
        fail "$name: instrumented binary exited with status $status"
    }
    grep -Fqx "coverage fixture total 43" "$WORK_DIR/$name.run" ||
        fail "$name: wrong program output"
    [ -s "$profile" ] || fail "$name: no raw profile written"
    check_profile "$name" "$output" "$profile"
}

run_case fast --fast --coverage
run_case release --release --lto=thin --coverage
run_case ubsan --fast --debug --coverage --sanitize undefined

echo "PASS: FEL-3133 coverage profile runtime contract"
