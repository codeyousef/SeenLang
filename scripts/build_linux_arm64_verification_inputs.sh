#!/usr/bin/env bash
# Build current-source ARM ELF inputs; this is not native qualification.
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/.." && pwd -P)"
SELF="$ROOT_DIR/scripts/build_linux_arm64_verification_inputs.sh"
CHECKER="$ROOT_DIR/scripts/ci_linux_arm64_inputs.py"
fail() { printf 'linux-arm64-inputs: %s\n' "$*" >&2; exit 126; }

if [ "${SEEN_ARM_INPUTS_INNER:-0}" != 1 ]; then
    CANDIDATE="" OUTPUT=""
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --candidate) [ "$#" -ge 2 ] && [ -z "$CANDIDATE" ] || fail 'expected one --candidate DIR'; CANDIDATE=$2; shift 2 ;;
            --output) [ "$#" -ge 2 ] && [ -z "$OUTPUT" ] || fail 'expected one --output ARCHIVE'; OUTPUT=$2; shift 2 ;;
            *) fail 'usage: build_linux_arm64_verification_inputs.sh --candidate DIR --output ARCHIVE' ;;
        esac
    done
    [ -n "$CANDIDATE" ] && [ -n "$OUTPUT" ] || fail '--candidate and --output are required'
    case "$(uname -s):$(uname -m)" in Linux:x86_64|Linux:amd64) ;; *) fail 'cross-build requires Linux x64 bootstrap host' ;; esac
    # Do not silently use the compiler fallback's guessed sysroot locations.
    [[ "${SEEN_LINUX_ARM64_SYSROOT:-}" =~ ^/[a-zA-Z0-9_./-]*$ ]] &&
        [ -d "$SEEN_LINUX_ARM64_SYSROOT" ] ||
        fail 'SEEN_LINUX_ARM64_SYSROOT must name an existing absolute shell-safe sysroot'
    if [ -n "${SEEN_LINUX_ARM64_GCC_TOOLCHAIN:-}" ]; then
        [[ "$SEEN_LINUX_ARM64_GCC_TOOLCHAIN" =~ ^/[a-zA-Z0-9_./-]+$ ]] &&
            [ -d "$SEEN_LINUX_ARM64_GCC_TOOLCHAIN" ] ||
            fail 'SEEN_LINUX_ARM64_GCC_TOOLCHAIN must name an existing absolute shell-safe toolchain'
    fi
    export SEEN_ARM_INPUTS_CANDIDATE="$CANDIDATE" SEEN_ARM_INPUTS_OUTPUT="$OUTPUT"
    export SEEN_STAGE_BUILDER="$CANDIDATE/seen" SEEN_STAGE_BUILDER_ONLY=1
    export SEEN_STAGE_BUILDER_PACKAGE_CLIENT="$CANDIDATE/seen-pkg" SEEN_PACKAGE_CLIENT="$CANDIDATE/seen-pkg"
    export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR" SEEN_ARM_INPUTS_INNER=1
    python3 - "$ROOT_DIR" "$CANDIDATE" "$OUTPUT" <<'PY'
import sys
from pathlib import Path
sys.path.insert(0, str(Path(sys.argv[1]) / "scripts"))
import ci_linux_arm64_inputs as inputs
root, candidate, output = map(Path, sys.argv[1:])
inputs.candidate.ignored_output(root, output)
inputs.binding(root, candidate)
PY
    # Routing is not attestation: safe_rebuild derives live RAM limits and
    # creates the scope-bound serializer independently of the inner marker.
    exec bash "$ROOT_DIR/scripts/safe_rebuild.sh" --regression-script "$SELF"
fi

[ "$#" -eq 0 ] || fail 'inner build does not accept arguments'
CANDIDATE="${SEEN_ARM_INPUTS_CANDIDATE:?missing candidate routing}"
OUTPUT="${SEEN_ARM_INPUTS_OUTPUT:?missing output routing}"
[ "${COMPILER:-}" = "$CANDIDATE/seen" ] || fail 'regression builder differs from the exact candidate'
if [ "${SEEN_CAPPED_REGRESSION_SCOPE:-}" != linux-arm64-inputs ]; then
    exec bash "$ROOT_DIR/scripts/run_capped_regression.sh" linux-arm64-inputs \
        --compiler "$CANDIDATE/seen" -- bash "$SELF"
fi
bash "$ROOT_DIR/scripts/run_capped_regression.sh" --verify-active linux-arm64-inputs --compiler "$CANDIDATE/seen"
# The canonical verifier reads cgroup/kernel/serializer state rather than trusting markers.
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
export SEEN_PACKAGE_CLIENT="$CANDIDATE/seen-pkg"
export GOMAXPROCS=1 GOFLAGS='-p=1' SEEN_JOBS=1 SEEN_OPT_JOBS=1
export RAYON_NUM_THREADS=1 OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 MKL_NUM_THREADS=1
export NUMEXPR_NUM_THREADS=1 VECLIB_MAXIMUM_THREADS=1 BLIS_NUM_THREADS=1
export CARGO_BUILD_JOBS=1 RUST_TEST_THREADS=1 RPM_BUILD_NCPUS=1
export SEEN_LLD_THREADS=1 SEEN_THINLTO_JOBS=1
[ "${SEEN_MAIN_VMEM_KB:?}" -ge 524288 ] || fail 'live main cap cannot support the bounded package-client builder'
SEEN_PACKAGE_CLIENT_VMEM_KB=$SEEN_OPT_VMEM_KB
[ "$SEEN_PACKAGE_CLIENT_VMEM_KB" -le "$SEEN_MAIN_VMEM_KB" ] || SEEN_PACKAGE_CLIENT_VMEM_KB=$SEEN_MAIN_VMEM_KB
export SEEN_PACKAGE_CLIENT_VMEM_KB

work="$(mktemp -d "$SEEN_ARTIFACT_ROOT/linux-arm64-inputs.XXXXXXXX")"
mkdir "$work/build" "$work/proof"
# Bound temporary compiler IR and proof/log files; main_compiler's optimized
# textual IR exceeds 64 MiB, so cap single files at 512 MiB instead of 64 MiB.
ulimit -S -f 524288
cleanup() {
    local status=$?
    trap - EXIT
    printf '%s\n' "$status" > "$work/proof/exit-status"
    if [ "$status" -ne 0 ]; then
        for log_name in compiler.log client.log link-c.log link-cpp.log; do
            if [ -s "$work/proof/$log_name" ]; then
                printf '=== ARM cross-build %s tail ===\n' "$log_name" >&2
                tail -n 60 "$work/proof/$log_name" >&2 || true
            fi
        done
    fi
    rm -rf -- "$work/build"
    printf 'ARM cross-build proof (not native qualification): %s\n' "$work/proof" >&2
    exit "$status"
}
trap cleanup EXIT
cd "$ROOT_DIR"
binding() {
    python3 - "$ROOT_DIR" "$CANDIDATE" <<'PY'
import sys
from pathlib import Path
sys.path.insert(0, str(Path(sys.argv[1]) / "scripts"))
import ci_linux_arm64_inputs as inputs
print(inputs.encode(inputs.binding(Path(sys.argv[1]), Path(sys.argv[2]))).decode(), end="")
PY
}
binding > "$work/proof/before.json"
record_scope() {
    python3 - "$ROOT_DIR" "$1" <<'PY'
import sys
from pathlib import Path
sys.path.insert(0, str(Path(sys.argv[1]) / "scripts"))
import ci_bootstrap_candidate as candidate
from ci_candidate_io import publish_json
publish_json(Path(sys.argv[2]), candidate.live_scope(Path(sys.argv[1])))
PY
}
record_scope "$work/proof/scope-before.json"
# Ubuntu's GNU cross packages retain absolute /usr/aarch64-linux-gnu library
# paths. They need a filesystem sysroot, not the target's installation prefix.
# Exercise C and C++ runtime linking before the unchanged full compiler build;
# object-only checks cannot discover a malformed libc/libm linker-script root.
cross_link_args=(--target=aarch64-unknown-linux-gnu "--sysroot=$SEEN_LINUX_ARM64_SYSROOT" -fuse-ld=lld -pthread)
if [ -n "${SEEN_LINUX_ARM64_GCC_TOOLCHAIN:-}" ]; then
    cross_link_args+=("--gcc-toolchain=$SEEN_LINUX_ARM64_GCC_TOOLCHAIN")
fi
printf '%s\n' '#include <stdio.h>' \
    'int main(void) { return puts("seen-arm64-link") < 0; }' > "$work/build/link.c"
printf '%s\n' '#include <string>' \
    'int main(int argc, char **argv) { (void)argv; return std::to_string(argc).empty(); }' > "$work/build/link.cpp"
for language in c cpp; do
    driver=clang
    if [ "$language" = cpp ]; then driver=clang++; fi
    "$driver" "${cross_link_args[@]}" "$work/build/link.$language" -o "$work/build/link-$language" \
        > "$work/proof/link-$language.log" 2>&1 || fail "ARM64 $language runtime cross-link failed"
    LC_ALL=C readelf --file-header "$work/build/link-$language" > "$work/proof/link-$language.elf"
    grep -Eq 'Machine:[[:space:]]+AArch64' "$work/proof/link-$language.elf" ||
        fail "ARM64 $language runtime cross-link produced the wrong architecture"
done
version="$(python3 - "$ROOT_DIR" <<'PY'
import sys
from pathlib import Path
sys.path.insert(0, str(Path(sys.argv[1]) / "scripts"))
from ci_linux_arm64_inputs import source_version
print(source_version(Path(sys.argv[1])))
PY
)"
compile=(bash "$ROOT_DIR/scripts/run_attested_seen.sh" "$CANDIDATE/seen"
    compile "$ROOT_DIR/compiler_seen/src/main_compiler.seen" "$work/build/seen"
    --target=linux-arm64 --fast --no-cache)
client=(bash "$ROOT_DIR/scripts/build_package_client.sh" --version "$version"
    --goos linux --goarch arm64 --output "$work/build/seen-pkg")
{
    printf 'sysroot=%q\ngcc_toolchain=%q\n' "$SEEN_LINUX_ARM64_SYSROOT" "${SEEN_LINUX_ARM64_GCC_TOOLCHAIN:-}"
    printf '%q ' "${compile[@]}"; printf '\n'
    printf '%q ' "${client[@]}"; printf '\n'
} > "$work/proof/commands.log"
# The attested runner selects exactly one supported serial-worker flag family.
# Preserve genuine compiler/toolchain failures; never repair emitted IR or source.
"${compile[@]}" > "$work/proof/compiler.log" 2>&1
"${client[@]}" > "$work/proof/client.log" 2>&1
record_scope "$work/proof/scope-after.json"
cmp -- "$work/proof/scope-before.json" "$work/proof/scope-after.json" || fail 'live scope changed during cross-build'
binding > "$work/proof/after.json"
cmp -- "$work/proof/before.json" "$work/proof/after.json" || fail 'source or candidate changed during cross-build'
python3 "$CHECKER" create --root "$ROOT_DIR" --candidate "$CANDIDATE" \
    --compiler "$work/build/seen" --client "$work/build/seen-pkg" --output "$OUTPUT"
printf 'Created cross-built-unverified Linux ARM64 inputs: %s\n' "$OUTPUT"
