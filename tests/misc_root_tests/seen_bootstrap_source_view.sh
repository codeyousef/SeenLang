#!/usr/bin/env bash
# safe_rebuild.sh hands the frozen compiler a byte-identical view of the
# compiler and stdlib sources. Exercise copy_bootstrap_seen_tree directly:
# bytes are preserved, contained aliases are materialized, escaping links fail.

set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
SAFE_REBUILD="$ROOT_DIR/scripts/safe_rebuild.sh"
ARTIFACT_HELPER="$ROOT_DIR/scripts/artifact_root.sh"

fail() {
    echo "FAIL: bootstrap source view: $*" >&2
    exit 1
}

# shellcheck source=scripts/artifact_root.sh
source "$ARTIFACT_HELPER" || fail "could not load artifact-root helper"
seen_artifact_root_init "$ROOT_DIR" || fail "could not initialize artifact root"
test_scope=$(seen_artifact_scope_init bootstrap-source-view-tests) ||
    fail "could not initialize test scope"
TEST_ROOT=$(seen_artifact_mktemp_dir "$test_scope" run) ||
    fail "could not create test root"

cleanup() {
    local status=$?
    case "$TEST_ROOT" in
        "$test_scope"/run.*)
            [ -d "$TEST_ROOT" ] && [ ! -L "$TEST_ROOT" ] &&
                [ "${TEST_ROOT%/*}" = "$test_scope" ] || return 1
            rm -rf -- "$TEST_ROOT" || return 1
            ;;
        *) return 1 ;;
    esac
    return "$status"
}
trap cleanup EXIT

copy_body=$(sed -n '/^copy_bootstrap_seen_tree()/,/^}/p' "$SAFE_REBUILD")
[ -n "$copy_body" ] || fail "copy_bootstrap_seen_tree is missing from safe_rebuild.sh"
RED=""
NC=""
eval "$copy_body"
mkdir -p "$TEST_ROOT/source/nested"
printf '%s\n' '///' 'preserve this body exactly' '///' \
    'fun main() r: Int { return 0 }' >"$TEST_ROOT/source/nested/main.seen"
copy_bootstrap_seen_tree "$TEST_ROOT/source" "$TEST_ROOT/view" ||
    fail "byte-identical source view copy"
cmp -s "$TEST_ROOT/source/nested/main.seen" \
    "$TEST_ROOT/view/nested/main.seen" ||
    fail "bootstrap source view changed triple-slash bytes"
mkdir -p "$TEST_ROOT/source-link"
printf '%s\n' 'fun main() r: Int { return 0 }' \
    >"$TEST_ROOT/source-link/target.seen"
ln -s target.seen "$TEST_ROOT/source-link/alias.seen"
copy_bootstrap_seen_tree "$TEST_ROOT/source-link" "$TEST_ROOT/link-view" ||
    fail "bootstrap source view rejected a contained source alias"
[ -f "$TEST_ROOT/link-view/alias.seen" ] &&
    [ ! -L "$TEST_ROOT/link-view/alias.seen" ] &&
    cmp -s "$TEST_ROOT/source-link/target.seen" \
        "$TEST_ROOT/link-view/alias.seen" ||
    fail "bootstrap source view did not materialize alias bytes"
mkdir -p "$TEST_ROOT/source-escape"
printf '%s\n' 'outside' >"$TEST_ROOT/outside.seen"
ln -s ../outside.seen "$TEST_ROOT/source-escape/escape.seen"
if copy_bootstrap_seen_tree "$TEST_ROOT/source-escape" \
    "$TEST_ROOT/escape-view" 2>"$TEST_ROOT/link.err"; then
    fail "bootstrap source view accepted an escaping symbolic link"
fi
grep -Fq 'link escapes its tree' "$TEST_ROOT/link.err" ||
    fail "escaping-link refusal omitted its diagnostic"
for tree in compiler_seen/src seen_std/src; do
    tree_slug=${tree//\//-}
    copy_bootstrap_seen_tree "$ROOT_DIR/$tree" "$TEST_ROOT/$tree_slug" ||
        fail "full byte-identical copy of $tree"
    source_count=$(find -L "$ROOT_DIR/$tree" -type f | wc -l)
    view_count=$(find "$TEST_ROOT/$tree_slug" -type f | wc -l)
    [ "$source_count" -eq "$view_count" ] ||
        fail "$tree source view omitted a regular file"
done
echo "PASS: bootstrap source view is byte-identical and link-safe"
