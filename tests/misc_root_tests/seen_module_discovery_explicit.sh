#!/usr/bin/env bash
# Module discovery is explicit: a module is compiled only when something
# imports it or the project manifest lists it. A file named <stem>_x.seen next
# to <stem>.seen is not pulled in by its name (it used to be, which compiled an
# invalid fixture into a happy build).
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-module-discovery-explicit
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- \
        bash "$0" "$@"
fi
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/seen-module-discovery-explicit.XXXXXX")"
cleanup() {
    if [ -z "${SEEN_KEEP_TMP:-}" ]; then
        case "$TMP_DIR" in
            "$SEEN_ARTIFACT_ROOT"/seen-module-discovery-explicit.*)
                [ -d "$TMP_DIR" ] && [ ! -L "$TMP_DIR" ] &&
                    [ "$(dirname -- "$TMP_DIR")" = "$SEEN_ARTIFACT_ROOT" ] || return 1
                rm -rf -- "$TMP_DIR"
                ;;
            *) return 1 ;;
        esac
    else
        echo "KEEP: $TMP_DIR"
    fi
}
trap cleanup EXIT
fail() { echo "FAIL: explicit module discovery: $*" >&2; exit 1; }

# A stray sibling that does not compile: if discovery pulled it in by name,
# the build would fail.
write_stray() {
    cat >"$1/main_stray.seen" <<'EOF'
fun brokenStray( r: Int {
    return undefinedName
}
EOF
}

# 1. No manifest: main.seen alone compiles; main_stray.seen is ignored.
mkdir -p "$TMP_DIR/plain"
cat >"$TMP_DIR/plain/main.seen" <<'EOF'
fun main() r: Int {
    println("plain ok")
    return 0
}
EOF
write_stray "$TMP_DIR/plain"
bash "$ATTESTED_SEEN" "$COMPILER" compile "$TMP_DIR/plain/main.seen" \
    "$TMP_DIR/plain/out" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/plain.log" 2>&1 ||
    { cat "$TMP_DIR/plain.log" >&2; fail "a stray <stem>_x.seen was compiled without a manifest"; }
"$TMP_DIR/plain/out" | grep -Fxq "plain ok" || fail "plain program output"

# 2. Manifest that does not list the stray file: still ignored.
mkdir -p "$TMP_DIR/manifest"
cat >"$TMP_DIR/manifest/Seen.toml" <<'EOF'
[project]
name = "module_discovery_explicit"
version = "0.1.0"
language = "en"
modules = [
    "main.seen"
]

[build]
entry = "main.seen"
EOF
cp "$TMP_DIR/plain/main.seen" "$TMP_DIR/manifest/main.seen"
write_stray "$TMP_DIR/manifest"
bash "$ATTESTED_SEEN" "$COMPILER" compile "$TMP_DIR/manifest/main.seen" \
    "$TMP_DIR/manifest/out" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/manifest.log" 2>&1 ||
    { cat "$TMP_DIR/manifest.log" >&2; fail "an unlisted <stem>_x.seen was compiled in a manifest project"; }

# 3. An imported sibling is compiled: explicit import still works.
mkdir -p "$TMP_DIR/imported"
cat >"$TMP_DIR/imported/main_helper.seen" <<'EOF'
fun helperValue() r: Int {
    return 41
}
EOF
cat >"$TMP_DIR/imported/main.seen" <<'EOF'
import main_helper.{helperValue}

fun main() r: Int {
    println("imported " + (helperValue() + 1).toString())
    return 0
}
EOF
bash "$ATTESTED_SEEN" "$COMPILER" compile "$TMP_DIR/imported/main.seen" \
    "$TMP_DIR/imported/out" ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$TMP_DIR/imported.log" 2>&1 ||
    { cat "$TMP_DIR/imported.log" >&2; fail "an imported sibling module did not compile"; }
"$TMP_DIR/imported/out" | grep -Fxq "imported 42" || fail "imported module output"

echo "PASS: module discovery is explicit (no implicit <stem>_*.seen companions)"
