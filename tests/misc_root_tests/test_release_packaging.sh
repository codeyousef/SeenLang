#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSION=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["release_version"])' \
    "$ROOT_DIR/releases/compatibility-manifest.json")
TMP_DIR="$(mktemp -d /tmp/seen_release_packaging.XXXXXX)"

cleanup() {
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT

FAKE_COMPILER="$TMP_DIR/seen"
printf '#!/usr/bin/env bash\nVERSION=%q\n' "$VERSION" > "$FAKE_COMPILER"
cat >> "$FAKE_COMPILER" <<'FAKE_EOF'
set -euo pipefail

case "${1:-}" in
    --version)
        echo "Seen $VERSION"
        ;;
    pkg)
        [[ -f "$(dirname "$0")/compatibility-manifest.json" ]] || {
            echo "missing compatibility manifest" >&2
            exit 78
        }
        case "${2:-}" in
            prebuild)
                artifact_dir="${4:-}"
                if [[ -z "$artifact_dir" ]]; then
                    echo "missing artifact dir" >&2
                    exit 1
                fi
                mkdir -p "$artifact_dir/objects"
                printf 'objects/module_0.o\t%s\n' "${3:-}/src/value.seen" > "$artifact_dir/objects.tsv"
                printf 'release_prebuild_value\t%s\n' "${3:-}/src/value.seen" > "$artifact_dir/interface.index.tsv"
                printf 'fake object\n' > "$artifact_dir/objects/module_0.o"
                ;;
            *)
                echo "Usage: seen pkg fetch [project-dir-or-manifest]"
                echo "       seen pkg pack [project-dir-or-manifest] [output]"
                echo "       seen pkg prebuild [project-dir-or-manifest] [output-dir]"
                echo "       seen pkg publish <registry-dir> [project-dir-or-manifest]"
                ;;
        esac
        ;;
    check)
        [[ -f "$(dirname "$0")/compatibility-manifest.json" ]] || {
            echo "missing compatibility manifest" >&2
            exit 78
        }
        test -f "${2:-}"
        ;;
    compile)
        [[ -f "$(dirname "$0")/compatibility-manifest.json" ]] || {
            echo "missing compatibility manifest" >&2
            exit 78
        }
        output="${3:-}"
        if [[ -z "$output" ]]; then
            echo "missing output" >&2
            exit 1
        fi
        cat > "$output" <<'OUT_EOF'
#!/usr/bin/env bash
echo release smoke
OUT_EOF
        chmod +x "$output"
        ;;
    *)
        echo "Usage: seen <check|compile|pkg>"
        exit 1
        ;;
esac
FAKE_EOF
chmod +x "$FAKE_COMPILER"

FAKE_PACKAGE_CLIENT="$TMP_DIR/seen-pkg"
printf '#!/usr/bin/env bash\nVERSION=%q\n' "$VERSION" > "$FAKE_PACKAGE_CLIENT"
cat >> "$FAKE_PACKAGE_CLIENT" <<'PKG_EOF'
set -euo pipefail
if [[ "${1:-}" == "--expect-version" && "${2:-}" == "$VERSION" && "${3:-}" == "version" ]]; then
    echo "seen-pkg $VERSION"
    exit 0
fi
echo "fake seen package client"
PKG_EOF
printf '# path\tgithub.com/SeenLang/SeenLang/tools/seen-pkg/cmd/seen-pkg\n' >> "$FAKE_PACKAGE_CLIENT"
printf '# build\tCGO_ENABLED=0\n' >> "$FAKE_PACKAGE_CLIENT"
printf '# build\tGOARCH=amd64\n' >> "$FAKE_PACKAGE_CLIENT"
printf '# build\tGOOS=linux\n' >> "$FAKE_PACKAGE_CLIENT"
printf '# build\tGOAMD64=v1\n' >> "$FAKE_PACKAGE_CLIENT"
chmod +x "$FAKE_PACKAGE_CLIENT"

PACKAGING_TOOL_PATH="$TMP_DIR/packaging_tool_path"
mkdir -p "$PACKAGING_TOOL_PATH"
cat > "$PACKAGING_TOOL_PATH/strip" <<'STRIP_EOF'
#!/usr/bin/env bash
set -euo pipefail
if [[ "$(basename "${1:-}")" == "seen-pkg" ]]; then
    sed -i '/GOAMD64=/d' "$1"
fi
STRIP_EOF
chmod +x "$PACKAGING_TOOL_PATH/strip"

DIST_DIR="$TMP_DIR/dist"
ARTIFACT_CACHE_ROOT="$TMP_DIR/artifact-cache"
mkdir -p "$DIST_DIR"
printf 'stale release artifact\n' > "$DIST_DIR/seen-0.9.2-linux-x64.tar.gz"

PATH="$PACKAGING_TOOL_PATH:$PATH" SEEN_PACKAGE_CLIENT_BIN="$FAKE_PACKAGE_CLIENT" \
SEEN_RELEASE_ARTIFACT_CACHE_ROOT="$ARTIFACT_CACHE_ROOT" "$ROOT_DIR/scripts/build_release.sh" \
    --version "$VERSION" \
    --output-dir "$DIST_DIR" \
    --compiler "$FAKE_COMPILER" \
    --cpu-baseline x86-64 \
    --artifact-suffix linux-x64 \
    --skip-verify >/dev/null

rm -rf "$DIST_DIR"
mkdir -p "$DIST_DIR"
PATH="$PACKAGING_TOOL_PATH:$PATH" SEEN_PACKAGE_CLIENT_BIN="$FAKE_PACKAGE_CLIENT" \
SEEN_RELEASE_ARTIFACT_CACHE_ROOT="$ARTIFACT_CACHE_ROOT" "$ROOT_DIR/scripts/build_release.sh" \
    --version "$VERSION" \
    --output-dir "$DIST_DIR" \
    --compiler "$FAKE_COMPILER" \
    --cpu-baseline x86-64 \
    --artifact-suffix linux-x64 \
    --skip-verify >/dev/null

if [[ -e "$DIST_DIR/seen-0.9.2-linux-x64.tar.gz" ]]; then
    echo "release artifact cache restored a stale version" >&2
    exit 1
fi

TARBALL="$DIST_DIR/seen-$VERSION-linux-x64.tar.gz"
test -f "$TARBALL"
COMPILER_COMPONENT="$DIST_DIR/seen-compiler-$VERSION-linux-x64"
test -x "$COMPILER_COMPONENT"
RUNTIME_COMPONENT="$DIST_DIR/seen-runtime-$VERSION-linux-x64.tar.gz"
test -f "$RUNTIME_COMPONENT"
tar -tzf "$TARBALL" > "$TMP_DIR/installer-archive-contents.txt"
tar -tzf "$RUNTIME_COMPONENT" > "$TMP_DIR/runtime-component-contents.txt"
if grep -Eq '/runtime/.*\.(o|sig|a)$' \
    "$TMP_DIR/installer-archive-contents.txt"; then
    echo "release installer archive contains generated runtime objects" >&2
    exit 1
fi
if grep -Eq '\.(o|sig|a)$' "$TMP_DIR/runtime-component-contents.txt"; then
    echo "signed runtime component contains generated runtime objects" >&2
    exit 1
fi
grep -Fqx \
    "seen-$VERSION-linux-x64/lib/seen/runtime/cuda/src/seen_cuda.cu" \
    "$TMP_DIR/installer-archive-contents.txt"
grep -Fqx \
    'seen_runtime/cuda/src/seen_cuda.cu' \
    "$TMP_DIR/runtime-component-contents.txt"
tar -xOf "$TARBALL" \
    "seen-$VERSION-linux-x64/bin/compatibility-manifest.json" \
    > "$TMP_DIR/packaged-compatibility-manifest.json"
cmp -s "$TMP_DIR/packaged-compatibility-manifest.json" \
    "$ROOT_DIR/releases/compatibility-manifest.json"

"$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" --cpu-baseline x86-64 "$TARBALL" >/dev/null

GO_SCAN_PATH="$TMP_DIR/go_scan_path"
mkdir -p "$GO_SCAN_PATH"
for tool in awk bash tar gzip find head grep mktemp rm cat chmod basename dirname mkdir sed; do
    tool_path="$(command -v "$tool")"
    ln -s "$tool_path" "$GO_SCAN_PATH/$tool"
done
cat > "$GO_SCAN_PATH/file" <<'FILE_EOF'
#!/usr/bin/env bash
if [[ "$(basename "$1")" == "seen-pkg" ]]; then
    echo "$1: ELF 64-bit LSB executable"
else
    echo "$1: POSIX shell script"
fi
FILE_EOF
cat > "$GO_SCAN_PATH/objdump" <<'OBJDUMP_EOF'
#!/usr/bin/env bash
if [[ " $* " != *" --insn-width=16 "* ]]; then
    echo "missing full x86 instruction width" >&2
    exit 1
fi
symbol="${MOCK_AVX_SYMBOL:-runtime.asyncPreempt.abi0}"
printf '0000000000000000 <%s>:\n' "$symbol"
if [[ "${MOCK_EMIT_EVEX:-0}" == "1" ]]; then
    printf '  0:\t62 f3 75 08 25 d0 ff\tvpternlogd $0xff,%%xmm0,%%xmm1,%%xmm2\n'
elif [[ "${MOCK_EMIT_AVX:-1}" == "1" ]]; then
    printf '  0:\t62 f1 fe 48 6f 08\tvmovdqu64 (%%rax),%%zmm1\n'
else
    printf '  0:\t90\tnop\n'
fi
OBJDUMP_EOF
chmod +x "$GO_SCAN_PATH/file" "$GO_SCAN_PATH/objdump"

PATH="$GO_SCAN_PATH" \
    "$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" \
    --cpu-baseline x86-64 "$TARBALL" >/dev/null

GO_V4_DIR="$TMP_DIR/go-v4"
mkdir -p "$GO_V4_DIR"
tar -xzf "$TARBALL" -C "$GO_V4_DIR"
GO_V4_PACKAGE="$GO_V4_DIR/seen-$VERSION-linux-x64"
sed -i 's/GOAMD64=v1/GOAMD64=v4/' "$GO_V4_PACKAGE/bin/seen-pkg"
GO_V4_TARBALL="$TMP_DIR/seen-go-v4.tar.gz"
tar -czf "$GO_V4_TARBALL" -C "$GO_V4_DIR" "$(basename "$GO_V4_PACKAGE")"
set +e
go_v4_output="$(MOCK_EMIT_AVX=0 PATH="$GO_SCAN_PATH" \
    "$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" \
    --cpu-baseline x86-64 "$GO_V4_TARBALL" 2>&1)"
go_v4_status=$?
set -e
if [[ "$go_v4_status" -eq 0 ]]; then
    echo "release verifier accepted a GOAMD64=v4 helper for x86-64" >&2
    exit 1
fi
if ! grep -Fq 'Package-client Go CPU baseline is incompatible with x86-64' <<<"$go_v4_output"; then
    echo "$go_v4_output" >&2
    echo "release verifier did not report the incompatible Go CPU baseline" >&2
    exit 1
fi

GO_DUPLICATE_DIR="$TMP_DIR/go-duplicate"
mkdir -p "$GO_DUPLICATE_DIR"
tar -xzf "$TARBALL" -C "$GO_DUPLICATE_DIR"
GO_DUPLICATE_PACKAGE="$GO_DUPLICATE_DIR/seen-$VERSION-linux-x64"
printf '# build\tGOAMD64=v4\n' >> "$GO_DUPLICATE_PACKAGE/bin/seen-pkg"
GO_DUPLICATE_TARBALL="$TMP_DIR/seen-go-duplicate.tar.gz"
tar -czf "$GO_DUPLICATE_TARBALL" -C "$GO_DUPLICATE_DIR" "$(basename "$GO_DUPLICATE_PACKAGE")"
set +e
go_duplicate_output="$(MOCK_EMIT_AVX=0 PATH="$GO_SCAN_PATH" \
    "$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" \
    --cpu-baseline x86-64 "$GO_DUPLICATE_TARBALL" 2>&1)"
go_duplicate_status=$?
set -e
if [[ "$go_duplicate_status" -eq 0 ]]; then
    echo "release verifier accepted conflicting GOAMD64 build metadata" >&2
    exit 1
fi
if ! grep -Fq 'Package-client Go CPU baseline is incompatible with x86-64' \
    <<<"$go_duplicate_output"; then
    echo "$go_duplicate_output" >&2
    echo "release verifier did not reject conflicting GOAMD64 build metadata" >&2
    exit 1
fi

set +e
go_unapproved_output="$(MOCK_AVX_SYMBOL=example.bad PATH="$GO_SCAN_PATH" \
    "$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" \
    --cpu-baseline x86-64 "$TARBALL" 2>&1)"
go_unapproved_status=$?
set -e
if [[ "$go_unapproved_status" -eq 0 ]]; then
    echo "release verifier accepted AVX-512 in an unapproved Go symbol" >&2
    exit 1
fi
if ! grep -Fq 'Unapproved AVX-512 evidence in example.bad' <<<"$go_unapproved_output"; then
    echo "$go_unapproved_output" >&2
    echo "release verifier did not identify the unapproved AVX-512 symbol" >&2
    exit 1
fi

set +e
go_evex_output="$(MOCK_AVX_SYMBOL=example.evex MOCK_EMIT_AVX=0 MOCK_EMIT_EVEX=1 \
    PATH="$GO_SCAN_PATH" "$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" \
    --cpu-baseline x86-64 "$TARBALL" 2>&1)"
go_evex_status=$?
set -e
if [[ "$go_evex_status" -eq 0 ]]; then
    echo "release verifier accepted unapproved xmm-only EVEX instructions" >&2
    exit 1
fi
if ! grep -Fq 'Unapproved AVX-512 evidence in example.evex' <<<"$go_evex_output"; then
    echo "$go_evex_output" >&2
    echo "release verifier did not identify the unapproved EVEX instruction" >&2
    exit 1
fi

MISMATCH_DIR="$TMP_DIR/version-mismatch"
mkdir -p "$MISMATCH_DIR"
tar -xzf "$TARBALL" -C "$MISMATCH_DIR"
MISMATCH_PACKAGE="$MISMATCH_DIR/seen-$VERSION-linux-x64"
sed -i 's/^VERSION=.*/VERSION=9.9.9/' "$MISMATCH_PACKAGE/bin/seen"
MISMATCH_TARBALL="$TMP_DIR/seen-version-mismatch.tar.gz"
tar -czf "$MISMATCH_TARBALL" -C "$MISMATCH_DIR" "$(basename "$MISMATCH_PACKAGE")"
set +e
mismatch_output="$("$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" \
    --cpu-baseline x86-64 "$MISMATCH_TARBALL" 2>&1)"
mismatch_status=$?
set -e
if [[ "$mismatch_status" -eq 0 ]]; then
    echo "release verifier accepted mismatched compiler and release versions" >&2
    exit 1
fi
if ! grep -Fq "Compiler version mismatch: release metadata expects 'Seen $VERSION', got 'Seen 9.9.9'" \
    <<<"$mismatch_output"; then
    echo "$mismatch_output" >&2
    echo "release verifier did not report the compiler version mismatch" >&2
    exit 1
fi

MIN_SCAN_PATH="$TMP_DIR/min_scan_path"
mkdir -p "$MIN_SCAN_PATH"
for tool in bash tar gzip find head grep mktemp rm cat chmod basename dirname mkdir sed; do
    tool_path="$(command -v "$tool")"
    ln -s "$tool_path" "$MIN_SCAN_PATH/$tool"
done

PATH="$MIN_SCAN_PATH" "$ROOT_DIR/scripts/verify_release_cpu_baseline.sh" \
    --cpu-baseline x86-64 "$TARBALL" >/dev/null

EXTRACT_DIR="$TMP_DIR/extract"
mkdir -p "$EXTRACT_DIR"
tar -xzf "$TARBALL" -C "$EXTRACT_DIR"
PACKAGE_DIR="$EXTRACT_DIR/seen-$VERSION-linux-x64"
cmp -s "$COMPILER_COMPONENT" "$PACKAGE_DIR/bin/seen" || {
    echo "complete archive compiler differs from signed compiler component" >&2
    exit 1
}
test -f "$PACKAGE_DIR/share/seen/compiler-provenance.env"
test -x "$PACKAGE_DIR/lib/seen/toolchain/verify-compiler-provenance.sh"
"$PACKAGE_DIR/lib/seen/toolchain/verify-compiler-provenance.sh" \
    "$PACKAGE_DIR/share/seen/compiler-provenance.env" \
    "$PACKAGE_DIR/bin/seen" "$VERSION" >/dev/null
TAMPERED_COMPILER="$TMP_DIR/tampered-seen"
cp "$PACKAGE_DIR/bin/seen" "$TAMPERED_COMPILER"
printf '\n' >> "$TAMPERED_COMPILER"
chmod +x "$TAMPERED_COMPILER"
if "$PACKAGE_DIR/lib/seen/toolchain/verify-compiler-provenance.sh" \
    "$PACKAGE_DIR/share/seen/compiler-provenance.env" \
    "$TAMPERED_COMPILER" "$VERSION" >/dev/null 2>&1; then
    echo "compiler provenance verifier accepted tampered bytes" >&2
    exit 1
fi

PREFIX="$TMP_DIR/prefix"
mkdir -p "$PREFIX/bin" "$PREFIX/lib/seen/runtime"
for legacy_runtime_object in seen_runtime.o seen_runtime.o.sig \
    seen_region.o seen_region.o.sig seen_gpu.o seen_gpu.o.sig \
    seen_hotreload.o seen_hotreload.o.sig seen_tee_common.o \
    seen_tee_common.o.sig; do
    printf 'legacy generated object\n' > \
        "$PREFIX/lib/seen/runtime/$legacy_runtime_object"
done
SYMLINK_TARGET="$TMP_DIR/original-target"
printf 'original target content\n' > "$SYMLINK_TARGET"
ln -s "$SYMLINK_TARGET" "$PREFIX/bin/seen"
PKG_SYMLINK_TARGET="$TMP_DIR/original-pkg-target"
printf 'original package target content\n' > "$PKG_SYMLINK_TARGET"
ln -s "$PKG_SYMLINK_TARGET" "$PREFIX/bin/seen-pkg"

(cd "$PACKAGE_DIR" && SEEN_SKIP_TOOLCHAIN=1 ./install.sh "$PREFIX" >/dev/null)

for legacy_runtime_object in seen_runtime.o seen_runtime.o.sig \
    seen_region.o seen_region.o.sig seen_gpu.o seen_gpu.o.sig \
    seen_hotreload.o seen_hotreload.o.sig seen_tee_common.o \
    seen_tee_common.o.sig; do
    if [[ -e "$PREFIX/lib/seen/runtime/$legacy_runtime_object" ]]; then
        echo "install.sh retained legacy runtime object $legacy_runtime_object" >&2
        exit 1
    fi
done

if [[ "$(cat "$SYMLINK_TARGET")" != "original target content" ]]; then
    echo "install.sh followed the existing seen symlink and overwrote its target" >&2
    exit 1
fi

if [[ -L "$PREFIX/bin/seen" ]]; then
    echo "install.sh left the seen destination as a symlink" >&2
    exit 1
fi

if [[ "$(cat "$PKG_SYMLINK_TARGET")" != "original package target content" ]]; then
    echo "install.sh followed the existing seen-pkg symlink and overwrote its target" >&2
    exit 1
fi
if [[ -L "$PREFIX/bin/seen-pkg" || ! -x "$PREFIX/bin/seen-pkg" ]]; then
    echo "install.sh did not atomically install seen-pkg" >&2
    exit 1
fi

if ! "$PREFIX/bin/seen" --version | grep -Fxq "Seen $VERSION"; then
    echo "installed seen binary did not come from the release package" >&2
    exit 1
fi
cmp -s "$PREFIX/bin/seen" "$COMPILER_COMPONENT" || {
    echo "installed compiler differs from signed compiler component" >&2
    exit 1
}
"$PREFIX/lib/seen/toolchain/verify-compiler-provenance.sh" \
    "$PREFIX/share/seen/compiler-provenance.env" \
    "$PREFIX/bin/seen" "$VERSION" >/dev/null

cmp -s "$PREFIX/bin/compatibility-manifest.json" \
    "$ROOT_DIR/releases/compatibility-manifest.json" || {
    echo "installed compatibility manifest is missing or stale" >&2
    exit 1
}
for installed_module in \
    "$PREFIX/lib/seen/std/json/strict.seen" \
    "$PREFIX/lib/seen/std/crypto/sha256.seen" \
    "$PREFIX/lib/seen/runtime/src/memory.seen"; do
    if [[ ! -f "$installed_module" ]]; then
        echo "installed standard-library payload omits $installed_module" >&2
        exit 1
    fi
done

grep -qx 'cpu-baseline=x86-64' "$PACKAGE_DIR/share/doc/seen/release-cpu-baseline.txt"
test -f "$PACKAGE_DIR/share/doc/seen/CHANGELOG.md"
cmp -s "$ROOT_DIR/CHANGELOG.md" "$PACKAGE_DIR/share/doc/seen/CHANGELOG.md"
grep -qx 'llvm_min_version=19' "$PACKAGE_DIR/lib/seen/toolchain/manifest.env"
grep -qx 'llvm_preferred_version=20' "$PACKAGE_DIR/lib/seen/toolchain/manifest.env"
test -x "$PACKAGE_DIR/lib/seen/toolchain/seen-toolchain.sh"
test -f "$PACKAGE_DIR/share/doc/seen/toolchain-dependencies.txt"
test -x "$PREFIX/lib/seen/toolchain/seen-toolchain.sh"

"$ROOT_DIR/scripts/verify_linux_delivery_compiler_identity.sh" \
    "$VERSION" "$DIST_DIR" >/dev/null

echo "release packaging symlink replacement test passed"
