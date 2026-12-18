#!/usr/bin/env bash
# 0.24 WP-12: the GPU runtime is three first-party packages. seen/compute is
# vendor-neutral (no CUDA/Vulkan/ROCm import or extern); a mock ROCm backend
# that depends on seen/compute alone registers and runs through its provider
# trait; the CPU-side package contracts compile and run; all three pack.
# Native GPU execution stays in the gpu-runtime acceptance group.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}"
PACKAGE_CLIENT="${SEEN_PACKAGE_CLIENT:-$(dirname -- "$COMPILER")/seen-pkg}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-wp12-compute-packages

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER_PREFIX=(bash "${SEEN_ATTESTED_COMPILER_RUNNER:?}")
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/seen-wp12-compute.XXXXXX")"
case "$TMP_DIR" in
    "$SEEN_ARTIFACT_ROOT"/seen-wp12-compute.*) ;;
    *) echo "Error: unsafe WP-12 artifact path: $TMP_DIR" >&2; exit 1 ;;
esac
cleanup() {
    local status=$?
    if [ "$status" -ne 0 ] || [ -n "${SEEN_KEEP_TMP:-}" ]; then
        echo "Preserved WP-12 package artifacts: $TMP_DIR (status $status)" >&2
        exit "$status"
    fi
    [ -d "$TMP_DIR" ] && [ ! -L "$TMP_DIR" ] &&
        [ "$(dirname -- "$TMP_DIR")" = "$SEEN_ARTIFACT_ROOT" ] || exit 1
    rm -rf -- "$TMP_DIR"
}
trap cleanup EXIT

# 1. Isolation: seen/compute names no vendor module, extern or runtime symbol,
#    and the standard library no longer carries the GPU runtime.
# A vendor name counts only as its own word or underscore part, so `hip` in
# `core.ownership` is not one.
if grep -rnP '(^\s*import\s+.*(?<![A-Za-z])(cuda|vulkan|accelerator|rocm|hip|metal)(?![a-z]))|(extern.*(?<![A-Za-z])(cuda|seen_cuda|vk|seen_vk|seen_gpu|hip)(?![a-z]))' \
    "$ROOT_DIR/packages/seen_compute/src" >"$TMP_DIR/isolation.txt"; then
    cat "$TMP_DIR/isolation.txt" >&2
    echo "FAIL: seen/compute depends on a vendor backend" >&2
    exit 1
fi
if grep -nE '^\s*(seen_cuda|seen_vulkan_compute)\s*=' "$ROOT_DIR/packages/seen_compute/Seen.toml"; then
    echo "FAIL: seen/compute declares a backend dependency" >&2
    exit 1
fi
for gone in compute accelerator; do
    [ ! -e "$ROOT_DIR/seen_std/src/$gone" ] || { echo "FAIL: seen_std/src/$gone still exists" >&2; exit 1; }
done
if grep -nE '"src/(compute|accelerator)/' "$ROOT_DIR/seen_std/Seen.toml"; then
    echo "FAIL: seen_std still lists GPU runtime modules" >&2
    exit 1
fi

run_project() {
    local name="$1" directory="$2" source="$3" expected="$4"
    ( cd "$directory" &&
        timeout --foreground --kill-after=10s 600s \
            "${COMPILER_PREFIX[@]}" "$COMPILER" compile "$source" "$TMP_DIR/$name" --fast \
            ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork \
            >"$TMP_DIR/$name.compile.log" 2>&1 ) || {
        tail -c 32768 "$TMP_DIR/$name.compile.log" >&2
        echo "FAIL: $name did not compile" >&2
        exit 1
    }
    local output
    output="$(timeout --foreground --kill-after=5s 120s "$TMP_DIR/$name" 2>&1)" || {
        printf '%s\n' "$output" >&2
        echo "FAIL: $name exited non-zero" >&2
        exit 1
    }
    printf '%s\n' "$output" | grep -Fxq "$expected" || {
        printf '%s\n' "$output" >&2
        echo "FAIL: $name did not report: $expected" >&2
        exit 1
    }
    echo "$expected"
}

# 2. Pluggability: an external ROCm backend needs only seen/compute.
run_project rocm-mock "$ROOT_DIR/tests/fixtures/wp12-rocm-mock" src/main.seen \
    "PASS: an external ROCm backend registers against seen/compute without editing it"
if readelf -d "$TMP_DIR/rocm-mock" | grep -Eq 'NEEDED.*(vulkan|cuda)'; then
    echo "FAIL: the ROCm mock links a vendor runtime" >&2
    exit 1
fi

# 3. Each package's own CPU-side contracts, from inside the package.
run_project enum-collision "$ROOT_DIR/packages/seen_compute" tests/qualified_enum_variant_collision.seen \
    "PASS: qualified enum backend collisions preserve owning tags and typed calls"
run_project repr-c-store "$ROOT_DIR/packages/seen_vulkan_compute" tests/repr_c_local_field_store.seen \
    "PASS: native repr(C) local and nested field stores preserve original aggregate storage"
( cd "$ROOT_DIR/packages/seen_cuda" &&
    timeout --foreground --kill-after=10s 600s \
        "${COMPILER_PREFIX[@]}" "$COMPILER" check tests/cuda_stream_launch_token_api.seen \
        >"$TMP_DIR/cuda-check.log" 2>&1 ) || {
    cat "$TMP_DIR/cuda-check.log" >&2
    echo "FAIL: seen/cuda stream launch token API does not check" >&2
    exit 1
}
echo "PASS: seen/cuda checks its stream launch token API"

# 4. All three pack as independent packages.
[ -x "$PACKAGE_CLIENT" ] || { echo "FAIL: package client is unavailable at $PACKAGE_CLIENT" >&2; exit 1; }
CLIENT_VERSION=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["components"]["package_client"]["version"])' \
    "$ROOT_DIR/releases/compatibility-manifest.json")
for package in seen_compute seen_vulkan_compute seen_cuda; do
    "$PACKAGE_CLIENT" --expect-version "$CLIENT_VERSION" pack "$ROOT_DIR/packages/$package" \
        --output "$TMP_DIR/$package-0.1.0.tar.gz" >"$TMP_DIR/$package.pack.log" 2>&1 || {
        cat "$TMP_DIR/$package.pack.log" >&2
        echo "FAIL: $package did not pack" >&2
        exit 1
    }
done
for package in seen_compute seen_vulkan_compute seen_cuda; do
    tar -tzf "$TMP_DIR/$package-0.1.0.tar.gz" >"$TMP_DIR/$package.contents"
    for required in Seen.toml README.md LICENSE; do
        grep -Fxq "$required" "$TMP_DIR/$package.contents" || {
            echo "FAIL: $package archive omitted $required" >&2
            exit 1
        }
    done
    while IFS= read -r module; do
        grep -Fxq "$module" "$TMP_DIR/$package.contents" || {
            echo "FAIL: $package archive omitted $module" >&2
            exit 1
        }
    done < <(sed -n 's/^ *"\(src\/[a-z_0-9]*\.seen\)",\{0,1\}$/\1/p' "$ROOT_DIR/packages/$package/Seen.toml")
done
echo "PASS: seen/compute, seen/vulkan-compute and seen/cuda pack independently"
echo "PASS: 0.24 WP-12 GPU runtime packages"
