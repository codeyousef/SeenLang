#!/usr/bin/env bash
# Focused Stage-1 acceptance against one explicitly selected fresh compiler.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd -P)"
# Re-entry always goes through bash so a non-executable local copy of this
# script (for example a keep-going variant) re-enters itself, not the original.
SELF_SCRIPT="$SCRIPT_DIR/${BASH_SOURCE[0]##*/}"
PARALLEL_SCHEDULER="$SCRIPT_DIR/parallel_acceptance_scheduler.sh"
ARTIFACT_WRAPPER="$SCRIPT_DIR/run_with_project_artifacts.sh"
ARTIFACT_ROOT_SCRIPT="$SCRIPT_DIR/artifact_root.sh"
HARD_SCOPE_WRAPPER="$SCRIPT_DIR/run_in_hard_memory_scope.sh"
BUILDER_CAPABILITY="$SCRIPT_DIR/rebuild_builder_capability.sh"
BUILDER_APPLICABILITY="$SCRIPT_DIR/rebuild_builder_applicability.sh"
SERIALIZER_VERIFY="$SCRIPT_DIR/verify_fork_serializer.sh"
BOUNDED_TOOLCHAIN_PREPARE="$SCRIPT_DIR/prepare_bounded_toolchain.sh"
TIER=""
COMPILER=""
GROUP=all
FIXTURE_LOG_TAIL_BYTES=32768

[ -f "$ARTIFACT_ROOT_SCRIPT" ] || {
    echo "ERROR: missing artifact-root helper: $ARTIFACT_ROOT_SCRIPT" >&2
    exit 1
}
# shellcheck source=scripts/artifact_root.sh
source "$ARTIFACT_ROOT_SCRIPT"

usage() {
    cat <<EOF
Usage: $0 --tier quick|verify --compiler <fresh-compiler> [--group all|core|io-simd|gpu-emitter|gpu-runtime|async|regressions] [--parallel N|auto]

Runs the selected Stage-1 acceptance surface against exactly the compiler
path supplied by the caller. All generated files stay below the repository's
ignored .seen/agent-tools tree.

Groups: core is split into the shards core-1, core-2 and core-3, which may
also be selected individually; --group core runs all three.

Parallel mode (--group all only; serial by default):
  --parallel N|auto   Also SEEN_ACCEPTANCE_PARALLEL. Runs independent groups
                      concurrently inside the SAME verified aggregate cgroup;
                      its memory.max stays the total for all groups combined.
                      N is reduced to floor((memory.max - margin) / budget)
                      and to floor(pids.max / 24); below 2 the run is serial.
  SEEN_ACCEPTANCE_GROUP_BUDGET_KB      memory reserved per group at admission
                                       (default 5242880 = 5 GiB). A group may
                                       grow past it; near memory.max the
                                       youngest group is requeued to run alone.
  SEEN_ACCEPTANCE_ADMISSION_MARGIN_KB  headroom kept below memory.max when a
                                       group is admitted (default 1048576).
  Each group runs in its own private artifact namespace and writes its own
  log below .seen/agent-tools/stage1-acceptance-logs/<run>/. Steps that open
  a GPU device or driver hold .seen/agent-tools/stage1-acceptance-locks/gpu.lock,
  so at most one runs at a time. Entries that
  certify the serial 24-task envelope are deferred, and the run exits 3
  (INCOMPLETE), whenever the scope's pids.max exceeds 24.

Object cache: every acceptance compile shares SEEN_OBJECT_CACHE_DIR, taken
from SEEN_ACCEPTANCE_OBJECT_CACHE_DIR (default
.seen/agent-tools/acceptance-object-cache). Entries older than 14 days are
pruned when a run starts.
EOF
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --tier)
            [ "$#" -ge 2 ] || {
                echo "ERROR: --tier requires quick or verify" >&2
                exit 2
            }
            TIER=$2
            shift 2
            ;;
        --tier=*)
            TIER=${1#--tier=}
            shift
            ;;
        --compiler)
            [ "$#" -ge 2 ] || {
                echo "ERROR: --compiler requires an executable path" >&2
                exit 2
            }
            COMPILER=$2
            shift 2
            ;;
        --compiler=*)
            COMPILER=${1#--compiler=}
            shift
            ;;
        --group)
            [ "$#" -ge 2 ] || {
                echo "ERROR: --group requires an acceptance group" >&2
                exit 2
            }
            GROUP=$2
            shift 2
            ;;
        --group=*)
            GROUP=${1#--group=}
            shift
            ;;
        --parallel)
            [ "$#" -ge 2 ] || {
                echo "ERROR: --parallel requires a positive count or auto" >&2
                exit 2
            }
            SEEN_ACCEPTANCE_PARALLEL=$2
            export SEEN_ACCEPTANCE_PARALLEL
            shift 2
            ;;
        --parallel=*)
            SEEN_ACCEPTANCE_PARALLEL=${1#--parallel=}
            export SEEN_ACCEPTANCE_PARALLEL
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: unknown Stage-1 acceptance option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

case "$TIER" in
    quick|verify) ;;
    *)
        echo "ERROR: --tier must be quick or verify" >&2
        exit 2
        ;;
esac

case "$GROUP" in
    all|core|core-1|core-2|core-3|io-simd|gpu-emitter|gpu-runtime|async|regressions) ;;
    *) echo "ERROR: unknown acceptance group: $GROUP" >&2; exit 2 ;;
esac
case "${SEEN_ACCEPTANCE_PARALLEL:-1}" in
    auto) ;;
    ''|*[!0-9]*|0)
        echo "ERROR: --parallel / SEEN_ACCEPTANCE_PARALLEL must be a positive count or auto" >&2
        exit 2
        ;;
esac
# True when the selected group is "all" or any of the given names.
acceptance_group_enabled() {
    local candidate
    [ "$GROUP" = all ] && return 0
    for candidate in "$@"; do
        [ "$GROUP" = "$candidate" ] && return 0
    done
    return 1
}

[ -n "$COMPILER" ] || {
    echo "ERROR: --compiler is required; PATH compilers are never accepted" >&2
    exit 2
}
case "$COMPILER" in
    /*) ;;
    *) COMPILER="$PWD/$COMPILER" ;;
esac
[ -x "$COMPILER" ] || {
    echo "ERROR: fresh compiler is not executable: $COMPILER" >&2
    exit 1
}
COMPILER="$(cd "$(dirname "$COMPILER")" && pwd -P)/$(basename "$COMPILER")"
REAL_COMPILER="$COMPILER"

is_positive_integer() {
    case "$1" in
        ''|*[!0-9]*) return 1 ;;
        *) [ "$1" -gt 0 ] 2>/dev/null ;;
    esac
}

prepare_stage1_go_cache() {
    local variable_name=$1
    local candidate=$2
    local cache_base="${SEEN_ARTIFACT_ROOT:-}"
    local relative_path
    local canonical_base
    local canonical_candidate

    case "$candidate" in
        "$cache_base"/*) relative_path=${candidate#"$REPO_ROOT"/} ;;
        *)
            echo "ERROR: $variable_name must stay below the validated project artifact root" >&2
            return 1
            ;;
    esac
    seen_artifact_assert_safe_relative_path "$relative_path" || return 1
    seen_artifact_assert_no_symlink_components "$REPO_ROOT" "$relative_path" || return 1
    mkdir -p -- "$candidate" || {
        echo "ERROR: could not create $variable_name directory: $candidate" >&2
        return 1
    }
    seen_artifact_assert_no_symlink_components "$REPO_ROOT" "$relative_path" || return 1
    canonical_base=$(seen_artifact_canonical_dir "$cache_base") || {
        echo "ERROR: could not resolve Stage-1 cache base: $cache_base" >&2
        return 1
    }
    canonical_candidate=$(seen_artifact_canonical_dir "$candidate") || {
        echo "ERROR: could not resolve $variable_name directory: $candidate" >&2
        return 1
    }
    case "$canonical_candidate" in
        "$canonical_base"/*) ;;
        *)
            echo "ERROR: resolved $variable_name escaped the project artifact root" >&2
            return 1
            ;;
    esac
    printf '%s\n' "$canonical_candidate"
}

if ! is_positive_integer "${SEEN_MAIN_VMEM_KB:-}"; then
    echo "ERROR: SEEN_MAIN_VMEM_KB must be an explicit positive cap" >&2
    exit 2
fi
if ! is_positive_integer "${SEEN_OPT_VMEM_KB:-}"; then
    echo "ERROR: SEEN_OPT_VMEM_KB must be an explicit positive cap" >&2
    exit 2
fi
if ! is_positive_integer "${SEEN_MEMORY_LIMIT_BYTES:-}"; then
    echo "ERROR: SEEN_MEMORY_LIMIT_BYTES must be an explicit positive cap" >&2
    exit 2
fi

# Standalone acceptance enters the same project-local namespace used by rebuilds.
# A rebuild that already validated its private /tmp sets the same marker.
if [ "${SEEN_PROJECT_ARTIFACT_WRAPPER:-0}" != "1" ] ||
    [ "${SEEN_PROJECT_ARTIFACT_NAMESPACE_ACTIVE:-0}" != "1" ]; then
    [ -x "$ARTIFACT_WRAPPER" ] || {
        echo "ERROR: missing project artifact wrapper: $ARTIFACT_WRAPPER" >&2
        exit 1
    }
    exec "$ARTIFACT_WRAPPER" "stage1-acceptance-$TIER" --keep-on-failure -- \
        env \
            SEEN_LOW_MEMORY=1 \
            SEEN_MAIN_VMEM_KB="$SEEN_MAIN_VMEM_KB" \
            SEEN_OPT_VMEM_KB="$SEEN_OPT_VMEM_KB" \
            SEEN_MEMORY_LIMIT_BYTES="$SEEN_MEMORY_LIMIT_BYTES" \
            bash "$SELF_SCRIPT" --tier "$TIER" --compiler "$COMPILER" --group "$GROUP"
fi

seen_artifact_root_init "$REPO_ROOT" || {
    echo "ERROR: Stage-1 acceptance artifact root validation failed" >&2
    exit 1
}
[ -d "$SEEN_ARTIFACT_ROOT" ] && [ ! -L "$SEEN_ARTIFACT_ROOT" ] || {
    echo "ERROR: unsafe Stage-1 acceptance artifact root: $SEEN_ARTIFACT_ROOT" >&2
    exit 1
}
if [ "$(uname -s)" = "Linux" ]; then
    namespace_tmp_identity="$(stat -c '%d:%i' /tmp 2>/dev/null || true)"
    artifact_root_identity="$(stat -c '%d:%i' "$SEEN_ARTIFACT_ROOT" \
        2>/dev/null || true)"
    if [ -z "$namespace_tmp_identity" ] ||
        [ "$namespace_tmp_identity" != "$artifact_root_identity" ]; then

        echo "ERROR: Stage-1 acceptance artifact namespace validation failed" >&2
        exit 1
    fi
fi

if [ "${SEEN_HARD_MEMORY_SCOPE_ACTIVE:-0}" != "1" ] &&
    [ "${SEEN_MEMORY_GUARD_IN_SCOPE:-0}" != "1" ]; then
    [ -x "$HARD_SCOPE_WRAPPER" ] || {
        echo "ERROR: missing hard-memory-scope wrapper: $HARD_SCOPE_WRAPPER" >&2
        exit 1
    }
    exec "$HARD_SCOPE_WRAPPER" --label "Stage-1 acceptance $TIER" -- \
        bash "$SELF_SCRIPT" --tier "$TIER" --compiler "$COMPILER" --group "$GROUP"
fi
SEEN_HARD_MEMORY_SCOPE_ACTIVE=1
export SEEN_HARD_MEMORY_SCOPE_ACTIVE
"$HARD_SCOPE_WRAPPER" --label "Stage-1 acceptance $TIER read-back" \
    --verify-only --

if ! ulimit -S -v "$SEEN_MAIN_VMEM_KB" 2>/dev/null; then
    echo "RESOURCE STOP: could not apply Stage-1 acceptance main cap" >&2
    exit 126
fi
active_main_vmem=$(ulimit -S -v 2>/dev/null || true)
if ! is_positive_integer "$active_main_vmem" ||
    [ "$active_main_vmem" -gt "$SEEN_MAIN_VMEM_KB" ]; then

    echo "RESOURCE STOP: Stage-1 acceptance main cap read-back failed" >&2
    exit 126
fi
export SEEN_LOW_MEMORY=1
export SEEN_DATA_PATH="$REPO_ROOT/languages"
export SEEN_BIN="$COMPILER"
export COMPILER

FORK_SERIALIZER_SO=${SEEN_FORK_SERIALIZER_SO:-}
FORK_SERIALIZER_ATTESTATION=${SEEN_FORK_SERIALIZER_ATTESTATION:-}
# A parallel acceptance group runs in its own artifact namespace inside the
# same scope. Re-bind the scope's serializer evidence there by exact byte copy;
# the verifier below re-hashes the copy against its scope-bound record.
if [ "${SEEN_ACCEPTANCE_PARALLEL_CHILD:-0}" = "1" ]; then
    case "$FORK_SERIALIZER_SO:$FORK_SERIALIZER_ATTESTATION" in
        "$SEEN_ARTIFACT_ROOT"/*:"$SEEN_ARTIFACT_ROOT"/*) ;;
        *)
            serializer_copy_dir="$SEEN_ARTIFACT_ROOT/acceptance-serializer"
            serializer_copy="$serializer_copy_dir/${FORK_SERIALIZER_SO##*/}"
            attestation_copy="$serializer_copy_dir/${FORK_SERIALIZER_ATTESTATION##*/}"
            if [ -z "$FORK_SERIALIZER_SO" ] || [ -z "$FORK_SERIALIZER_ATTESTATION" ] ||
                [ ! -f "$FORK_SERIALIZER_SO" ] || [ -L "$FORK_SERIALIZER_SO" ] ||
                [ ! -f "$FORK_SERIALIZER_ATTESTATION" ] ||
                [ -L "$FORK_SERIALIZER_ATTESTATION" ] ||
                [ "$serializer_copy" = "$attestation_copy" ] ||
                ! mkdir -m 700 -p -- "$serializer_copy_dir" ||
                ! cp -- "$FORK_SERIALIZER_SO" "$serializer_copy" ||
                ! cp -- "$FORK_SERIALIZER_ATTESTATION" "$attestation_copy" ||
                ! cmp -s -- "$FORK_SERIALIZER_SO" "$serializer_copy" ||
                ! cmp -s -- "$FORK_SERIALIZER_ATTESTATION" "$attestation_copy"; then

                echo "ERROR: could not re-bind serializer evidence into the group artifact namespace" >&2
                exit 126
            fi
            FORK_SERIALIZER_SO=$serializer_copy
            FORK_SERIALIZER_ATTESTATION=$attestation_copy
            SEEN_FORK_SERIALIZER_SO=$serializer_copy
            SEEN_FORK_SERIALIZER_ATTESTATION=$attestation_copy
            export SEEN_FORK_SERIALIZER_SO SEEN_FORK_SERIALIZER_ATTESTATION
            ;;
    esac
fi
if ! bash "$SERIALIZER_VERIFY" "$FORK_SERIALIZER_SO" \
    "$FORK_SERIALIZER_ATTESTATION" "$SEEN_ARTIFACT_ROOT" \
    "${SEEN_MEMORY_GUARD_SCOPE_UNIT:-}" >/dev/null; then

    echo "ERROR: Stage-1 acceptance requires the scope-attested fork serializer produced by safe_rebuild" >&2
    exit 126
fi
# The parallel parent already admitted this exact compiler (builder
# applicability, schema probe and version). A group child accepts that
# receipt only when the compiler path and SHA-256 still match.
ACCEPTANCE_PARENT_RECEIPT_OK=0
receipt_capability=""
receipt_version=""
if [ "${SEEN_ACCEPTANCE_PARALLEL_CHILD:-0}" = "1" ] &&
    [ -n "${SEEN_ACCEPTANCE_PARENT_RECEIPT:-}" ]; then

    receipt_file=$SEEN_ACCEPTANCE_PARENT_RECEIPT
    if [ ! -f "$receipt_file" ] || [ -L "$receipt_file" ]; then
        echo "ERROR: parallel acceptance receipt is missing or unsafe: $receipt_file" >&2
        exit 126
    fi
    receipt_field() {
        awk -F= -v key="$1" '$1 == key { sub(/^[^=]*=/, ""); print; exit }' \
            "$receipt_file"
    }
    receipt_compiler=$(receipt_field compiler)
    receipt_sha256=$(receipt_field compiler_sha256)
    receipt_capability=$(receipt_field capability)
    receipt_version=$(receipt_field version_line)
    actual_sha256=$(sha256sum -- "$REAL_COMPILER" 2>/dev/null) || actual_sha256=""
    actual_sha256=${actual_sha256%% *}
    case "$receipt_capability" in
        advertised-jobs|advertised-no-fork|serializer-required) ;;
        *) receipt_capability="" ;;
    esac
    if [ "$receipt_compiler" != "$REAL_COMPILER" ] ||
        [ -z "$actual_sha256" ] || [ "$receipt_sha256" != "$actual_sha256" ] ||
        [ -z "$receipt_capability" ] || [ -z "$receipt_version" ]; then

        echo "ERROR: parallel acceptance receipt does not match the compiler: $REAL_COMPILER" >&2
        exit 126
    fi
    ACCEPTANCE_PARENT_RECEIPT_OK=1
fi
if [ "$ACCEPTANCE_PARENT_RECEIPT_OK" != "1" ] &&
    ! SEEN_MEMORY_GUARD_IN_SCOPE=1 bash "$BUILDER_APPLICABILITY" \
    "$REAL_COMPILER" "$FORK_SERIALIZER_SO" >/dev/null; then

    echo "ERROR: Stage-1 acceptance compiler is not serializer-applicable" >&2
    exit 126
fi
BOUNDED_TOOLCHAIN_DIR=$(bash "$BOUNDED_TOOLCHAIN_PREPARE" "$SEEN_ARTIFACT_ROOT") ||
    exit 126
PATH="$BOUNDED_TOOLCHAIN_DIR:$PATH"
export PATH SEEN_BOUNDED_TOOLCHAIN_DIR="$BOUNDED_TOOLCHAIN_DIR"

compiler_capability_status=0
if [ "$ACCEPTANCE_PARENT_RECEIPT_OK" = "1" ]; then
    compiler_capability=$receipt_capability
else
    compiler_capability=$(env -u LD_PRELOAD -u SEEN_FORK_SERIALIZER_TARGET \
        -u SEEN_FORK_SERIALIZER_ROOT_PID \
        bash "$BUILDER_CAPABILITY" "$REAL_COMPILER" 2>/dev/null) ||
        compiler_capability_status=$?
fi
if [ "$compiler_capability_status" -ne 0 ]; then
    echo "ERROR: acceptance compiler schema probe failed with status $compiler_capability_status" >&2
    exit 126
fi
case "$compiler_capability" in
    advertised-jobs) COMPILER_WORKER_FLAGS=(--jobs 1 --opt-jobs 1) ;;
    advertised-no-fork) COMPILER_WORKER_FLAGS=(--no-fork) ;;
    serializer-required) COMPILER_WORKER_FLAGS=() ;;
    *) echo "ERROR: acceptance compiler schema probe failed" >&2; exit 126 ;;
esac

ACCEPTANCE_ROOT="$(mktemp -d "$SEEN_ARTIFACT_ROOT/stage1-$TIER.XXXXXX")"
cleanup() {
    local status=$?
    local cleanup_status=0

    case "$ACCEPTANCE_ROOT" in
        "$SEEN_ARTIFACT_ROOT"/stage1-"$TIER".*)
            if [ ! -d "$ACCEPTANCE_ROOT" ] || [ -L "$ACCEPTANCE_ROOT" ] ||
                [ "$(dirname -- "$ACCEPTANCE_ROOT")" != "$SEEN_ARTIFACT_ROOT" ]; then

                echo "ERROR: refusing to clean unsafe acceptance path: $ACCEPTANCE_ROOT" >&2
                cleanup_status=1
            elif [ "$status" -ne 0 ]; then
                printf 'Stage-1 acceptance failure artifacts retained: %s\n' \
                    "$ACCEPTANCE_ROOT" >&2
            elif ! find -P "$ACCEPTANCE_ROOT" -type d \
                -exec chmod u+rwx -- {} +; then

                echo "ERROR: could not make acceptance directories removable: $ACCEPTANCE_ROOT" >&2
                cleanup_status=1
            elif ! rm -rf -- "$ACCEPTANCE_ROOT"; then
                echo "ERROR: could not clean acceptance path: $ACCEPTANCE_ROOT" >&2
                cleanup_status=1
            fi
            ;;
        *)
            echo "ERROR: refusing to clean unexpected acceptance path: $ACCEPTANCE_ROOT" >&2
            cleanup_status=1
            ;;
    esac

    # Never replace a fixture or containment failure (including
    # 124/125/126/137/143) with a cleanup status.
    if [ "$status" -eq 0 ] && [ "$cleanup_status" -ne 0 ]; then
        status=$cleanup_status
    fi
    # An EXIT trap's return status does not replace an original successful
    # exit. Disable this trap before exiting explicitly so cleanup failure is
    # observable without recursively invoking cleanup.
    trap - EXIT
    exit "$status"
}
trap cleanup EXIT
COMPILER_WRAPPER_DIR="$ACCEPTANCE_ROOT/compiler-bin"
mkdir -p -- "$COMPILER_WRAPPER_DIR"
COMPILER_WRAPPER="$COMPILER_WRAPPER_DIR/seen"
printf -v quoted_real_compiler '%q' "$REAL_COMPILER"
printf -v quoted_serializer '%q' "$FORK_SERIALIZER_SO"
{
    printf '%s\n' '#!/usr/bin/env bash'
    printf '%s\n' 'set -euo pipefail'
    printf 'exec env -u SEEN_FORK_SERIALIZER_ROOT_PID LD_PRELOAD=%s SEEN_FORK_SERIALIZER_TARGET=%s %s "$@"\n' \
        "$quoted_serializer" "$quoted_real_compiler" "$quoted_real_compiler"
} > "$COMPILER_WRAPPER"
chmod 700 "$COMPILER_WRAPPER"
DIRECT_COMPILER="$COMPILER_WRAPPER"
# Acceptance-owned invocations use the serializer shim directly. Export the
# real executable identity so nested, self-contained regressions can attest it
# with readelf instead of accidentally trying to attest this shell script.
COMPILER="$REAL_COMPILER"
SEEN_BIN="$REAL_COMPILER"
export COMPILER SEEN_BIN
export SEEN_TEST_ARTIFACT_ROOT="$ACCEPTANCE_ROOT/tests"
mkdir -p -- "$SEEN_TEST_ARTIFACT_ROOT"

EXPECTED_VERSION="$(awk -F'"' '/^version = / { print $2; exit }' "$REPO_ROOT/Seen.toml")"
[ -n "$EXPECTED_VERSION" ] || {
    echo "ERROR: could not derive the checkout version" >&2
    exit 1
}

# Acceptance compiles share one content-verified object cache. Its keys
# include the builder binary hash and entries are published atomically, so it
# is safe for concurrent groups and across runs. Compiler self-builds never use
# it: safe_rebuild.sh unsets SEEN_OBJECT_CACHE_DIR and only this script sets it.
ACCEPTANCE_OBJECT_CACHE_DIR=${SEEN_ACCEPTANCE_OBJECT_CACHE_DIR:-$REPO_ROOT/.seen/agent-tools/acceptance-object-cache}
ACCEPTANCE_OBJECT_CACHE_SUPPORTED=0
FIXTURE_CACHE_FLAGS=(--no-cache)
if LC_ALL=C grep -aqF SEEN_OBJECT_CACHE_DIR -- "$REAL_COMPILER"; then
    ACCEPTANCE_OBJECT_CACHE_SUPPORTED=1
fi
if [ "$ACCEPTANCE_OBJECT_CACHE_SUPPORTED" = "1" ]; then
    case "$ACCEPTANCE_OBJECT_CACHE_DIR" in
        "$REPO_ROOT"/.seen/*) ;;
        *)
            echo "ERROR: SEEN_ACCEPTANCE_OBJECT_CACHE_DIR must stay below $REPO_ROOT/.seen" >&2
            exit 2
            ;;
    esac
    object_cache_relative=${ACCEPTANCE_OBJECT_CACHE_DIR#"$REPO_ROOT"/}
    seen_artifact_assert_safe_relative_path "$object_cache_relative" || exit 1
    seen_artifact_assert_no_symlink_components "$REPO_ROOT" "$object_cache_relative" ||
        exit 1
    mkdir -p -- "$ACCEPTANCE_OBJECT_CACHE_DIR" || {
        echo "ERROR: could not create the acceptance object cache: $ACCEPTANCE_OBJECT_CACHE_DIR" >&2
        exit 1
    }
    seen_artifact_assert_no_symlink_components "$REPO_ROOT" "$object_cache_relative" ||
        exit 1
    if [ "${SEEN_ACCEPTANCE_PARALLEL_CHILD:-0}" != "1" ]; then
        # Size hygiene, once per run: drop entries older than 14 days and
        # temporaries abandoned by an interrupted writer.
        find -P "$ACCEPTANCE_OBJECT_CACHE_DIR" -xdev -type f -mtime +14 \
            -delete 2>/dev/null || true
        find -P "$ACCEPTANCE_OBJECT_CACHE_DIR" -xdev -type f -name '*.tmp.*' \
            -mmin +1440 -delete 2>/dev/null || true
    fi
    SEEN_OBJECT_CACHE_DIR=$ACCEPTANCE_OBJECT_CACHE_DIR
    export SEEN_OBJECT_CACHE_DIR
    FIXTURE_CACHE_FLAGS=()
else
    unset SEEN_OBJECT_CACHE_DIR
    echo "Stage-1 acceptance: compiler does not support SEEN_OBJECT_CACHE_DIR; fixtures compile with --no-cache" >&2
fi

# Steps that write fixed repository paths (seen test uses ordinal names in
# <repo>/.seen_cache/test/run) are serialized across concurrently running
# groups and concurrent acceptance runs in this checkout.
ACCEPTANCE_LOCK_DIR="$REPO_ROOT/.seen/agent-tools/stage1-acceptance-locks"
acceptance_locked() {
    local lock_name=$1
    shift
    mkdir -p -- "$ACCEPTANCE_LOCK_DIR" || return 1
    flock "$ACCEPTANCE_LOCK_DIR/$lock_name.lock" "$@"
}

# One GPU at a time: every step that opens a GPU device or driver (CUDA,
# Vulkan or HIP runtime execution, nvidia-smi probes, GPU readback shims and
# accelerator gates) holds this single lock, so parallel groups never put more
# GPU load on the host than a serial run does. Compile-only emitter and GPU-IR
# contract steps that never open a device do not take it. The lock is shared
# by every acceptance run in this checkout.
acceptance_gpu_step() {
    acceptance_locked gpu "$@"
}
# Regressions-loop entries that execute on a GPU device or driver.
acceptance_regression_uses_gpu() {
    case "$1" in
        seen_gpu_runtime_wrapper_link.sh|seen_vk_readback_shim.sh) return 0 ;;
    esac
    return 1
}

ACCEPTANCE_CGROUP_DIR=""
if [ -r /proc/self/cgroup ]; then
    ACCEPTANCE_CGROUP_DIR=$(awk -F: '$1 == "0" { print "/sys/fs/cgroup" $3; exit }' \
        /proc/self/cgroup 2>/dev/null || true)
fi
ACCEPTANCE_SCOPE_PIDS_MAX=0
if [ -n "$ACCEPTANCE_CGROUP_DIR" ] && [ -r "$ACCEPTANCE_CGROUP_DIR/pids.max" ]; then
    IFS= read -r ACCEPTANCE_SCOPE_PIDS_MAX < "$ACCEPTANCE_CGROUP_DIR/pids.max" || true
    is_positive_integer "$ACCEPTANCE_SCOPE_PIDS_MAX" || ACCEPTANCE_SCOPE_PIDS_MAX=0
fi
# Entries whose evidence certifies the serial 24-task envelope read the
# containing cgroup's pids.max and correctly refuse a larger one. In a scope
# raised for parallel groups they cannot be evaluated: record them as deferred
# and finish INCOMPLETE (exit 3) instead of reporting a pass or a failure.
ACCEPTANCE_ENVELOPE_DEFERRED=0
acceptance_envelope_entry() {
    if [ "$ACCEPTANCE_SCOPE_PIDS_MAX" -gt 24 ]; then
        printf 'DEFERRED envelope (group %s, pids.max %s > 24): %s\n' \
            "$GROUP" "$ACCEPTANCE_SCOPE_PIDS_MAX" "$*" >&2
        ACCEPTANCE_ENVELOPE_DEFERRED=$((ACCEPTANCE_ENVELOPE_DEFERRED + 1))
        return 0
    fi
    "$@"
}

print_fixture_compile_log() {
    local label=$1
    local compile_log=$2

    # Reporting is best-effort so it can never replace the compiler status.
    if [ ! -f "$compile_log" ] || [ -L "$compile_log" ]; then
        echo "ERROR: $label compiler log is missing or unsafe: $compile_log" >&2
        return 0
    fi
    if [ ! -s "$compile_log" ]; then
        echo "Compiler log is empty: $compile_log" >&2
        return 0
    fi

    printf '%s\n' \
        "--- $label compiler log tail (at most $FIXTURE_LOG_TAIL_BYTES bytes) ---" >&2
    if ! tail -c "$FIXTURE_LOG_TAIL_BYTES" -- "$compile_log" >&2; then
        echo "ERROR: could not read compiler log: $compile_log" >&2
    fi
    printf '\n%s\n' "--- end $label compiler log tail ---" >&2
}

compile_fixture() {
    local label=$1
    local fixture=$2
    local output="$ACCEPTANCE_ROOT/$label"
    local compile_log="$ACCEPTANCE_ROOT/$label.compile.log"
    local compile_status

    case "$label" in
        ''|.|..|*[!A-Za-z0-9._-]*)
            echo "ERROR: unsafe Stage-1 fixture label: $label" >&2
            return 2
            ;;
    esac
    case "$output:$compile_log" in
        "$ACCEPTANCE_ROOT"/*:"$ACCEPTANCE_ROOT"/*.compile.log) ;;
        *)
            echo "ERROR: Stage-1 fixture artifacts escaped the acceptance root" >&2
            return 1
            ;;
    esac
    if [ "$(dirname -- "$output")" != "$ACCEPTANCE_ROOT" ] ||
        [ "$(dirname -- "$compile_log")" != "$ACCEPTANCE_ROOT" ] ||
        [ ! -d "$ACCEPTANCE_ROOT" ] || [ -L "$ACCEPTANCE_ROOT" ]; then

        echo "ERROR: unsafe Stage-1 fixture artifact path for $label" >&2
        return 1
    fi
    if [ -e "$output" ] || [ -L "$output" ] ||
        [ -e "$compile_log" ] || [ -L "$compile_log" ]; then

        echo "ERROR: refusing to overwrite Stage-1 fixture artifacts for $label" >&2
        return 1
    fi

    echo "Stage-1 acceptance: $label"
    if "$DIRECT_COMPILER" compile "$fixture" "$output" --fast \
        "${FIXTURE_CACHE_FLAGS[@]}" "${COMPILER_WORKER_FLAGS[@]}" \
        >"$compile_log" 2>&1; then

        compile_status=0
    else
        compile_status=$?
    fi
    if [ "$compile_status" -ne 0 ]; then
        printf 'ERROR: Stage-1 fixture %s compile failed with status %s; log: %s\n' \
            "$label" "$compile_status" "$compile_log" >&2
        print_fixture_compile_log "$label" "$compile_log"
        return "$compile_status"
    fi
    if [ ! -x "$output" ] || [ -L "$output" ]; then
        echo "ERROR: $label did not produce a safe executable; log: $compile_log" >&2
        print_fixture_compile_log "$label" "$compile_log"
        return 1
    fi
}

run_fixture() {
    local label=$1
    local fixture=$2

    compile_fixture "$label" "$fixture"
    local output="$ACCEPTANCE_ROOT/$label"
    "$output"
}

stage_external_package_fixture() {
    local staged_fixtures="$ACCEPTANCE_ROOT/fixtures"
    local staged_package="$staged_fixtures/external_package"
    local staged_consumer="$staged_fixtures/pkg-layout-001/external-consumer"
    local relative

    mkdir -p -- "$staged_package/src" "$staged_package/examples" \
        "$staged_package/tests" "$staged_consumer/src" || return 1
    for relative in Seen.toml Seen.lock README.md LICENSE src/mod.seen \
        examples/consumer.seen tests/layout_contract.seen; do

        cp -- "$REPO_ROOT/tests/fixtures/external_package/$relative" \
            "$staged_package/$relative" || return 1
    done
    for relative in Seen.toml Seen.lock src/main.seen; do
        cp -- \
            "$REPO_ROOT/tests/fixtures/pkg-layout-001/external-consumer/$relative" \
            "$staged_consumer/$relative" || return 1
    done
    printf '%s\n' "$staged_consumer/src/main.seen"
}

if [ "$ACCEPTANCE_PARENT_RECEIPT_OK" = "1" ]; then
    compiler_version=$receipt_version
else
    compiler_version="$("$DIRECT_COMPILER" --version)"
fi
IFS= read -r compiler_version_line <<< "$compiler_version"
if [ "$compiler_version_line" != "Seen $EXPECTED_VERSION" ]; then
    echo "ERROR: fresh compiler version does not match checkout $EXPECTED_VERSION" >&2
    printf '%s\n' "$compiler_version" >&2
    exit 1
fi
"$DIRECT_COMPILER" --help >/dev/null

# Parallel mode. The parent has run the shared preamble once (namespace and
# scope read-back, serializer verification, builder admission, schema probe,
# version). Every group child re-enters this script in its own private
# artifact namespace inside the SAME aggregate cgroup; no cgroup is created
# and no limit is raised here. See scripts/parallel_acceptance_scheduler.sh.
acceptance_parallel_groups_all() {
    # Longest groups first so the slowest shard starts immediately.
    printf '%s\n' core-3
    if [ "$TIER" = "verify" ]; then
        printf '%s\n' regressions
    fi
    printf '%s\n' core-2 core-1 async io-simd gpu-runtime gpu-emitter
}

# SEEN_ACCEPTANCE_GROUPS (space-separated) runs only those parallel groups,
# so a long acceptance can be split across separately bounded invocations.
acceptance_parallel_groups() {
    local group
    if [ -z "${SEEN_ACCEPTANCE_GROUPS:-}" ]; then
        acceptance_parallel_groups_all
        return
    fi
    while IFS= read -r group; do
        case " $SEEN_ACCEPTANCE_GROUPS " in
            *" $group "*) printf '%s\n' "$group" ;;
        esac
    done < <(acceptance_parallel_groups_all)
}

acceptance_parallel_dispatch() {
    local requested=${SEEN_ACCEPTANCE_PARALLEL:-1}
    local budget_kb=${SEEN_ACCEPTANCE_GROUP_BUDGET_KB:-5242880}
    local margin_kb=${SEEN_ACCEPTANCE_ADMISSION_MARGIN_KB:-1048576}
    local parallel_groups=()
    local serial_reason=""
    local memory_max="" pids_max="" memory_slots=0 task_slots=0 count tool
    local log_root log_dir receipt compiler_sha256 old_log
    local scheduler_args=() scheduler_status=0

    mapfile -t parallel_groups < <(acceptance_parallel_groups)
    if [ "$requested" = auto ]; then
        requested=${#parallel_groups[@]}
    fi
    if ! is_positive_integer "$budget_kb"; then
        echo "ERROR: SEEN_ACCEPTANCE_GROUP_BUDGET_KB must be a positive KiB value" >&2
        exit 2
    fi
    case "$margin_kb" in
        ''|*[!0-9]*)
            echo "ERROR: SEEN_ACCEPTANCE_ADMISSION_MARGIN_KB must be a non-negative KiB value" >&2
            exit 2
            ;;
    esac

    if [ -z "$ACCEPTANCE_CGROUP_DIR" ] ||
        [ ! -r "$ACCEPTANCE_CGROUP_DIR/memory.current" ] ||
        [ ! -r "$ACCEPTANCE_CGROUP_DIR/memory.max" ]; then
        serial_reason="the aggregate cgroup accounting is unreadable"
    elif [ -n "${SEEN_MEMORY_GUARD_SCOPE_UNIT:-}" ] &&
        [ "${ACCEPTANCE_CGROUP_DIR##*/}" != "$SEEN_MEMORY_GUARD_SCOPE_UNIT" ]; then
        serial_reason="this process is not directly in the verified scope $SEEN_MEMORY_GUARD_SCOPE_UNIT"
    else
        IFS= read -r memory_max < "$ACCEPTANCE_CGROUP_DIR/memory.max" || true
        pids_max=$ACCEPTANCE_SCOPE_PIDS_MAX
        if ! is_positive_integer "$memory_max"; then
            serial_reason="the aggregate memory.max is not finite"
        elif ! is_positive_integer "$pids_max"; then
            serial_reason="the aggregate pids.max is not finite"
        else
            memory_slots=$(((memory_max / 1024 - margin_kb) / budget_kb))
            task_slots=$((pids_max / 24))
        fi
    fi
    count=$requested
    if [ -n "$serial_reason" ]; then
        count=1
    else
        [ "$count" -le "${#parallel_groups[@]}" ] || count=${#parallel_groups[@]}
        if [ "$memory_slots" -lt "$count" ]; then
            count=$memory_slots
            serial_reason="memory.max $memory_max B holds $memory_slots group budget(s) of $budget_kb KiB after a $margin_kb KiB margin"
        fi
        if [ "$task_slots" -lt "$count" ]; then
            count=$task_slots
            serial_reason="pids.max $pids_max holds $task_slots group(s) of 24 tasks; safe_rebuild.sh --regression-script raises it only when SEEN_ACCEPTANCE_PARALLEL is set"
        fi
    fi
    if [ "$ACCEPTANCE_OBJECT_CACHE_SUPPORTED" != "1" ]; then
        serial_reason="the compiler does not support the shared SEEN_OBJECT_CACHE_DIR"
        count=1
    fi
    for tool in flock ps awk sha256sum; do
        if ! command -v "$tool" >/dev/null 2>&1; then
            serial_reason="$tool is unavailable"
            count=1
        fi
    done
    if [ ! -f "$PARALLEL_SCHEDULER" ] || [ -L "$PARALLEL_SCHEDULER" ]; then
        serial_reason="the parallel scheduler is missing: $PARALLEL_SCHEDULER"
        count=1
    fi
    if [ -n "$serial_reason" ] && [ "$count" -lt 2 ]; then
        echo "Stage-1 acceptance: running serially; parallel $requested requested but $serial_reason"
        return 0
    fi
    if [ "$count" -lt 2 ]; then
        return 0
    fi

    log_root="$REPO_ROOT/.seen/agent-tools/stage1-acceptance-logs"
    mkdir -p -- "$log_root" || exit 1
    seen_artifact_assert_no_symlink_components "$REPO_ROOT" \
        ".seen/agent-tools/stage1-acceptance-logs" || exit 1
    while IFS= read -r -d '' old_log; do
        case "$old_log" in
            "$log_root"/stage1-*) rm -rf -- "$old_log" ;;
        esac
    done < <(find -P "$log_root" -mindepth 1 -maxdepth 1 -type d \
        -name 'stage1-*' -mtime +14 -print0 2>/dev/null)
    log_dir=$(mktemp -d "$log_root/stage1-$TIER-$(date +%Y%m%dT%H%M%S).XXXXXX") ||
        exit 1

    compiler_sha256=$(sha256sum -- "$REAL_COMPILER") || exit 1
    compiler_sha256=${compiler_sha256%% *}
    receipt="$log_dir/preamble.receipt"
    (
        umask 077
        printf 'compiler=%s\n' "$REAL_COMPILER"
        printf 'compiler_sha256=%s\n' "$compiler_sha256"
        printf 'capability=%s\n' "$compiler_capability"
        printf 'version_line=%s\n' "$compiler_version_line"
    ) > "$receipt" || exit 1

    scheduler_args=(--log-dir "$log_dir" --parallel "$count"
        --budget-kb "$budget_kb" --margin-kb "$margin_kb"
        --cgroup-dir "$ACCEPTANCE_CGROUP_DIR"
        --exclusive gpu-emitter,gpu-runtime)
    if [ -n "${KEEPGOING_LOG:-}" ]; then
        scheduler_args+=(--keepgoing-log "$KEEPGOING_LOG")
    fi
    for tool in "${parallel_groups[@]}"; do
        scheduler_args+=(--group "$tool")
    done
    echo "Stage-1 acceptance: $count parallel groups inside $ACCEPTANCE_CGROUP_DIR; logs: $log_dir"
    bash "$PARALLEL_SCHEDULER" "${scheduler_args[@]}" -- \
        env -u SEEN_PROJECT_ARTIFACT_WRAPPER \
            -u SEEN_PROJECT_ARTIFACT_NAMESPACE_ACTIVE \
            SEEN_ACCEPTANCE_PARALLEL_CHILD=1 \
            SEEN_ACCEPTANCE_PARALLEL=1 \
            SEEN_ACCEPTANCE_PARENT_RECEIPT="$receipt" \
            SEEN_OBJECT_CACHE_DIR="$ACCEPTANCE_OBJECT_CACHE_DIR" \
            bash "$SELF_SCRIPT" --tier "$TIER" --compiler "$REAL_COMPILER" ||
        scheduler_status=$?
    case "$scheduler_status" in
        0) echo "PASS: $TIER Stage-1 acceptance (parallel groups) against $REAL_COMPILER" ;;
        3) echo "INCOMPLETE: $TIER Stage-1 acceptance (parallel groups) deferred envelope entries; logs: $log_dir" >&2 ;;
        *) echo "ERROR: $TIER Stage-1 acceptance (parallel groups) failed with status $scheduler_status; logs: $log_dir" >&2 ;;
    esac
    exit "$scheduler_status"
}
if [ "$GROUP" = all ] && [ "${SEEN_ACCEPTANCE_PARALLEL_CHILD:-0}" != "1" ] &&
    [ "${SEEN_ACCEPTANCE_PARALLEL:-1}" != "1" ]; then

    acceptance_parallel_dispatch
fi

# Optional per-step wall time: every top-level step that takes at least 5s is
# appended as "<seconds>s <group> <command>" so slow regressions are visible.
if [ -n "${SEEN_ACCEPTANCE_TIMING_LOG:-}" ]; then
    acceptance_step_started=$SECONDS
    acceptance_step_command=""
    acceptance_record_step() {
        local now=$SECONDS
        if [ -n "$acceptance_step_command" ] &&
            [ $((now - acceptance_step_started)) -ge 5 ]; then
            printf '%ss %s %s\n' "$((now - acceptance_step_started))" "$GROUP" \
                "${acceptance_step_command//$REPO_ROOT\//}" \
                >>"$SEEN_ACCEPTANCE_TIMING_LOG" || true
        fi
        acceptance_step_started=$now
        acceptance_step_command=$BASH_COMMAND
    }
    trap acceptance_record_step DEBUG
fi

# core-1: release-blocking stabilization regressions.
if acceptance_group_enabled core core-1; then
# Run release-blocking stabilization regressions before the broader acceptance
# corpus so a known compiler/runtime regression fails locally within minutes.
COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_allocator_oom_exit.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_unsupported_throw_diagnostic.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_lexer_literal_errors.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_compiled_fixture_harness_linux_x86_64.sh"
COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_project_qualified_test_import_regression.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_project_transitive_memory_regression.sh"
fi
COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_imported_function_method_collision.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_qualified_enum_variant_collision.sh"
fi
COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_nested_array_batch_regression.sh"
COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_safetensors_slot_return_regression.sh"
COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_json_tiny_object_regression.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_sha256_finalize_ownership.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_result_string_release.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_option_owned_handle.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_sha256_file_ownership.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_json_canonical_indexed_free_ownership.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_result_payload_pool_live_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_option_free_layout_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_safety_mode_contract.sh" \
    --tier "$TIER"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_option_payload_width_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_result_string_unwrap_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_runtime_cstring_accounting.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_args_ownership.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_safety_borrow_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_safety_inference_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_impl_method_keying_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_safety_syntax_contract.sh"
COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_stdlib_string_io_cycle.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_core_004e_deterministic_context.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_native_lto_features_contract.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_no_fork_serial_memory_contract.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_safety_defaults_contract.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_integer_division_and_reduction_swap.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_inline_struct_arrays.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_short_strings.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_region_values.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_nullable_values.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_value_matrix.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_cast_operators.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_native_names.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_member_checks.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_float_strict_contract.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_bounds_default_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_v019_float_codegen_contract.sh"
COMPILER="$REAL_COMPILER" SEEN_LINK_CONTRACT_SCOPE=quick bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_link_contract.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_link_memory_accounting_contract.sh"
COMPILER="$REAL_COMPILER" bash \
    "$REPO_ROOT/tests/misc_root_tests/seen_generic_method_specialization_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_result_aggregate_array_data_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_result_scalar_payload_contract.sh"
fi
if acceptance_group_enabled io-simd; then
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_inf_simd_a.sh"
fi
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_io_a.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_io_b.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_io_c.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_io_d.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_io_e.sh"
acceptance_envelope_entry env COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_io_f.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_inf_simd_b.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_inf_simd_c.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_inf_simd_d.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_inf_simd_e.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_inf_simd_f.sh"
fi
fi
if acceptance_group_enabled gpu-emitter; then
python3 "$REPO_ROOT/tests/gpu_artifacts/toolchain_memory_contract.py"
if [ -d "$REPO_ROOT/packages" ]; then
acceptance_gpu_step env COMPILER="$REAL_COMPILER" \
    bash "$REPO_ROOT/tests/misc_root_tests/seen_p0_accel_gate_a.sh"
acceptance_gpu_step env COMPILER="$REAL_COMPILER" \
    bash "$REPO_ROOT/tests/misc_root_tests/seen_p0_accel_gate_b.sh"
fi
fi
if acceptance_group_enabled gpu-runtime; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_gpu_ir_d.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_gpu_ir_d_input_ownership.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_gpu_ir_e.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_ir_only_phase_linux_x86_64.sh"
if [ -d "$REPO_ROOT/packages" ]; then
acceptance_gpu_step env COMPILER="$REAL_COMPILER" \
    bash "$REPO_ROOT/tests/misc_root_tests/seen_p0_accel_gate_c.sh"
fi
fi
# core-2: runtime, ownership and ABI contracts.
if acceptance_group_enabled core core-2; then
bash "$REPO_ROOT/tests/misc_root_tests/seen_asan_address_layout.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_fs_close_error.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_owned_call_consume.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_generic_class_drop.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_fs_file_ownership.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_scalar_print_ownership.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_json_float_serialization.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_generic_reprc_abi.sh"
fi
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_return_snapshot.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_stdlib_value_migration.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_generic_field_values.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_prebuilt_generic_reprc_abi.sh"
fi
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_select_guard_safety.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_safety_ownership_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_dyn_trait_void_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_integer_string_width_contract.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_aggregate_return_cuda_stdlib_contract.sh"
fi
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_pointer_field_cast_contract.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_repr_c_aggregate_argument_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_result_repr_c_literal_contract.sh"
fi
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_narrow_scalar_expression_abi.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_run_jit_thread_local.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_repr_c_aggregate_field_assignment_contract.sh"
fi
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_nested_repr_c_aggregate_address_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_transitive_repr_c_aggregate_layout_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_repr_c_aggregate_array_push_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_class_destruction_accounting_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_auto_drop_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_string_value_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_safety_region_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_module_discovery_explicit.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_stdlib_module_check_sweep.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_sysv_string_abi_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_win64_string_abi_contract.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_map_fallibility.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_drop_frames.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_btree_helpers.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_vec_drain.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_array_relocation.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_map_snapshots.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_map_snapshot_layout.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_typed_error_snapshot.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_value_objects.sh"
acceptance_gpu_step bash "$REPO_ROOT/tests/misc_root_tests/seen_gpu_init_race.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_btreemap_ownership.sh"
bash "$REPO_ROOT/tests/misc_root_tests/seen_native_hashmap_ownership.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_native_map_codegen_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_native_btreemap_codegen_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_native_hashmap_codegen_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_native_vec_drain_codegen_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_where_constraints_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_value_call_boxing.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_inline_data_destructors.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_value_layout_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_unsigned_right_shift_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_negative_default_arguments_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_signed_range_termination.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_default_constant_arguments_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_concise_syntax_contract.sh"
if [ -d "$REPO_ROOT/packages" ]; then
acceptance_gpu_step env SEEN_BIN="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_cuda_after_bounded_array_release.sh"
fi
fi
if acceptance_group_enabled async; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_structured_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_multithread_executor_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_async_synchronization_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_cpu_blocking_pools_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_async_reactor_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_async_streams_process_dns_contract.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_task_context_policy_contract.sh"
# This entrypoint is fixed to two seconds; the manual 24-hour soak is separate.
acceptance_gpu_step env COMPILER="$REAL_COMPILER" \
    bash "$REPO_ROOT/tests/misc_root_tests/seen_async_stress_soak_slow.sh"
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_async_stress_contract.sh"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_open_issue_regressions.sh"

fi
# core-3: CLI, fixtures, canonical seen test, release modes and packaging.
if acceptance_group_enabled core core-3; then
if [ "$TIER" = "verify" ]; then
    COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_package_map_columns.sh"
    "$REPO_ROOT/tests/misc_root_tests/seen_unimported_extension_contract.sh"
    "$REPO_ROOT/tests/misc_root_tests/seen_core_004d_determinism_graph.sh"
    "$REPO_ROOT/tests/misc_root_tests/seen_time_contract.sh"
    "$REPO_ROOT/tests/misc_root_tests/seen_lines_linear_contract.sh"
    "$REPO_ROOT/tests/misc_root_tests/seen_fs_contract.sh"
    if [ -d "$REPO_ROOT/packages" ]; then
    "$REPO_ROOT/tests/misc_root_tests/seen_tokenizers_a.sh"
    # 0.24 first-party packages extracted from the standard library.
    COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_wp10_pure_packages.sh"
    COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_wp11_media_packages.sh"
    COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_wp12_compute_packages.sh"
    fi
    # Source-level debugging: Seen DWARF read back through gdb.
    COMPILER="$REAL_COMPILER" "$REPO_ROOT/tests/misc_root_tests/seen_debug_info_gdb.sh"
fi

SEEN_EXPECTED_VERSION="$EXPECTED_VERSION" \
    "$REPO_ROOT/tests/misc_root_tests/seen_cli_surface.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_tee_stub_contract.sh"
fi
COMPILER="$REAL_COMPILER" bash "$REPO_ROOT/tests/misc_root_tests/seen_pkg_prebuild_artifact_symbols.sh"
run_fixture generic-method-extension-shadow "$REPO_ROOT/tests/compiler_regressions/generic_method_extension_shadow.seen"
run_fixture type-ref "$REPO_ROOT/compiler_seen/tests/type_ref.seen"
run_fixture parser-if-block-expression "$REPO_ROOT/compiler_seen/tests/parser_if_block_expression.seen"
run_fixture parser-safe-chain "$REPO_ROOT/compiler_seen/tests/parser_safe_chain.seen"
run_fixture type-ref-fuzz "$REPO_ROOT/compiler_seen/tests/qualified_identity_fuzz.seen"
run_fixture compatibility-manifest \
    "$REPO_ROOT/compiler_seen/tests/compatibility_manifest.seen"
run_fixture package-layout \
    "$REPO_ROOT/compiler_seen/tests/package_layout.seen"
run_fixture import-graph \
    "$REPO_ROOT/compiler_seen/tests/release/import_graph.seen"
run_fixture import-graph-example \
    "$REPO_ROOT/compiler_seen/examples/import_graph_resolution.seen"
run_fixture global-initialization \
    "$REPO_ROOT/compiler_seen/tests/release/global_initialization.seen"
run_fixture global-initialization-example \
    "$REPO_ROOT/compiler_seen/examples/global_initialization_plan.seen"
run_fixture global-initialization-runtime \
    "$REPO_ROOT/tests/fixtures/core-003b/happy/runtime/app.seen"
run_fixture build-instrumentation \
    "$REPO_ROOT/compiler_seen/tests/release/build_instrumentation.seen"
run_fixture release-optimization \
    "$REPO_ROOT/compiler_seen/tests/release/release_optimization.seen"
run_fixture test-discovery \
    "$REPO_ROOT/compiler_seen/tests/test_discovery.seen"
run_fixture test-runner "$REPO_ROOT/compiler_seen/tests/test_001b_runner.seen"
run_fixture test-instrumentation \
    "$REPO_ROOT/compiler_seen/tests/test_002a_instrumentation.seen"
run_fixture test-instrumentation-example \
    "$REPO_ROOT/compiler_seen/examples/test_instrumentation.seen"
if [ "$TIER" = "verify" ]; then
    acceptance_envelope_entry acceptance_locked repo-seen-test \
        env COMPILER="$REAL_COMPILER" \
        bash "$REPO_ROOT/tests/misc_root_tests/seen_cli_thread_admission.sh"
    acceptance_locked repo-seen-test \
        "$REPO_ROOT/scripts/run_test_instrumentation_acceptance.sh" "$REAL_COMPILER"
fi
run_fixture test-assertions \
    "$REPO_ROOT/compiler_seen/tests/test_001c_assertions.seen"
run_fixture test-fixtures \
    "$REPO_ROOT/compiler_seen/tests/test_001d_fixtures.seen"
run_fixture test-reporters \
    "$REPO_ROOT/compiler_seen/tests/test_001e_reporters.seen"
run_fixture test-source-coverage-encoding \
    "$REPO_ROOT/compiler_seen/tests/source_coverage_encoding.seen"
run_fixture test-source-coverage-scopes \
    "$REPO_ROOT/compiler_seen/tests/source_coverage_scopes.seen"
run_fixture test-migration \
    "$REPO_ROOT/compiler_seen/tests/test_001f_migration.seen"
run_fixture structured-error \
    "$REPO_ROOT/seen_std/tests/error/err_001a_error_contract.seen"
run_fixture typed-errors \
    "$REPO_ROOT/seen_std/tests/error/err_001b_typed_errors.seen"
run_fixture error-api-migration \
    "$REPO_ROOT/seen_std/tests/error/err_001c_error_api_migration.seen"
run_fixture error-policy \
    "$REPO_ROOT/seen_std/tests/error/err_001d_error_policy.seen"
run_fixture owned-resource \
    "$REPO_ROOT/seen_std/tests/error/p0_own_001_owned_resource.seen"
run_fixture owned-resource-example \
    "$REPO_ROOT/seen_std/examples/owned_resource.seen"
run_fixture checked-byte-slices \
    "$REPO_ROOT/seen_std/tests/byte/bytes-001a.seen"
run_fixture checked-byte-slices-example \
    "$REPO_ROOT/seen_std/examples/byte_slices.seen"
run_fixture bounded-byte-storage \
    "$REPO_ROOT/seen_std/tests/byte/bytes-001b.seen"
run_fixture synchronous-byte-streams \
    "$REPO_ROOT/seen_std/tests/byte/bytes-001c.seen"
run_fixture synchronous-byte-streams-example \
    "$REPO_ROOT/seen_std/examples/byte_streams.seen"
run_fixture bounded-byte-adapters \
    "$REPO_ROOT/seen_std/tests/byte/bytes-001d.seen"
run_fixture bounded-byte-adapters-example \
    "$REPO_ROOT/seen_std/examples/byte_adapters.seen"
run_fixture byte-codecs \
    "$REPO_ROOT/seen_std/tests/byte/bytes-001e.seen"
run_fixture byte-codecs-example \
    "$REPO_ROOT/seen_std/examples/byte_codecs.seen"
run_fixture asynchronous-byte-streams \
    "$REPO_ROOT/seen_std/tests/byte/bytes-002a.seen"
run_fixture asynchronous-byte-streams-example \
    "$REPO_ROOT/seen_std/examples/async_byte_streams.seen"
if [ -d "$REPO_ROOT/packages" ]; then
run_fixture qwen-prerequisites \
    "$REPO_ROOT/tests/fixtures/qwen-prerequisites/qwen_prerequisites.seen"
fi
run_fixture send-share-compiler-contract \
    "$REPO_ROOT/compiler_seen/tests/send_share_contract.seen"
run_fixture parallel-capture-codegen \
    "$REPO_ROOT/compiler_seen/tests/parallel_for_capture_codegen.seen"
run_fixture generic-method-return-specialization \
    "$REPO_ROOT/compiler_seen/tests/generic_method_type.seen"
run_fixture sync-001a-contract \
    "$REPO_ROOT/seen_std/tests/sync/sync-001a.seen"
run_fixture sync-001b-compiler-enforcement \
    "$REPO_ROOT/seen_std/tests/sync/sync-001b.seen"
run_fixture sync-001c-shared-ownership \
    "$REPO_ROOT/seen_std/tests/sync/sync-001c.seen"
run_fixture sync-001d-typed-atomics \
    "$REPO_ROOT/seen_std/tests/sync/sync-001d.seen"
run_fixture sync-001e-bounded-channel \
    "$REPO_ROOT/seen_std/tests/sync/sync-001e.seen"
run_fixture sync-001f-scoped-locks \
    "$REPO_ROOT/seen_std/tests/sync/sync-001f.seen"
run_fixture sync-001g-lock-order \
    "$REPO_ROOT/seen_std/tests/sync/sync-001g.seen"
run_fixture sync-001h-native-migration \
    "$REPO_ROOT/seen_std/tests/sync/sync-001h.seen"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_parallel_for_codegen_regression.sh"
"$REPO_ROOT/tests/misc_root_tests/seen_parallel_for_runtime_v2.sh"
"$REPO_ROOT/tests/misc_root_tests/seen_json_large_object_release.sh"
if [ -d "$REPO_ROOT/packages" ]; then
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_safetensors_reader_ownership.sh"
fi
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_reactor_contract.sh"
if [ -d "$REPO_ROOT/packages" ]; then
acceptance_gpu_step env COMPILER="$REAL_COMPILER" \
    SEEN_PACKAGE_CLIENT_BIN="${SEEN_PACKAGE_CLIENT:?}" \
    "$REPO_ROOT/tests/misc_root_tests/seen_release_install_payload.sh"
fi
if [ -d "$REPO_ROOT/packages" ]; then
run_fixture qwen-project-prerequisites \
    "$REPO_ROOT/projects/seen_ml/qwen38/tests/prerequisites.seen"
fi
run_fixture secret-markers \
    "$REPO_ROOT/seen_std/tests/error/p0_secret_001_secret_markers.seen"

test_runner_log="$ACCEPTANCE_ROOT/test-runner-cli.log"
if ! acceptance_locked repo-seen-test \
    "$DIRECT_COMPILER" test "$REPO_ROOT" --filter TEST-001B \
    --profile ci --jobs 1 --timeout 10m \
    --report json:.seen_cache/test/TEST-001B.json \
    --report junit:.seen_cache/test/TEST-001B.xml >"$test_runner_log" 2>&1; then
    echo "ERROR: canonical seen test acceptance failed: $test_runner_log" >&2
    cat "$test_runner_log" >&2
    exit 1
fi
grep -Fq 'test result: 1 passed; 0 failed' "$test_runner_log" || {
    echo "ERROR: canonical seen test summary is missing" >&2
    exit 1
}
test_migration_log="$ACCEPTANCE_ROOT/test-migration-cli.log"
if ! acceptance_locked repo-seen-test \
    "$DIRECT_COMPILER" test "$REPO_ROOT" --filter TEST-001F \
    --profile ci --jobs 1 --timeout 10m \
    --report json:.seen_cache/test/TEST-001F.json \
    --report junit:.seen_cache/test/TEST-001F.xml \
    >"$test_migration_log" 2>&1; then

    echo "ERROR: TEST-001F canonical seen test acceptance failed: $test_migration_log" >&2
    cat "$test_migration_log" >&2
    exit 1
fi
grep -Fq 'test result: 1 passed; 0 failed' "$test_migration_log" || {
    echo "ERROR: TEST-001F canonical seen test summary is missing" >&2
    exit 1
}
python3 "$REPO_ROOT/scripts/check_test_reporters.py" --format json \
    --validate "$REPO_ROOT/.seen_cache/test/TEST-001F.json" >/dev/null
python3 "$REPO_ROOT/scripts/check_test_reporters.py" --format junit \
    --validate "$REPO_ROOT/.seen_cache/test/TEST-001F.xml" >/dev/null

test_runner_invalid_status=0
acceptance_locked repo-seen-test "$DIRECT_COMPILER" test "$REPO_ROOT" --jobs 2 \
    >"$ACCEPTANCE_ROOT/test-runner-invalid.log" 2>&1 ||
    test_runner_invalid_status=$?
[ "$test_runner_invalid_status" -eq 2 ] || {
    echo "ERROR: canonical seen test invalid-input exit code changed" >&2
    exit 1
}

instrumentation_dir="$ACCEPTANCE_ROOT/core-rel-002"
instrumentation_output="$instrumentation_dir/instrumented"
instrumentation_log="$instrumentation_dir/compile.log"
instrumentation_report="core-rel-002/evidence.json"
mkdir -p -- "$instrumentation_dir"
(
    cd "$ACCEPTANCE_ROOT"
    "$DIRECT_COMPILER" compile \
        "$REPO_ROOT/tests/fixtures/core-rel-002/happy/main.seen" \
        "$instrumentation_output" --fast --no-cache --debug --coverage \
        --sanitize undefined --instrumentation-report \
        "$instrumentation_report" "${COMPILER_WORKER_FLAGS[@]}"
) >"$instrumentation_log" 2>&1 || {
    echo "ERROR: CORE-REL-002 instrumented compile failed: $instrumentation_log" >&2
    print_fixture_compile_log core-rel-002 "$instrumentation_log"
    exit 1
}
"$instrumentation_output"
python3 "$REPO_ROOT/scripts/check_build_instrumentation.py" \
    --evidence "$instrumentation_dir/evidence.json"
COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_coverage_profile_runtime_contract.sh"

release_dir="$ACCEPTANCE_ROOT/core-rel-003"
release_fixture="$REPO_ROOT/tests/fixtures/core-rel-003/happy/main.seen"
release_generate="$release_dir/pgo-generate"
release_use="$release_dir/pgo-use"
release_full="$release_dir/full-lto"
release_raw="$release_dir/default.profraw"
release_profile_rel="core-rel-003/default.profdata"
release_profile="$ACCEPTANCE_ROOT/$release_profile_rel"
release_trace="$release_dir/full-lto.jsonl"
mkdir -p -- "$release_dir"
(
    cd "$ACCEPTANCE_ROOT"
    "$DIRECT_COMPILER" compile "$release_fixture" "$release_generate" \
        --release --lto thin --pgo-generate --no-cache \
        "${COMPILER_WORKER_FLAGS[@]}"
    LLVM_PROFILE_FILE="$release_raw" "$release_generate"
    llvm-profdata merge -sparse --num-threads=1 "$release_raw" -o "$release_profile"
    llvm-profdata show --all-functions --counts "$release_profile" \
        >"$release_dir/profile-counters.log"
    grep -Eq '^  main:$' "$release_dir/profile-counters.log"
    grep -Eq '^  compute:$' "$release_dir/profile-counters.log"
    "$DIRECT_COMPILER" compile "$release_fixture" "$release_use" \
        --release --lto thin --pgo-use "$release_profile_rel" --no-cache \
        "${COMPILER_WORKER_FLAGS[@]}"
    "$release_use"
    SEEN_BUILD_TRACE="$release_trace" SEEN_TRACE_BUILD="$release_trace" \
        "$DIRECT_COMPILER" compile "$release_fixture" "$release_full" \
        --release --lto full --no-cache "${COMPILER_WORKER_FLAGS[@]}"
) >"$release_dir/acceptance.log" 2>&1 || {
    echo "ERROR: CORE-REL-003 release acceptance failed: $release_dir/acceptance.log" >&2
    print_fixture_compile_log core-rel-003 "$release_dir/acceptance.log"
    exit 1
}
"$release_full"
grep -Fq '"phase":"release lto mode","status":"merged"' "$release_trace" || {
    echo "ERROR: CORE-REL-003 full LTO did not emit merged trace evidence" >&2
    exit 1
}
EXTERNAL_PACKAGE_CONSUMER_FIXTURE=$(stage_external_package_fixture)
run_fixture external-package-consumer \
    "$EXTERNAL_PACKAGE_CONSUMER_FIXTURE"
run_fixture external-package-test \
    "$REPO_ROOT/tests/fixtures/external_package/tests/layout_contract.seen"
run_fixture lexical-semantic \
    "$REPO_ROOT/compiler_seen/tests/lexical_semantic.seen"
run_fixture declaration-frontend-smoke \
    "$REPO_ROOT/compiler_seen/tests/declaration_frontend_smoke.seen"
run_fixture generic-parameter-metadata \
    "$REPO_ROOT/compiler_seen/tests/generic_parameter_metadata.seen"
run_fixture language-pack-validation \
    "$REPO_ROOT/compiler_seen/tests/language_pack_validation.seen"
run_fixture formatter "$REPO_ROOT/compiler_seen/tests/lsp_formatter.seen"
run_fixture nullable-option-codegen \
    "$REPO_ROOT/compiler_seen/tests/nullable_option_codegen.seen"
run_fixture nullable-class-primitive-runtime \
    "$REPO_ROOT/compiler_seen/tests/nullable_class_primitive_runtime.seen"
run_fixture array-bool-push-codegen \
    "$REPO_ROOT/compiler_seen/tests/array_bool_push_codegen.seen"
run_fixture unsigned-right-shift-codegen \
    "$REPO_ROOT/compiler_seen/tests/unsigned_right_shift_codegen.seen"
run_fixture negative-default-arguments \
    "$REPO_ROOT/compiler_seen/tests/negative_default_arguments.seen"
run_fixture string-key-index \
    "$REPO_ROOT/compiler_seen/tests/string_key_index.seen"
run_fixture structured-async-example \
    "$REPO_ROOT/seen_std/examples/structured_async.seen"
"$REPO_ROOT/tests/misc_root_tests/seen_extern_runtime_declaration_dedup.sh"
"$REPO_ROOT/tests/misc_root_tests/seen_semantic_foundation.sh"
"$REPO_ROOT/tests/misc_root_tests/seen_unsafe_enforcement.sh"
SEEN_SELFHOSTED_ABI_COMPILER="$REAL_COMPILER" \
    "$REPO_ROOT/tests/misc_root_tests/seen_selfhosted_abi_smoke.sh"

if [ "$TIER" = "verify" ]; then
    "$REPO_ROOT/tests/misc_root_tests/seen_atomic_text_io.sh"
    "$REPO_ROOT/tests/misc_root_tests/seen_package_client_bridge.sh"
    "$REPO_ROOT/tests/misc_root_tests/seen_linux_installer_handshake.sh"

    GO_BIN="${SEEN_GO:-$(command -v go || true)}"
    [ -n "$GO_BIN" ] && [ -x "$GO_BIN" ] || {
        echo "ERROR: verify acceptance requires Go 1.26 via SEEN_GO or PATH" >&2
        exit 1
    }
    STAGE1_GO_CACHE=$(prepare_stage1_go_cache GOCACHE \
        "${GOCACHE:-$SEEN_ARTIFACT_ROOT/go-cache}")
    STAGE1_GO_MODCACHE=$(prepare_stage1_go_cache GOMODCACHE \
        "${GOMODCACHE:-$SEEN_ARTIFACT_ROOT/go-modcache}")
    STAGE1_GO_PATH=$(prepare_stage1_go_cache GOPATH \
        "$SEEN_ARTIFACT_ROOT/go-path")
    STAGE1_GO_TMP=$(prepare_stage1_go_cache GOTMPDIR \
        "$SEEN_ARTIFACT_ROOT/go-tmp")
    (
        cd "$REPO_ROOT/tools/seen-pkg"
        env GOCACHE="$STAGE1_GO_CACHE" GOMODCACHE="$STAGE1_GO_MODCACHE" \
            GOPATH="$STAGE1_GO_PATH" GOTMPDIR="$STAGE1_GO_TMP" \
            GOENV=off GOTELEMETRY=off GOTOOLCHAIN=local \
            GOMAXPROCS=1 GOFLAGS="-p=1 -modcacherw" \
            "$GO_BIN" test -p=1 ./...
    )

    bash "$REPO_ROOT/installer/test/test-runner.sh" --quick
    bash "$REPO_ROOT/installer/test/integration-test.sh"

    compile_fixture lsp-server \
        "$REPO_ROOT/compiler_seen/tests/lsp_server_main.seen"
    LSP_ARTIFACT_ROOT="$ACCEPTANCE_ROOT/lsp-jsonrpc"
    mkdir -p -- "$LSP_ARTIFACT_ROOT"
    SEEN_ARTIFACT_ROOT="$LSP_ARTIFACT_ROOT" \
        python3 "$REPO_ROOT/tests/lsp_formatter_jsonrpc.py" \
            "$ACCEPTANCE_ROOT/lsp-server" "$REPO_ROOT" "$ACCEPTANCE_ROOT"

    COMPILER="$REAL_COMPILER" \
        "$REPO_ROOT/tests/e2e_multilang/run_all_e2e.sh"
fi
fi

# Verify tier only, so the quick tier's time budget is unchanged.
if acceptance_group_enabled regressions && [ "$TIER" = "verify" ]; then
M="$REPO_ROOT/tests/misc_root_tests"
for regression in \
    seen_trainer_blocker_regressions.sh \
    seen_language_regression_corpus.sh seen_sync_capture_fixtures.sh \
    seen_build_modules_struct_arg.sh seen_companion_struct_literal_arg.sh \
    seen_return_class_get_helper.sh seen_string_equality_return_regression.sh \
    seen_unresolved_struct_literal_diagnostic.sh \
    seen_comptime_fail_closed.sh \
    seen_fix_ir_global_ctors.sh seen_native_runtime_flags.sh \
    seen_import_c_anonymous_records.sh seen_import_c_array_fallbacks.sh \
    seen_import_c_bitfields.sh seen_import_c_bitfields_64.sh \
    seen_import_c_enums.sh \
    seen_import_c_real_headers.sh seen_import_c_typedefs.sh \
    seen_import_c_unions.sh \
    seen_pkg_local_registry.sh seen_pkg_scoped_identity.sh \
    seen_pkg_prebuild_artifact_string_fields.sh \
    seen_pkg_prebuild_artifact_string_helpers.sh \
    seen_pkg_prebuild_artifact_unqualified_string_helpers.sh \
    seen_pkg_prebuild_concurrent_temp_paths.sh \
    seen_package_run_preparation.sh \
    test_pgo.sh test_incremental.sh \
    test_simd_flags_linux_x86_64.sh test_simd_integration_linux_x86_64.sh \
    seen_toolchain_driver_aliases_linux_x86_64.sh \
    seen_artifact_root.sh seen_compiler_artifact_root.sh \
    seen_build_installers_package_client.sh \
    seen_windows_package_client_freshness.sh seen_full_release_stamp.sh; do
    regression_runner=()
    if acceptance_regression_uses_gpu "$regression"; then
        regression_runner=(acceptance_gpu_step)
    fi
    "${regression_runner[@]}" env COMPILER="$REAL_COMPILER" SEEN_BIN="$REAL_COMPILER" \
        SEEN_JOBS=1 SEEN_OPT_JOBS=1 bash "$M/$regression"
done
# FEL-3140: two independent builders produce byte-identical native programs,
# and the certifier rejects every tampered artifact, signature and root.
if [ "$(uname -s)-$(uname -m)" = "Linux-x86_64" ]; then
    acceptance_envelope_entry env COMPILER="$REAL_COMPILER" SEEN_BIN="$REAL_COMPILER" \
        SEEN_JOBS=1 SEEN_OPT_JOBS=1 \
        bash "$M/seen_program_reproducibility_runtime.sh"
fi
SEEN_OWNERSHIP_COMPILER="$REAL_COMPILER" COMPILER="$REAL_COMPILER" \
    bash "$M/seen_owned_resource_contract.sh"

# `seen test` with several selected tests, and the failing-test exit code.
multi_log="$ACCEPTANCE_ROOT/seen-test-multi.log"
acceptance_locked repo-seen-test \
    "$DIRECT_COMPILER" test "$REPO_ROOT" --filter source_coverage --profile ci \
    --jobs 1 --timeout 10m >"$multi_log" 2>&1 || {
    echo "ERROR: multi-test seen test run failed: $multi_log" >&2
    cat "$multi_log" >&2
    exit 1
}
grep -Fq 'test result: 2 passed; 0 failed' "$multi_log" || {
    echo "ERROR: multi-test seen test run did not select and pass two tests" >&2
    cat "$multi_log" >&2
    exit 1
}
failing_log="$ACCEPTANCE_ROOT/seen-test-failing.log"
failing_status=0
acceptance_locked repo-seen-test \
    "$DIRECT_COMPILER" test "$REPO_ROOT" --filter runner_expected_failure \
    --include-ignored --profile ci --jobs 1 --timeout 10m \
    >"$failing_log" 2>&1 || failing_status=$?
[ "$failing_status" -eq 1 ] &&
    grep -Fq 'test result: 0 passed; 1 failed' "$failing_log" || {
    echo "ERROR: a failing test did not make seen test exit 1 (status $failing_status)" >&2
    cat "$failing_log" >&2
    exit 1
}
fi

if [ "$ACCEPTANCE_ENVELOPE_DEFERRED" -gt 0 ]; then
    echo "INCOMPLETE: $TIER Stage-1 acceptance group $GROUP deferred $ACCEPTANCE_ENVELOPE_DEFERRED serial-envelope entries (pids.max $ACCEPTANCE_SCOPE_PIDS_MAX > 24); run them in a 24-task scope with SEEN_ACCEPTANCE_PARALLEL=1" >&2
    exit 3
fi
echo "PASS: $TIER Stage-1 acceptance group $GROUP against $COMPILER"
