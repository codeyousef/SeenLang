#!/usr/bin/env bash
# 0.24 WP-10: the pure-Seen first-party packages seen/inference,
# seen/safetensors, seen/uww and seen/vdom leave the standard library, which
# keeps no edge from simd to inference; each package's contracts compile and
# run from inside the package, and every package packs on its own.
# (seen/inference's corpora run in io-simd; the safetensors reader in
# seen_safetensors_reader_ownership.sh.)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}"
PACKAGE_CLIENT="${SEEN_PACKAGE_CLIENT:-$(dirname -- "$COMPILER")/seen-pkg}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-wp10-pure-packages

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER_PREFIX=(bash "${SEEN_ATTESTED_COMPILER_RUNNER:?}")
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/seen-wp10-pure.XXXXXX")"
case "$TMP_DIR" in
    "$SEEN_ARTIFACT_ROOT"/seen-wp10-pure.*) ;;
    *) echo "Error: unsafe WP-10 artifact path: $TMP_DIR" >&2; exit 1 ;;
esac
cleanup() {
    local status=$?
    if [ "$status" -ne 0 ] || [ -n "${SEEN_KEEP_TMP:-}" ]; then
        echo "Preserved WP-10 package artifacts: $TMP_DIR (status $status)" >&2
        exit "$status"
    fi
    [ -d "$TMP_DIR" ] && [ ! -L "$TMP_DIR" ] &&
        [ "$(dirname -- "$TMP_DIR")" = "$SEEN_ARTIFACT_ROOT" ] || exit 1
    rm -rf -- "$TMP_DIR"
}
trap cleanup EXIT

# 1. The standard library no longer carries these modules, and simd does not
#    reach into inference.
for gone in inference formats uww; do
    [ ! -e "$ROOT_DIR/seen_std/src/$gone" ] || { echo "FAIL: seen_std/src/$gone still exists" >&2; exit 1; }
done
for gone in component executor middleware routing store vdom_lite vdom; do
    [ ! -e "$ROOT_DIR/seen_std/src/framework/$gone.seen" ] || {
        echo "FAIL: seen_std/src/framework/$gone.seen still exists" >&2; exit 1; }
done
if grep -rnE '^\s*import\s+(inference|seen_inference)\b' "$ROOT_DIR/seen_std/src/simd"; then
    echo "FAIL: seen_std simd imports inference" >&2
    exit 1
fi
if grep -nE '"src/(inference|formats|uww)/|"src/framework/(component|executor|middleware|routing|store|vdom_lite|vdom)\.seen"' \
    "$ROOT_DIR/seen_std/Seen.toml"; then
    echo "FAIL: seen_std still lists extracted modules" >&2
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

# 2. Package contracts, from inside each package.
run_project vdom "$ROOT_DIR/packages/seen_vdom" tests/vdom_contract.seen \
    "PASS: seen/vdom diffs, patches and tracks a tree"
run_project vdom-routing "$ROOT_DIR/packages/seen_vdom" tests/routing_utf8.seen \
    "PASS: seen/vdom routing is UTF-8-correct on non-ASCII paths"
run_project uww-fixed "$ROOT_DIR/packages/seen_uww" tests/fixed_contract.seen \
    "PASS: seen/uww fixed-point arithmetic is exact and deterministic"
run_project safetensors-names "$ROOT_DIR/packages/seen_safetensors" tests/shard_names_utf8.seen \
    "PASS: seen/safetensors shard names are ASCII-only"
( cd "$ROOT_DIR/packages/seen_uww" &&
    timeout --foreground --kill-after=10s 600s \
        "${COMPILER_PREFIX[@]}" "$COMPILER" check examples/uww_game.seen \
        >"$TMP_DIR/uww-example.log" 2>&1 ) || {
    cat "$TMP_DIR/uww-example.log" >&2
    echo "FAIL: the seen/uww example does not check" >&2
    exit 1
}
echo "PASS: the seen/uww example checks"

# 3. Every package packs on its own.
[ -x "$PACKAGE_CLIENT" ] || { echo "FAIL: package client is unavailable at $PACKAGE_CLIENT" >&2; exit 1; }
CLIENT_VERSION=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["components"]["package_client"]["version"])' \
    "$ROOT_DIR/releases/compatibility-manifest.json")
for package in seen_inference seen_safetensors seen_uww seen_vdom; do
    "$PACKAGE_CLIENT" --expect-version "$CLIENT_VERSION" pack "$ROOT_DIR/packages/$package" \
        --output "$TMP_DIR/$package-0.1.0.tar.gz" >"$TMP_DIR/$package.pack.log" 2>&1 || {
        cat "$TMP_DIR/$package.pack.log" >&2
        echo "FAIL: $package did not pack" >&2
        exit 1
    }
done
for package in seen_inference seen_safetensors seen_uww seen_vdom; do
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
echo "PASS: seen/inference, seen/safetensors, seen/uww and seen/vdom pack independently"
echo "PASS: 0.24 WP-10 pure-Seen packages"
