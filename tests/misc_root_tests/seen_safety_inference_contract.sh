#!/usr/bin/env bash
# FEL-3127: convention inference (docs/design/safety-ergonomics.md E1-E5,
# E9, E3 tooling). Parameter, receiver and result conventions are inferred
# from bodies when no word is written; local bindings and loop variables
# become exclusive when written through; method footprints narrow calls on
# a receiver.
#
# Fixture headers (tests/fixtures/safety-infer):
#   invalid/: // EXPECT: <code>      and  // DRIVER: borrow|own
#   happy/:   // EXPECT-OUTPUT: <last stdout line>
#             // EXPLAIN: <text>      the --explain-conventions output has it
#             // EXPLAIN-NOT: <text>  ... and does not have it
#             // LANG: <code>         keyword language (default en)
#   cross_module/: main.seen (happy), the others expect the code on line 1;
#             checked end to end through `seen check`.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-safety-inference
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
FIXTURES="$ROOT_DIR/tests/fixtures/safety-infer"
BORROW_DRIVER_SOURCE="$ROOT_DIR/compiler_seen/tests/borrow_checker_driver.seen"
OWN_DRIVER_SOURCE="$ROOT_DIR/compiler_seen/tests/safety_ownership_driver.seen"
fail() { echo "FAIL: safety inference contract: $*" >&2; exit 1; }

# Fixture-shape checks.
invalid_count=0
for fixture in "$FIXTURES"/invalid/*.seen; do
    grep -Eq '^// EXPECT: E_[A-Z_]+$' "$fixture" ||
        fail "$(basename "$fixture") names no expected code"
    grep -Eq '^// DRIVER: (borrow|own)$' "$fixture" ||
        fail "$(basename "$fixture") names no driver"
    invalid_count=$((invalid_count + 1))
done
happy_count=0
for fixture in "$FIXTURES"/happy/*.seen; do
    grep -q '^// EXPECT-OUTPUT: ' "$fixture" ||
        fail "$(basename "$fixture") names no expected output"
    happy_count=$((happy_count + 1))
done
grep -lq '^// LANG: ' "$FIXTURES"/happy/*.seen ||
    fail "no fixture in a non-English keyword language"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
export SEEN_DATA_PATH="$ROOT_DIR/languages"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/safety-inference.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/safety-inference.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved safety inference artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

run_compiler() {
    timeout --foreground --kill-after=10s 900s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

# The checker drivers import compiler modules written in the old style, so
# they are built like the compiler's other tools.
run_tool_compiler() {
    timeout --foreground --kill-after=10s 900s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

cd "$ROOT_DIR"
# Exercise the actual compiler-source graph policy, not an equivalent
# normal application graph: transitive Option declarations carry the owner
# contract of core.error.seenFailure's boxed nativeCode field.
OPTION_GRAPH="$WORK_DIR/option-graph"
if ! run_compiler compile "$ROOT_DIR/compiler_seen/tests/option_graph_authority.seen" \
    "$OPTION_GRAPH" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$OPTION_GRAPH.log" 2>&1; then
    tail -n 60 "$OPTION_GRAPH.log" >&2
    fail "compiler-source Option declaration graph did not compile"
fi
if ! timeout 30 "$OPTION_GRAPH"; then
    fail "compiler-source error factory did not preserve its nullable field"
fi

# Execute the production queue predicates without importing main_compiler's
# second entry point. Extract only these two complete, adjacent helpers.
python3 - "$ROOT_DIR/compiler_seen/src/main_compiler.seen" \
    "$WORK_DIR/option-queue-policy.seen" <<'PYQUEUE'
import pathlib
import sys
source = pathlib.Path(sys.argv[1]).read_text()
begin = source.index("fun isCompilerRuntimeBackedStdlibPath(")
end = source.index("fun appendCompilerInternalSupportModules(", begin)
pathlib.Path(sys.argv[2]).write_text(
    'import io.file.{exists}\n' + source[begin:end] + '''
fun main() r: Int {
    let entry = "/fixture/compiler_seen/tests/main.seen"
    let dependency = "/fixture/seen_std/src/core/error.seen"
    if not shouldQueueDiscoveredImport(entry, dependency, false,
        "seen_std/src/core/option.seen") { return 1 }
    if not shouldQueueDiscoveredImport(entry, dependency, false,
        "/fixture/seen_std/src/core/option.seen") { return 2 }
    if not shouldQueueDiscoveredImport(entry, dependency, false,
        "/fixture/seen_std/src/core/result.seen") { return 3 }
    if shouldQueueDiscoveredImport(entry, dependency, false,
        "/fixture/seen_std/src/str/string.seen") { return 4 }
    if not shouldQueueDiscoveredImport(entry, entry, false,
        "/fixture/seen_std/src/str/string.seen") { return 5 }
    return 0
}
''')
PYQUEUE
if ! run_compiler compile "$WORK_DIR/option-queue-policy.seen" \
    "$WORK_DIR/option-queue-policy" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    >"$WORK_DIR/option-queue-policy.log" 2>&1; then
    tail -n 60 "$WORK_DIR/option-queue-policy.log" >&2
    fail "compiler-source import queue predicate regression did not compile"
fi
if ! timeout 30 "$WORK_DIR/option-queue-policy"; then
    fail "compiler-source Option queue predicate regressed"
fi

BORROW_DRIVER="$WORK_DIR/borrow_checker_driver"
OWN_DRIVER="$WORK_DIR/safety_ownership_driver"
for pair in "$BORROW_DRIVER_SOURCE:$BORROW_DRIVER" \
    "$OWN_DRIVER_SOURCE:$OWN_DRIVER"; do
    source="${pair%%:*}"
    binary="${pair#*:}"
    if ! run_tool_compiler compile "$source" "$binary" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        >"$binary.log" 2>&1; then
        tail -n 40 "$binary.log" >&2
        fail "driver $(basename "$source") does not compile"
    fi
done

# The driver binaries import legacy compiler code. Their input fixtures run
# with the same strict graph policy as run_compiler above.
run_fixture_driver() {
    timeout 60 "$@"
}

header() { sed -n "s|^// $1: ||p" "$2" | head -n 1; }

# Rejections, through the checker the fixture names.
for fixture in "$FIXTURES"/invalid/*.seen; do
    name="$(basename "$fixture" .seen)"
    code="$(header EXPECT "$fixture")"
    log="$WORK_DIR/$name.log"
    if [ "$(header DRIVER "$fixture")" = own ]; then
        run_fixture_driver "$OWN_DRIVER" "$fixture" >"$log" 2>&1 || true
        grep -q "^DIAG $code " "$log" || {
            sed -n '1,20p' "$log" >&2; fail "$name: expected $code"; }
    else
        status=0
        run_fixture_driver "$BORROW_DRIVER" "$fixture" >"$log" 2>&1 || status=$?
        [ "$status" -eq 1 ] || { sed -n '1,20p' "$log" >&2
            fail "$name: driver exit $status, expected a rejection"; }
        grep -Fq "error[$code]" "$log" || {
            sed -n '1,20p' "$log" >&2; fail "$name: expected $code"; }
        grep -Eq '^  +(= )?help: ' "$log" || fail "$name: no suggested fix"
    fi
done

# Acceptance, the explanation, and what the programs compute.
for fixture in "$FIXTURES"/happy/*.seen; do
    name="$(basename "$fixture" .seen)"
    lang="$(header LANG "$fixture")"
    [ -n "$lang" ] || lang=en
    log="$WORK_DIR/$name.explain"
    run_fixture_driver "$BORROW_DRIVER" --lang "$lang" --explain "$fixture" \
        >"$log" 2>&1 || { sed -n '1,30p' "$log" >&2
        fail "$name: rejected by the reference check"; }
    grep -q '^ok: ' "$log" || fail "$name: reference check driver did not accept"
    while IFS= read -r text; do
        grep -Fq -- "$text" "$log" || { cat "$log" >&2
            fail "$name: explanation lacks '$text'"; }
    done < <(sed -n 's|^// EXPLAIN: ||p' "$fixture")
    while IFS= read -r text; do
        if grep -Fq -- "$text" "$log"; then
            fail "$name: explanation has '$text'"
        fi
    done < <(sed -n 's|^// EXPLAIN-NOT: ||p' "$fixture")
    if [ "$lang" = en ]; then
        run_fixture_driver "$OWN_DRIVER" "$fixture" >"$WORK_DIR/$name.own" 2>&1 ||
            true
        grep -q '^DONE 0$' "$WORK_DIR/$name.own" || {
            cat "$WORK_DIR/$name.own" >&2
            fail "$name: rejected by the ownership checker"; }
    fi
    if ! run_compiler check "$fixture" --language "$lang" \
        --explain-conventions >"$WORK_DIR/$name.check" 2>&1; then
        sed -n '1,30p' "$WORK_DIR/$name.check" >&2
        fail "$name: rejected by seen check"
    fi
    while IFS= read -r text; do
        grep -Fq -- "$text" "$WORK_DIR/$name.check" || {
            cat "$WORK_DIR/$name.check" >&2
            fail "$name: seen check --explain-conventions lacks '$text'"; }
    done < <(sed -n 's|^// EXPLAIN: ||p' "$fixture")
    # Every accepted fixture is compiled and run; none is only checked.
    if grep -q '^// RUN-SKIP: ' "$fixture"; then
        fail "$name: a happy fixture must run (RUN-SKIP is not accepted)"
    fi
    expected="$(header EXPECT-OUTPUT "$fixture")"
    binary="$WORK_DIR/$name.bin"
    if ! run_compiler compile "$fixture" "$binary" --language "$lang" \
        --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$WORK_DIR/$name.compile" 2>&1; then
        tail -n 30 "$WORK_DIR/$name.compile" >&2
        fail "$name: does not compile"
    fi
    actual="$(timeout --foreground --kill-after=5s 30s "$binary" 2>&1 |
        tail -n 1)"
    [ "$actual" = "$expected" ] ||
        fail "$name: printed '$actual', expected '$expected'"
done

# Both accepted check option orders must run the same inference and report.
# The happy loop already checked the input-first order and all EXPLAIN lines.
run_compiler check --explain-conventions "$FIXTURES/happy/cli_conventions.seen" \
    >"$WORK_DIR/cli_conventions.option-first" 2>&1 || {
    cat "$WORK_DIR/cli_conventions.option-first" >&2
    fail "check --explain-conventions input order rejected"; }
# Timings and progress messages can vary; compare the semantic explanations.
grep -E 'fun (change|dispose)\(' "$WORK_DIR/cli_conventions.check" \
    >"$WORK_DIR/cli_conventions.input-first.lines"
grep -E 'fun (change|dispose)\(' "$WORK_DIR/cli_conventions.option-first" \
    >"$WORK_DIR/cli_conventions.option-first.lines"
cmp "$WORK_DIR/cli_conventions.input-first.lines" \
    "$WORK_DIR/cli_conventions.option-first.lines" ||
    fail "check option order changed the inferred conventions"

# An inferred borrowed result bound with `let` is never freed by the caller,
# and a generic value stored by an inferred-own parameter is freed once:
# no double free, use after free or leak under AddressSanitizer. The shared
# ASan scope grants the shadow address space the hard memory scope's
# virtual-memory cap would refuse, and runs with leak detection on.
for asan_name in explicit_option_store accessor_results generic_stores generic_map_insert map_get_inferred forwarded_ref_view copy_function_items_typed ordinary_generic_data_results inline_owned_data_lifetime; do
    if ! run_compiler compile "$FIXTURES/happy/$asan_name.seen" \
        "$WORK_DIR/$asan_name.asan" --sanitize=address ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        >"$WORK_DIR/$asan_name.asan.compile" 2>&1; then
        tail -n 30 "$WORK_DIR/$asan_name.asan.compile" >&2
        fail "$asan_name does not compile with --sanitize=address"
    fi
    status=0
    timeout --foreground --kill-after=5s 60s \
        bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
        --target-root "$WORK_DIR" --compile-log "$WORK_DIR/$asan_name.asan.compile" \
        -- "$WORK_DIR/$asan_name.asan" \
        >"$WORK_DIR/$asan_name.asan.run" 2>&1 || status=$?
    [ "$status" -eq 0 ] && ! grep -q 'AddressSanitizer' \
        "$WORK_DIR/$asan_name.asan.run" || {
        cat "$WORK_DIR/$asan_name.asan.run" >&2
        fail "$asan_name is not clean under AddressSanitizer"; }
done

# The inferred linkable set (E7).
run_fixture_driver "$BORROW_DRIVER" --summary "$FIXTURES/linkable/link_targets.seen" \
    >"$WORK_DIR/linkable.log" 2>&1 || true
grep -q "^L	m::Node$" "$WORK_DIR/linkable.log" ||
    fail "Link<Node> did not make Node linkable"
grep -q "^L	m::Other$" "$WORK_DIR/linkable.log" ||
    fail "link(n) did not make Other linkable"
if grep -q "^L	m::Unlinked$" "$WORK_DIR/linkable.log"; then
    fail "Unlinked was made linkable"
fi

# A terminal wrapper over an authoritative runtime operation propagates
# through imported modules and the isolated semantic-table handoff.
TERMINAL="$FIXTURES/terminal/main.seen"
run_compiler check "$TERMINAL" >"$WORK_DIR/terminal.check" 2>&1 || {
    cat "$WORK_DIR/terminal.check" >&2
    fail "cross-module terminal wrapper rejected"; }
run_compiler compile "$TERMINAL" "$WORK_DIR/terminal.bin" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    >"$WORK_DIR/terminal.compile" 2>&1 || {
    tail -n 30 "$WORK_DIR/terminal.compile" >&2
    fail "cross-module terminal wrapper does not compile"; }
[ "$(timeout 30s "$WORK_DIR/terminal.bin" | tail -n 1)" = "42" ] ||
    fail "cross-module terminal wrapper printed the wrong result"

# Method requirements belong to the declaring callable, survive import,
# and bind the receiver's actual generics independently at every call.
COPY_BOUNDS="$FIXTURES/copy_bounds"
run_compiler check "$COPY_BOUNDS/main.seen" >"$WORK_DIR/copy-bounds.check" 2>&1 || {
    cat "$WORK_DIR/copy-bounds.check" >&2; fail "imported Copy requirement rejected"; }
run_compiler compile "$COPY_BOUNDS/main.seen" "$WORK_DIR/copy-bounds.bin" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    >"$WORK_DIR/copy-bounds.compile" 2>&1 || {
    tail -n 30 "$WORK_DIR/copy-bounds.compile" >&2; fail "imported Copy requirement did not compile"; }
[ "$(timeout 30s "$WORK_DIR/copy-bounds.bin" | tail -n 1)" = "42" ] ||
    fail "imported Copy requirement printed the wrong result"
if run_compiler check "$COPY_BOUNDS/owned_key.seen" >"$WORK_DIR/copy-bounds.invalid" 2>&1; then
    fail "imported Copy requirement accepted an owner"
fi
grep -Fq 'error[E_TYPE_BOUND]' "$WORK_DIR/copy-bounds.invalid" || {
    cat "$WORK_DIR/copy-bounds.invalid" >&2; fail "wrong imported Copy diagnostic"; }

# Concrete callbacks use typed bodies across imports and source aliases,
# including recursive/forwarded generic calls and aggregate results.
COPY_CALLBACKS="$FIXTURES/copy_callbacks"
run_compiler check "$COPY_CALLBACKS/main.seen" >"$WORK_DIR/callback.check" 2>&1 || {
    cat "$WORK_DIR/callback.check" >&2; fail "imported callback Copy proof rejected"; }
run_compiler compile "$COPY_CALLBACKS/main.seen" "$WORK_DIR/callback.bin" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    >"$WORK_DIR/callback.compile" 2>&1 || {
    tail -n 30 "$WORK_DIR/callback.compile" >&2; fail "imported typed callback compile"; }
[ "$(timeout 30s "$WORK_DIR/callback.bin" | tail -n 1)" = "42 imported-callback" ] ||
    fail "imported typed callback result"
if run_compiler check "$COPY_CALLBACKS/owned.seen" >"$WORK_DIR/callback-owned.invalid" 2>&1; then
    fail "concrete callback accepted an owned Copy argument"
fi
grep -Fq 'error[E_TYPE_BOUND]' "$WORK_DIR/callback-owned.invalid" || {
    cat "$WORK_DIR/callback-owned.invalid" >&2; fail "wrong imported callback constraint diagnostic"; }

# Generic native snapshot obligations survive call chains, module ordering,
# check option ordering and the compile coordinator's table export/load.
COPY_LAYOUT="$FIXTURES/copy_layout"
for name in main btree_set; do
    run_compiler check "$COPY_LAYOUT/$name.seen" >"$WORK_DIR/layout-$name.check" 2>&1 || {
        cat "$WORK_DIR/layout-$name.check" >&2; fail "generic Copy snapshot $name rejected"; }
    run_compiler compile "$COPY_LAYOUT/$name.seen" "$WORK_DIR/layout-$name.bin" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
        >"$WORK_DIR/layout-$name.compile" 2>&1 || {
        tail -n 30 "$WORK_DIR/layout-$name.compile" >&2; fail "generic snapshot $name compile"; }
    [ "$(timeout 30s "$WORK_DIR/layout-$name.bin" | tail -n 1)" = "$(header EXPECT-OUTPUT "$COPY_LAYOUT/$name.seen")" ] ||
        fail "generic snapshot $name output"
done
for order in plain flag-first file-first; do
    case "$order" in
        plain) set -- check "$COPY_LAYOUT/aggregate.seen" ;;
        flag-first) set -- check --explain-conventions "$COPY_LAYOUT/aggregate.seen" ;;
        file-first) set -- check "$COPY_LAYOUT/aggregate.seen" --explain-conventions ;;
    esac
    if run_compiler "$@" >"$WORK_DIR/layout-$order.invalid" 2>&1; then
        fail "generic native snapshot accepted unsupported aggregate ($order)"
    fi
    grep -Fq 'error[E_TYPE_BOUND]' "$WORK_DIR/layout-$order.invalid" || {
        cat "$WORK_DIR/layout-$order.invalid" >&2; fail "wrong generic layout diagnostic ($order)"; }
done
if run_compiler compile "$COPY_LAYOUT/aggregate.seen" "$WORK_DIR/layout-invalid.bin" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} \
    >"$WORK_DIR/layout-compile.invalid" 2>&1; then
    fail "compile accepted unsupported generic snapshot aggregate"
fi
grep -Fq 'error[E_TYPE_BOUND]' "$WORK_DIR/layout-compile.invalid" || {
    cat "$WORK_DIR/layout-compile.invalid" >&2; fail "compile lost generic layout obligation"; }

# Across modules, end to end.
CROSS="$FIXTURES/cross_module"
run_compiler check "$CROSS/main.seen" --explain-conventions \
    >"$WORK_DIR/cross.check" 2>&1 || { cat "$WORK_DIR/cross.check" >&2
    fail "cross_module/main.seen rejected"; }
grep -Fq 'fun charge(ledger: Ledger, amount: Int) ledger' \
    "$WORK_DIR/cross.check" || { cat "$WORK_DIR/cross.check" >&2
    fail "cross-module explanation lacks charge"; }
run_compiler compile "$CROSS/main.seen" "$WORK_DIR/cross.bin" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$WORK_DIR/cross.compile" 2>&1 || {
    tail -n 30 "$WORK_DIR/cross.compile" >&2
    fail "cross_module/main.seen does not compile"; }
[ "$(timeout 30s "$WORK_DIR/cross.bin" | tail -n 1)" = \
    "$(header EXPECT-OUTPUT "$CROSS/main.seen")" ] ||
    fail "cross_module/main.seen printed the wrong result"
for fixture in "$CROSS"/use_after_move.seen "$CROSS"/footprint_conflict.seen; do
    name="$(basename "$fixture" .seen)"
    code="$(header EXPECT "$fixture")"
    if run_compiler check "$fixture" >"$WORK_DIR/cross.$name" 2>&1; then
        fail "cross_module/$name accepted"
    fi
    grep -Fq "error[$code]" "$WORK_DIR/cross.$name" || {
        cat "$WORK_DIR/cross.$name" >&2
        fail "cross_module/$name: expected $code"; }
done

# Imported no-argument getter roots survive the isolated table transport.
# A same-spelled global in another module remains independent.
GETTERS="$FIXTURES/global_getters"
run_compiler check "$GETTERS/main.seen" --explain-conventions \
    >"$WORK_DIR/getters.check" 2>&1 || {
    cat "$WORK_DIR/getters.check" >&2; fail "imported global getter rejected"; }
run_compiler compile "$GETTERS/main.seen" "$WORK_DIR/getters.bin" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$WORK_DIR/getters.compile" 2>&1 || {
    cat "$WORK_DIR/getters.compile" >&2; fail "imported global getter compile"; }
[ "$(timeout 30s "$WORK_DIR/getters.bin" | tail -n 1)" = \
    "$(header EXPECT-OUTPUT "$GETTERS/main.seen")" ] ||
    fail "imported global getter output"
for fixture in "$GETTERS/writer.seen" "$GETTERS/free.seen"; do
    name="$(basename "$fixture" .seen)"
    if run_compiler check "$fixture" >"$WORK_DIR/getters.$name" 2>&1; then
        fail "global getter $name accepted"
    fi
    grep -Fq 'error[E_BORROW_CONFLICT]' "$WORK_DIR/getters.$name" || {
        cat "$WORK_DIR/getters.$name" >&2; fail "global getter $name diagnostic"; }
done

# Dynamic method lookup follows the imported trait declaration, including
# its typed receiver slot and explicit mutating contract.
DYNAMIC="$FIXTURES/dynamic_traits"
run_compiler check "$DYNAMIC/main.seen" --explain-conventions \
    >"$WORK_DIR/dynamic.check" 2>&1 || {
    cat "$WORK_DIR/dynamic.check" >&2; fail "dynamic reader rejected"; }
run_compiler compile "$DYNAMIC/main.seen" "$WORK_DIR/dynamic.bin" --fast \
    ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} >"$WORK_DIR/dynamic.compile" 2>&1 || {
    cat "$WORK_DIR/dynamic.compile" >&2; fail "dynamic reader compile"; }
[ "$(timeout 30s "$WORK_DIR/dynamic.bin" | tail -n 1)" = \
    "$(header EXPECT-OUTPUT "$DYNAMIC/main.seen")" ] || fail "dynamic reader output"
for fixture in "$DYNAMIC/mutating.seen" "$DYNAMIC/owned_argument.seen"; do
    name="$(basename "$fixture" .seen)"
    code="$(header EXPECT "$fixture")"
    if run_compiler check "$fixture" >"$WORK_DIR/dynamic.$name" 2>&1; then
        fail "dynamic $name accepted"
    fi
    grep -Fq "error[$code]" "$WORK_DIR/dynamic.$name" || {
        cat "$WORK_DIR/dynamic.$name" >&2; fail "dynamic $name diagnostic"; }
done

# The flag's position does not matter: before or after the file.
for order in after before; do
    if [ "$order" = after ]; then
        run_compiler check "$FIXTURES/happy/explicit_wins.seen" \
            --explain-conventions >"$WORK_DIR/order.$order" 2>&1 ||
            fail "--explain-conventions after the file was rejected"
    else
        run_compiler check --explain-conventions \
            "$FIXTURES/happy/explicit_wins.seen" >"$WORK_DIR/order.$order" 2>&1 ||
            fail "--explain-conventions before the file was rejected"
    fi
    grep -Fq 'fun touch(counter: Counter)' "$WORK_DIR/order.$order" ||
        fail "--explain-conventions $order the file printed no explanation"
done

# --write-conventions writes the inferred words, and the result still checks.
cp "$FIXTURES/happy/rules.seen" "$WORK_DIR/written.seen"
run_compiler check "$WORK_DIR/written.seen" --write-conventions \
    >"$WORK_DIR/written.log" 2>&1 || fail "--write-conventions failed"
grep -Fq 'fun add(ref this, own item: Item)' "$WORK_DIR/written.seen" ||
    fail "--write-conventions did not write the receiver and parameter"
grep -Fq 'fun deposit(ref account: Account' "$WORK_DIR/written.seen" ||
    fail "--write-conventions did not write ref account"
run_compiler check "$WORK_DIR/written.seen" >"$WORK_DIR/written2.log" 2>&1 ||
    fail "the written source no longer checks"

# W_CONVENTION_CHANGED: a library's public function now keeps its argument.
LIB="$WORK_DIR/lib"
mkdir -p "$LIB/src"
cat >"$LIB/Seen.toml" <<'TOML'
manifest-version = 1

[project]
name = "inference_drift"
version = "0.1.0"
language = "en"
modules = ["src/lib.seen"]
TOML
cat >"$LIB/src/lib.seen" <<'SEEN'
fun main() r: Int {
    return 0
}
class Note {
    var text: Int
}
class Board {
    var notes: Array<Note>
    fun count(note: Note) r: Int {
        return note.text
    }
}
SEEN
run_compiler check "$LIB/src/lib.seen" >"$WORK_DIR/drift1.log" 2>&1 ||
    { cat "$WORK_DIR/drift1.log" >&2; fail "drift baseline rejected"; }
[ -f "$LIB/.seen/interface/inference_drift.conventions" ] ||
    fail "no convention snapshot was written"
sed -i 's|        return note.text|        this.notes.push(note)\n        return 0|' \
    "$LIB/src/lib.seen"
run_compiler check "$LIB/src/lib.seen" >"$WORK_DIR/drift2.log" 2>&1 ||
    { cat "$WORK_DIR/drift2.log" >&2; fail "drift change rejected"; }
grep -Fq 'warning[W_CONVENTION_CHANGED]: `Board.count` now takes parameter 1 as `own`' \
    "$WORK_DIR/drift2.log" || { cat "$WORK_DIR/drift2.log" >&2
    fail "no W_CONVENTION_CHANGED"; }

# Real filesystem faults at the summary boundary must never turn into an
# incomplete convention table. Keep the attested artifact root unchanged.
# Fifty tiny source modules cross the same >48 isolation threshold as the
# compiler graph without the cost of rechecking its complete closure twice.
case "$(uname -s)" in
    Linux|Darwin)
        SUMMARY_PROJECT="$WORK_DIR/summary-fault"
        SUMMARY_DIR="$SEEN_ARTIFACT_ROOT/convention-summaries"
        mkdir -p "$SUMMARY_PROJECT/src"
        cat >"$SUMMARY_PROJECT/Seen.toml" <<'TOML'
manifest-version = 1
[project]
name = "summary_fault"
version = "0.1.0"
language = "en"
modules = ["src/main.seen"]
TOML
        : >"$SUMMARY_PROJECT/src/main.seen"
        for ((summary_index=0; summary_index<49; summary_index++)); do
            printf 'import leaf_%s.{marker_%s}\n' "$summary_index" "$summary_index" \
                >>"$SUMMARY_PROJECT/src/main.seen"
            printf 'fun marker_%s() r: Int { return %s }\n' "$summary_index" "$summary_index" \
                >"$SUMMARY_PROJECT/src/leaf_$summary_index.seen"
        done
        printf 'fun main() r: Int { return marker_0() }\n' >>"$SUMMARY_PROJECT/src/main.seen"
        [ ! -e "$SUMMARY_DIR" ] && [ ! -L "$SUMMARY_DIR" ] ||
            fail "summary fault path is already in use"
        # A regular file cannot serve as the worker directory. Setup must
        # reject this immediately instead of retaining the graph in-process.
        : >"$SUMMARY_DIR"
        summary_status=0
        run_compiler check "$SUMMARY_PROJECT/src/main.seen" --no-fork \
            >"$WORK_DIR/summary-setup-fault.log" 2>&1 || summary_status=$?
        printf '%s\n' "$summary_status" >"$WORK_DIR/summary-setup-fault.status"
        [ "$summary_status" -eq 1 ] || {
            cat "$WORK_DIR/summary-setup-fault.log" >&2
            fail "summary setup fault must fail closed (status=$summary_status)"
        }
        grep -Fq 'Error: convention summary scratch directory is unavailable' \
            "$WORK_DIR/summary-setup-fault.log" || {
            cat "$WORK_DIR/summary-setup-fault.log" >&2
            fail "summary setup fault did not exercise the directory boundary"
        }
        rm -- "$SUMMARY_DIR"
        # Each solve writes into its own convention-summaries/<pid>
        # directory, which the test cannot name in advance. The process
        # umask reaches the directories the compiler creates and its files
        # instead: 0277 leaves no write permission (worker write fault), 0466
        # a writable directory whose summaries cannot be read back (read
        # fault). A check creates nothing else under the artifact root. The
        # attested runner verifies containment with owner access and hands
        # this exact umask to the compiler only.
        summary_status=0
        (umask 0277; run_compiler check "$SUMMARY_PROJECT/src/main.seen" --no-fork) \
            >"$WORK_DIR/summary-write-fault.log" 2>&1 || summary_status=$?
        printf '%s\n' "$summary_status" >"$WORK_DIR/summary-write-fault.status"
        [ "$summary_status" -eq 1 ] || {
            cat "$WORK_DIR/summary-write-fault.log" >&2
            fail "summary write fault must fail closed (status=$summary_status)"
        }
        grep -Fq 'Error: could not write convention summary for:' "$WORK_DIR/summary-write-fault.log" &&
            grep -Fq 'Error: convention worker failed for:' "$WORK_DIR/summary-write-fault.log" || {
            cat "$WORK_DIR/summary-write-fault.log" >&2
            fail "summary write fault did not exercise the actual worker write boundary"
        }
        # The faulted directories deny the compiler's own removal.
        chmod -R u+rwx "$SUMMARY_DIR"
        rm -rf -- "$SUMMARY_DIR"
        summary_status=0
        (umask 0466; run_compiler check "$SUMMARY_PROJECT/src/main.seen" --no-fork) \
            >"$WORK_DIR/summary-read-fault.log" 2>&1 || summary_status=$?
        printf '%s\n' "$summary_status" >"$WORK_DIR/summary-read-fault.status"
        [ "$summary_status" -eq 1 ] || {
            cat "$WORK_DIR/summary-read-fault.log" >&2
            fail "summary read fault must fail closed (status=$summary_status)"
        }
        grep -Fq 'Error: could not read convention summary for:' "$WORK_DIR/summary-read-fault.log" || {
            cat "$WORK_DIR/summary-read-fault.log" >&2
            fail "summary read fault did not exercise the checked reader"
        }
        # The faulted directories deny the compiler's own removal.
        chmod -R u+rwx "$SUMMARY_DIR"
        rm -rf -- "$SUMMARY_DIR"
        # Concurrent solves that share one artifact root must not read,
        # overwrite or remove each other's summaries. Keep concurrency at 2 so
        # serial acceptance stays within the verified pids.max=24 scope ceiling.
        for ((summary_round=0; summary_round<3; summary_round++)); do
            summary_pids=()
            for summary_job in 0 1; do
                timeout --foreground --kill-after=10s 900s \
                    bash "$ATTESTED_SEEN" "$COMPILER" check "$SUMMARY_PROJECT/src/main.seen" \
                    >"$WORK_DIR/summary-concurrent-$summary_round-$summary_job.log" 2>&1 &
                summary_pids+=("$!")
            done
            for summary_job in 0 1; do
                wait "${summary_pids[$summary_job]}" || {
                    cat "$WORK_DIR/summary-concurrent-$summary_round-$summary_job.log" >&2
                    fail "concurrent checks sharing an artifact root corrupted a convention summary"
                }
            done
        done
        [ ! -e "$SUMMARY_DIR" ] || [ -z "$(ls -A "$SUMMARY_DIR")" ] ||
            fail "concurrent checks left per-process summary directories"
        echo 'PASS: convention summary filesystem failures are rejected'

        # A real bound-method graph forces both solves. The scalar leaves
        # must cross the compile coordinator fork, while the concrete jobs
        # must retain their runtime behavior. Check uses its in-process table.
        sed -i.bak '/^fun main()/,$d' "$SUMMARY_PROJECT/src/main.seen"
        cat "$ROOT_DIR/tests/fixtures/bound-method-demand/main.seen" >>"$SUMMARY_PROJECT/src/main.seen"
        for operation in check compile; do
            trace="$WORK_DIR/prepared-$operation.trace"
            args=("$operation" "$SUMMARY_PROJECT/src/main.seen")
            if [ "$operation" = compile ]; then
                args+=("$WORK_DIR/prepared-jobs.bin" --fast --no-cache --jobs 1 --opt-jobs 1)
            fi
            SEEN_TRACE_BUILD="$trace" run_compiler "${args[@]}" >"$WORK_DIR/prepared-$operation.log" 2>&1 || {
                tail -n 30 "$WORK_DIR/prepared-$operation.log" >&2; fail "prepared $operation failed"; }
            python3 - "$trace" <<'PYVERIFY' || fail "prepared $operation lost unchanged summaries"
import json, re, sys
with open(sys.argv[1]) as stream:
    rows = [row["detail"] for line in stream if (row := json.loads(line))["phase"] == "convention inference"]
assert len(rows) == 2, rows
assert int(re.search(r"written_reused=(\d+)", rows[1])[1]) >= 49, rows
assert int(re.search(r"prepared_unchanged=(\d+)", rows[1])[1]) >= 49, rows
PYVERIFY
        done
        timeout 30s "$WORK_DIR/prepared-jobs.bin" >"$WORK_DIR/prepared-jobs.log" ||
            fail "prepared jobs executable failed"
        grep -Fq 'PASS: bound methods use actual mutable class contracts and exact owning release' \
            "$WORK_DIR/prepared-jobs.log" || fail "prepared jobs runtime result changed"
        ;;
    *) echo 'note: process isolation unavailable on this platform; summary fault cases not executed' ;;
esac

# Memory: inference and the table export over the whole compiler graph
# (527 modules, reached from a probe module under all rules) each add well
# under 4 GiB. Each string is built once; a quadratic `text = text + ...`
# accumulator once grew past 16 GiB here.
PROBE_TRACE="$WORK_DIR/probe.trace"
if ! SEEN_TRACE_BUILD="$PROBE_TRACE" timeout --foreground --kill-after=10s \
    2400s env bash "$ATTESTED_SEEN" \
    "$COMPILER" check "$ROOT_DIR/compiler_seen/tests/convention_inference_probe.seen" --no-fork \
    >"$WORK_DIR/probe.log" 2>&1; then
    tail -n 30 "$WORK_DIR/probe.log" >&2
    fail "seen check of the compiler-graph probe failed"
fi
grep -q '"phase":"convention table export"' "$PROBE_TRACE" ||
    fail "no convention table export trace on the compiler graph"
# The process peak also carries generic aggregate discovery and
# instantiation, which run between the two convention solves. The budget
# belongs to inference and the export themselves: each solve may raise the
# peak by less than 4 GiB over the peak it started from.
probe_report="$(awk '
    { peak = 0; if (match($0, /mem_peak=[0-9]+/)) peak = substr($0, RSTART + 9, RLENGTH - 9) + 0 }
    /"phase":"convention inference"/ { start = before }
    /"phase":"convention table export"/ { growth = peak - start; if (growth > worst) worst = growth; passes++ }
    { if (peak > before) before = peak }
    END { printf "%d %d %d\n", passes, worst, before }' "$PROBE_TRACE")"
read -r probe_passes probe_growth probe_peak <<<"$probe_report"
[ "${probe_passes:-0}" -gt 0 ] && [ "${probe_growth:-0}" -gt 0 ] ||
    fail "convention inference trace on the compiler graph has no measured pass"
[ "$probe_growth" -lt 4294967296 ] ||
    fail "inference on the compiler graph grew the peak by $probe_growth bytes (limit 4 GiB)"
echo "note: compiler-graph inference grew the peak by at most $probe_growth bytes over $probe_passes solves (process peak $probe_peak bytes)"

echo "PASS: safety inference contract ($invalid_count rejected, $happy_count accepted, cross-module, tooling)"
