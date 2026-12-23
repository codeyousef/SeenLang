#!/usr/bin/env bash
# Provision the exact Ubuntu-hosted tools required by the contained CI gate.

set -euo pipefail
ROOT_DIR=$(cd -P -- "${BASH_SOURCE[0]%/*}/.." && pwd -P)
cd -- "$ROOT_DIR"

fail() {
    echo "ci-host-provision: core.001a.invalid: $*" >&2
    exit 1
}

[ "${GITHUB_ACTIONS:-}" = "true" ] ||
    fail "provisioning is restricted to GitHub Actions"
[ "${RUNNER_OS:-}" = "Linux" ] || fail "Linux runner is required"
case "${RUNNER_TEMP:-}" in
    /*) ;;
    *) fail "RUNNER_TEMP must be absolute" ;;
esac
case "$RUNNER_TEMP" in
    *:*|*$'\n'*|*$'\r'*) fail "RUNNER_TEMP contains an unsafe character" ;;
esac
[ -n "${GITHUB_ENV:-}" ] && [ "${GITHUB_ENV#/}" != "$GITHUB_ENV" ] ||
    fail "GITHUB_ENV must be absolute"
[ -n "${GITHUB_PATH:-}" ] && [ "${GITHUB_PATH#/}" != "$GITHUB_PATH" ] ||
    fail "GITHUB_PATH must be absolute"
[ -f /etc/os-release ] || fail "runner OS identity is unavailable"
# shellcheck source=/etc/os-release
source /etc/os-release
[ "${ID:-}" = "ubuntu" ] && [ "${VERSION_ID:-}" = "24.04" ] ||
    fail "Ubuntu 24.04 runner is required"

spirv_package_version=$(python3 -c 'import json; from pathlib import Path; print(json.loads(Path("docs/architecture/spirv-toolchain.json").read_text())["profiles"]["linux-x86_64"]["package_version"])')
llvm_package_version=$(python3 -c 'import json; from pathlib import Path; print(json.loads(Path("docs/architecture/amdgpu-toolchain.json").read_text())["profiles"]["linux-x86_64"]["package_version"])')

finite_tsan_packages=()
case "${SEEN_PREPARE_FINITE_TSAN_SDK:-0}" in
    0) ;;
    1) finite_tsan_packages=("llvm-20-dev=$llvm_package_version" cmake ninja-build gnupg patch) ;;
    *) fail "SEEN_PREPARE_FINITE_TSAN_SDK must be 0 or 1" ;;
esac
# The WP-11 package contracts (core-3) run against the real system libraries.
media_packages=()
case "${SEEN_PREPARE_MEDIA_SDK:-0}" in
    0) ;;
    1) media_packages=(liblua5.4-dev libopenal-dev libxcb1-dev libasound2-dev libpipewire-0.3-dev
        libevdev-dev libinput-dev libudev-dev libwayland-dev libwayland-bin wayland-protocols
        pkg-config xvfb gcc-mingw-w64-x86-64 curl cmake ninja-build) ;;
    *) fail "SEEN_PREPARE_MEDIA_SDK must be 0 or 1" ;;
esac
# Remove unrelated preinstalled third-party apt sources (e.g. packages.microsoft.com)
# whose transient 403/5xx responses can abort apt-get update even though none of
# the pinned Ubuntu/LLVM toolchain packages come from them.
sudo -n rm -f /etc/apt/sources.list.d/microsoft-prod.list \
    /etc/apt/sources.list.d/microsoft-prod.sources
apt_update_ok=0
for apt_attempt in 1 2 3; do
    if sudo -n apt-get update; then
        apt_update_ok=1
        break
    fi
    if [ "$apt_attempt" -lt 3 ]; then
        echo "ci-host-provision: retrying apt-get update (attempt $((apt_attempt + 1))/3)" >&2
        sleep 5
    fi
done
[ "$apt_update_ok" = 1 ] || fail "apt-get update failed after retries"
sudo -n apt-get install --yes --no-install-recommends \
    bubblewrap ripgrep strace gdb libvulkan-dev mesa-vulkan-drivers libc6-dev-arm64-cross \
    "llvm-20=$llvm_package_version" "clang-20=$llvm_package_version" "lld-20=$llvm_package_version" \
    "libllvm20=$llvm_package_version" "libclang-rt-20-dev=$llvm_package_version" "spirv-tools=$spirv_package_version" \
    "${finite_tsan_packages[@]}" "${media_packages[@]}"
python3 scripts/check_gpu_amdgpu_toolchain.py >/dev/null || fail "pinned LLVM AMDGPU toolchain identity differs"
[ -x /usr/bin/spirv-val ] || fail "SPIR-V validator was not installed"
python3 scripts/check_gpu_spirv_toolchain.py >/dev/null || fail "pinned SPIR-V toolchain identity differs"
ptx_root="$RUNNER_TEMP/seen-ptx-toolchain"
mkdir -p -- "$ptx_root"
python3 scripts/install_gpu_ptx_toolchain.py "$ptx_root/ptxas" || fail "pinned PTX assembler installation failed"
printf 'SEEN_PTXAS=%s\n' "$ptx_root/ptxas" >> "$GITHUB_ENV"

[ -x /usr/bin/bwrap ] || fail "Bubblewrap was not installed"
[ "$(command -v rg || true)" = "/usr/bin/rg" ] || fail "ripgrep was not installed"
[ -x /usr/bin/strace ] || fail "strace SDK-discovery observer was not installed"
[ -x /usr/bin/gdb ] || fail "gdb for the source-level debugging regression was not installed"
[ -e /usr/lib/x86_64-linux-gnu/libvulkan.so ] ||
    fail "Vulkan development linker input was not installed"
[ -x /usr/sbin/apparmor_parser ] || fail "AppArmor parser is unavailable"
[ -x /usr/bin/nm ] || fail "nm is unavailable"
[ -x /usr/bin/readelf ] || fail "readelf is unavailable"
[ -x /usr/bin/cc ] || fail "C compiler is unavailable"

llvm_root="$RUNNER_TEMP/seen-llvm-20/bin"
mkdir -p -- "$llvm_root"
for llvm_tool in clang clang++ opt llvm-as llvm-link llc lli llvm-profdata \
    llvm-cov llvm-nm llvm-ar llvm-dis llvm-objdump ld.lld lld wasm-ld; do

    versioned_tool="/usr/bin/${llvm_tool}-20"
    [ -x "$versioned_tool" ] ||
        fail "pinned LLVM 20 tool is unavailable: $versioned_tool"
    ln -s "$versioned_tool" "$llvm_root/$llvm_tool" ||
        fail "could not expose pinned LLVM 20 tool: $llvm_tool"
done
case "$("$llvm_root/llvm-as" --version | sed -n '1,2p')" in
    *'LLVM version 20.'*) ;;
    *) fail "LLVM assembler is not the pinned major version 20" ;;
esac
printf '%s\n' "$llvm_root" >> "$GITHUB_PATH"
PATH="$llvm_root:$PATH"
export PATH

mkdir -p -- "$ROOT_DIR/.seen/toolchains"
work_root=$(mktemp -d "$ROOT_DIR/.seen/toolchains/ci-host.XXXXXX") ||
    fail "could not create project-local provisioning root"
cleanup() {
    local status=$?
    case "$work_root" in
        "$ROOT_DIR"/.seen/toolchains/ci-host.*)
            [ -d "$work_root" ] && [ ! -L "$work_root" ] &&
                rm -rf -- "$work_root"
            ;;
        *) return 1 ;;
    esac
    return "$status"
}
trap cleanup EXIT


bash "$ROOT_DIR/scripts/ci_linux_namespace_preflight.sh" "$work_root"

if [ "${SEEN_PREPARE_MEDIA_SDK:-0}" = 1 ]; then
    sdl_root="$work_root/sdl3"
    mkdir -- "$sdl_root"
    SEEN_MEMORY_GUARD_RSS_KB=2097152 bash scripts/run_capped_regression.sh --platform seen-ci-sdl3 -- \
        timeout --kill-after=5s 600s bash scripts/build_ci_sdl3.sh "$sdl_root" ||
        fail "pinned SDL3 build failed"
    sudo -n cp -a -- "$sdl_root"/lib/libSDL3.so* /usr/lib/x86_64-linux-gnu/
    sudo -n ldconfig
fi

# SDK compilation and the conditional loader-only bridge must not precede
# aggregate containment. The platform runner freshly admits this 2 GiB ceiling,
# verifies swap/task controls, and maps all compiler scratch into the project.
compat_root=$(mktemp -d "$ROOT_DIR/.seen/toolchains/ci-bootstrap-compat.XXXXXX") ||
    fail "could not create bootstrap compatibility root"
if ! SEEN_MEMORY_GUARD_RSS_KB=2097152 SEEN_MEMORY_GUARD_CGROUP_STOP_KB=2097152 \
    SEEN_MAIN_VMEM_KB=2097152 SEEN_OPT_VMEM_KB=1048576 SEEN_MEMORY_LIMIT_BYTES=2147483648 \
    bash "$ROOT_DIR/scripts/verify_ci_native_host_inputs.sh" "$compat_root"; then
    rm -rf -- "$compat_root"
    fail "scoped native host input verification failed"
fi
if [ -f "$compat_root/libSDL3.so.0" ]; then
    printf 'LD_LIBRARY_PATH=%s\n' "$compat_root" >> "$GITHUB_ENV"
    printf 'LIBRARY_PATH=%s\n' "$compat_root" >> "$GITHUB_ENV"
else
    rmdir -- "$compat_root"
fi

# Noble ships the official validator as a static archive, not the shared C ABI
# required by opt-in runtime artifact validation. Relink those exact pinned
# vendor bytes; do not replace validation with a CLI success or a local shim.
validator_root=$(mktemp -d "$PWD/.seen/toolchains/ci-spirv-validator.XXXXXX") ||
    fail "could not create the runtime validator installation root"
timeout --kill-after=5s 30s python3 tests/gpu_artifacts/spirv_validator_install_contract.py "$validator_root"
if ! SEEN_MEMORY_GUARD_RSS_KB=2097152 \
    bash scripts/run_capped_regression.sh --platform seen-spirv-validator-sdk -- \
        timeout --kill-after=5s 360s python3 scripts/install_gpu_spirv_validator.py \
        "$validator_root/libSPIRV-Tools-shared.so" > "$validator_root/install.log"; then
    cat -- "$validator_root/install.log" >&2
    fail "pinned official runtime validator installation failed"
fi
# Install through the normal loader cache, not a global SDK LD_LIBRARY_PATH:
# CPU-only compiler processes must not probe a GPU SDK directory on startup.
sudo -n install -m 0755 -- "$validator_root/libSPIRV-Tools-shared.so" \
    /usr/local/lib/libSPIRV-Tools-shared.so
sudo -n ldconfig

# Only core and async consume TSan; the non-TSan runtime corpus keeps stock resources.
if [ "${SEEN_PREPARE_FINITE_TSAN_SDK:-0}" = 1 ]; then
    sdk_output="$work_root/finite-tsan-manifest"
    bash "$ROOT_DIR/scripts/install_finite_tsan_sdk.sh" --output "$sdk_output" ||
        fail "authenticated finite TSan SDK provisioning failed"
    sdk_publication=$(python3 - "$sdk_output" "$ROOT_DIR" <<'PY'
import json, re, sys
from pathlib import Path
sys.path.insert(0, str(Path(sys.argv[2]) / 'scripts'))
import finite_tsan_sdk as sdk
record = json.loads(Path(sys.argv[1]).read_text())
sdk.require(set(record) == {'manifest', 'sha256'} and
            re.fullmatch('[0-9a-f]{64}', record['sha256']), 'invalid SDK publication')
manifest = sdk.safe_path(Path(record['manifest']))
sdk.validate(manifest, source_auth=True, manifest_sha256=record['sha256'])
print(manifest)
print(record['sha256'])
PY
    ) || fail "finite TSan SDK publication validation failed"
    sdk_manifest=${sdk_publication%$'\n'*}
    sdk_manifest_sha=${sdk_publication##*$'\n'}
    printf 'SEEN_TSAN_SDK_MANIFEST=%s\nSEEN_TSAN_SDK_MANIFEST_SHA256=%s\n' \
        "$sdk_manifest" "$sdk_manifest_sha" >> "$GITHUB_ENV"
fi


echo "PASS: Ubuntu CI host tools, scoped Bubblewrap namespace, and bootstrap compatibility"
