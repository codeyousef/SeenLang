#!/usr/bin/env bash
# FEL-3127: parser surface of the memory-safety model (ref bindings, ref
# loops, receiver conventions, borrowed return types, outside/promote).
# The AST contract this asserts is docs/design/safety-syntax-ast.md.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-safety-syntax
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
POSITIVE="$ROOT_DIR/tests/syntax/safety"
INVALID="$ROOT_DIR/tests/fixtures/safety-syntax/invalid"
PARSER="$ROOT_DIR/compiler_seen/src/parser/real_parser.seen"
fail() { echo "FAIL: safety syntax contract: $*" >&2; exit 1; }

# Static half: needs no compiler, so it also runs in the required CI lane.
for lang in en ar es ja ru zh; do
    builtins="$ROOT_DIR/languages/$lang/$lang-builtins.toml"
    memory="$ROOT_DIR/languages/$lang/$lang-keywords-memory.toml"
    for name in outside promote; do
        grep -Fq "\"seen_std.builtins.$name\"" "$builtins" ||
            fail "$lang has no translation for $name"
    done
    for token in KeywordRef KeywordBorrow KeywordOwn; do
        grep -Fq "\"$token\"" "$memory" || fail "$lang has no $token keyword"
    done
    [ -f "$POSITIVE/safety_syntax_$lang.seen" ] ||
        fail "missing $lang syntax fixture"
done
for lang in ar ja zh; do
    [ -f "$ROOT_DIR/tests/syntax/nonlatin/struct_null_$lang.seen" ] ||
        fail "missing $lang struct/null fixture"
done
# No token type may be added for the contextual words: a new enum variant
# would also need the frozen bootstrap compiler's token table.
if grep -Eq 'Keyword(Outside|Promote|Inout)' \
    "$ROOT_DIR/compiler_seen/src/lexer/token_type.seen"; then
    fail "outside/promote/inout must stay contextual identifiers"
fi
for symbol in 'var bindingKind: String' 'fun statementIsRefBinding' \
    'fun statementIsRefLoop' 'fun parameterConvention' \
    'fun functionReceiverConvention' 'fun functionReturnConvention'; do
    grep -Fq "$symbol" "$PARSER" || fail "parser API: $symbol"
    name="${symbol##* }"; name="${name%%:*}"
    grep -Fq "$name" "$ROOT_DIR/docs/design/safety-syntax-ast.md" ||
        fail "undocumented parser API: $name"
done
# F11a (safety-ergonomics 10.4): the interim spellings @receiver_convention
# and @return_convention must not reach the seed refresh. Fold this check into
# seen_safety_migration_release_gate.sh when both branches are merged.
if grep -rEn '@(receiver|return)_convention' \
    "$ROOT_DIR/compiler_seen/src" "$ROOT_DIR/seen_std/src" >/dev/null 2>&1; then
    grep -rEn '@(receiver|return)_convention' \
        "$ROOT_DIR/compiler_seen/src" "$ROOT_DIR/seen_std/src" >&2
    fail "interim convention decorators in compiler or stdlib sources"
fi
for lang in en ar; do
    [ -f "$ROOT_DIR/tests/syntax/if_let/if_let_$lang.seen" ] ||
        fail "missing $lang if let fixture"
done
for lang in en ar es ja ru zh; do
    [ -f "$ROOT_DIR/tests/syntax/extensions/extensions_$lang.seen" ] ||
        fail "missing $lang extension fixture"
done
grep -Fq 'seen_safety_syntax_contract.sh' \
    "$ROOT_DIR/scripts/seen_stage1_acceptance.sh" || fail "Stage-1 wiring"

if [ "${SEEN_SAFETY_SYNTAX_STATIC_ONLY:-0}" = 1 ]; then
    echo "PASS: safety syntax contract (static half)"
    exit 0
fi

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
export SEEN_COMPILER_SOURCE_ROOT="$ROOT_DIR"
export SEEN_DATA_PATH="$ROOT_DIR/languages"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/safety-syntax.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/safety-syntax.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved safety syntax artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

# Diagnostics are ANSI-coloured and the compiler has no switch for that, so
# strip colour before anything greps the output.
run_compiler() {
    local status
    set +e
    timeout --foreground --kill-after=10s 600s \
        bash "$ATTESTED_SEEN" "$COMPILER" "$@" 2>&1 |
        sed -u 's/\x1b\[[0-9;]*m//g'
    status=${PIPESTATUS[0]}
    set -e
    return "$status"
}

# check_ok <fixture> <language>: the fixture passes `seen check` and its
# parser trace is left in $WORK_DIR/<fixture>.trace.
check_ok() {
    local fixture=$1 lang=$2
    local log="$WORK_DIR/$fixture.trace"
    if ! SEEN_TRACE_PARSER=1 run_compiler check "$POSITIVE/$fixture.seen" \
        --language "$lang" >"$log" 2>&1; then
        sed -n '1,40p' "$log" >&2
        fail "$fixture was rejected"
    fi
    if grep -Eq 'error\[' "$log"; then
        fail "$fixture reported an error"
    fi
}

# expect_shape <fixture> <function> <text>...: one parser trace line of
# <function> contains every <text>. A function can have several lines (full
# parse, declaration pass, and receiver-generics after the end-of-parse
# resolution of implicit receiver type parameters).
expect_shape() {
    local fixture=$1 function=$2
    shift 2
    local lines line text matched
    lines="$(grep -F "[trace:parser]" "$WORK_DIR/$fixture.trace" |
        grep -F " name=$function " || true)"
    [ -n "$lines" ] || fail "$fixture: no parser trace for $function"
    while IFS= read -r line; do
        matched=1
        for text in "$@"; do
            case "$line" in
                *"$text"*) ;;
                *) matched=0; break ;;
            esac
        done
        [ "$matched" -eq 1 ] && return 0
    done <<< "$lines"
    fail "$fixture: no trace line of $function has all of: $* (lines: $lines)"
}

# reject_shape <fixture> <function> <text>: no trace line of it contains it.
reject_shape() {
    local fixture=$1 function=$2 text=$3
    local lines
    lines="$(grep -F "[trace:parser]" "$WORK_DIR/$fixture.trace" |
        grep -F " name=$function " || true)"
    [ -n "$lines" ] || fail "$fixture: no parser trace for $function"
    case "$lines" in
        *"$text"*) fail "$fixture: $function unexpectedly has '$text'" ;;
    esac
}

# English: every construct, with the AST fields other passes read.
check_ok safety_syntax_en en
expect_shape safety_syntax_en bump 'params=[]' 'receiver=ref'
expect_shape safety_syntax_en size 'receiver=borrow'
expect_shape safety_syntax_en finish 'receiver=own'
expect_shape safety_syntax_en first 'receiver=borrow' 'returns=borrow' \
    'return=Cell'
expect_shape safety_syntax_en slot 'receiver=ref' 'returns=ref' 'return=Cell'
expect_shape safety_syntax_en find 'returns=borrow' 'return=Option<Cell>?'
expect_shape safety_syntax_en put 'receiver=ref' 'own:Cell'
reject_shape safety_syntax_en put 'this'
expect_shape safety_syntax_en refBindings 'ref:Shelf' \
    'safety=[ ref:head ref:typed ]'
expect_shape safety_syntax_en refLoop 'safety=[ for_ref:cell ]'
expect_shape safety_syntax_en regionForms 'safety=[ region outside promote ]'
expect_shape safety_syntax_en arrowReturn 'returns=borrow' 'return=Cell'
reject_shape safety_syntax_en promote 'returns='
reject_shape safety_syntax_en main 'safety='

# The same surface through each translated keyword set.
for lang in ar es ja ru zh; do
    check_ok "safety_syntax_$lang" "$lang"
    expect_shape "safety_syntax_$lang" bump 'params=[]' 'receiver=ref'
    expect_shape "safety_syntax_$lang" first 'receiver=borrow' \
        'returns=borrow' 'return=Cell'
    expect_shape "safety_syntax_$lang" slot 'receiver=ref' 'returns=ref'
    expect_shape "safety_syntax_$lang" put 'receiver=ref' 'own:Cell'
    expect_shape "safety_syntax_$lang" forms 'ref:Shelf' 'borrow:Cell' \
        'safety=[ ref:head for_ref:cell region outside ]'
done

# Link<T> and @linkable parse with the existing generic and decorator rules.
check_ok safety_link_types en

# The words are not reserved: programs that use them as names still build
# and compute the same result, and the constructs that already lower run.
for fixture in safety_contextual_names safety_syntax_run; do
    check_ok "$fixture" en
    log="$WORK_DIR/$fixture.run.log"
    run_compiler compile "$POSITIVE/$fixture.seen" "$WORK_DIR/$fixture" \
        --fast --no-cache --jobs 1 --opt-jobs 1 >"$log" 2>&1 ||
        { sed -n '1,60p' "$log" >&2; fail "$fixture did not compile"; }
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$fixture" \
        >>"$log" 2>&1 || { sed -n '1,60p' "$log" >&2; fail "$fixture failed"; }
done
grep -Fxq 'PASS: safety words are still ordinary names' \
    "$WORK_DIR/safety_contextual_names.run.log" || fail "contextual names"
reject_shape safety_contextual_names main 'safety=[ ref'
expect_shape safety_contextual_names add 'params=[borrow:Int, own:Int]'
expect_shape safety_contextual_names scale 'params=[ref:Int, move:Int]'
grep -Fxq 'PASS: safety syntax lowers with existing semantics' \
    "$WORK_DIR/safety_syntax_run.run.log" || fail "run fixture"

# F10 (safety-ergonomics 10.3): generic extension functions. check_ok reads
# from $POSITIVE, so these use their own loop.
check_ext() {
    local source=$1 lang=$2 name
    name="$(basename "$source" .seen)"
    local log="$WORK_DIR/$name.trace"
    if ! SEEN_TRACE_PARSER=1 run_compiler check "$source" --language "$lang" \
        >"$log" 2>&1; then
        sed -n '1,40p' "$log" >&2
        fail "$name was rejected"
    fi
    if grep -Eq 'error\[' "$log"; then
        fail "$name reported an error"
    fi
}
for lang in en ar es ja ru zh; do
    check_ext "$ROOT_DIR/tests/syntax/extensions/extensions_$lang.seen" "$lang"
    fixture="extensions_$lang"
    expect_shape "$fixture" Box_get 'generics=[ T ]' 'return=T'
    expect_shape "$fixture" Box_map 'generics=[ T U ]'
    expect_shape "$fixture" Box_peek 'generics=[ T ]'
    reject_shape "$fixture" Box_twice 'generics='
done
TYPES="$ROOT_DIR/tests/fixtures/safety-types"
check_ext "$TYPES/extension_generic_implicit.seen" en
expect_shape extension_generic_implicit Pair_swap 'generics=[ A B ]'
expect_shape extension_generic_implicit Box_atLeast 'generics=[ T ]'
check_ext "$TYPES/extension_concrete_receiver.seen" en
for function in Array_joined Box_userId Box_doubled; do
    reject_shape extension_concrete_receiver "$function" 'generics='
done
grep -Fq 'W_EXTENSION_TYPE_PARAMETER' \
    "$WORK_DIR/extension_concrete_receiver.trace" &&
    fail "concrete receivers must not warn"
check_ext "$TYPES/extension_type_parameter_typo.seen" en
grep -Fq 'warning[W_EXTENSION_TYPE_PARAMETER]' \
    "$WORK_DIR/extension_type_parameter_typo.trace" ||
    fail "misspelt receiver type did not warn"
grep -Fq 'did you mean `User`?' \
    "$WORK_DIR/extension_type_parameter_typo.trace" ||
    fail "misspelt receiver type warning has no suggestion"

# Statement-level `if let` is an IfLet and keeps the statement after it:
# main has ten statements, two of them IfLet (before the fix the first one
# became an If on a variable named `let` and swallowed the next statement).
for lang in en ar; do
    check_ext "$ROOT_DIR/tests/syntax/if_let/if_let_$lang.seen" "$lang"
    expect_shape "if_let_$lang" main 'body=10' \
        'safety=[ if_let:found if_let:missing ]'
done

# Scripts without ASCII capitals: struct literals are recognised by shape,
# and every spelling of null is the null literal.
NONLATIN="$ROOT_DIR/tests/syntax/nonlatin"
for lang in ar ja zh; do
    fixture="struct_null_$lang"
    log="$WORK_DIR/$fixture.run.log"
    run_compiler check "$NONLATIN/$fixture.seen" --language "$lang" \
        >"$log" 2>&1 || { sed -n '1,40p' "$log" >&2; fail "$fixture check"; }
    run_compiler compile "$NONLATIN/$fixture.seen" "$WORK_DIR/$fixture" \
        --language "$lang" --fast --no-cache --jobs 1 --opt-jobs 1 \
        >>"$log" 2>&1 || { sed -n '1,60p' "$log" >&2; fail "$fixture compile"; }
    timeout --foreground --kill-after=5s 60s "$WORK_DIR/$fixture" \
        >>"$log" 2>&1 || { sed -n '1,60p' "$log" >&2; fail "$fixture run"; }
    grep -Fxq "PASS: non-Latin struct literal and null ($lang)" "$log" ||
        fail "$fixture result"
done

# Negative fixtures: each names its diagnostic code on the first line and,
# when not English, its language on the second.
negatives=0
for source in "$INVALID"/*.seen; do
    name="$(basename "$source" .seen)"
    code="$(sed -n '1s|^// expect: ||p' "$source")"
    lang="$(sed -n '2s|^// language: ||p' "$source")"
    [ -n "$code" ] || fail "$name names no expected code"
    log="$WORK_DIR/invalid-$name.log"
    if run_compiler check "$source" --language "${lang:-en}" >"$log" 2>&1; then
        fail "$name was accepted"
    fi
    grep -Fq "error[$code]" "$log" ||
        { sed -n '1,30p' "$log" >&2; fail "$name: expected $code"; }
    grep -Fq "$(basename "$source"):" "$log" ||
        fail "$name: diagnostic has no source position"
    # Optional third header line `// at: LINE:COLUMN` pins the position;
    # columns count characters in every script.
    at="$(sed -n '3s|^// at: ||p' "$source")"
    if [ -n "$at" ]; then
        grep -Fq "$(basename "$source"):$at" "$log" ||
            { grep -F -- '-->' "$log" >&2; fail "$name: expected position $at"; }
    fi
    negatives=$((negatives + 1))
done
[ "$negatives" -ge 16 ] || fail "expected at least 16 negative fixtures"

# A keyword used as a binding name is one error at the keyword, naming it,
# with no cascade (before: silently accepted, later declarations mis-nested
# and surfaced as unrelated E009 unknown-function errors).
match_log="$WORK_DIR/invalid-reserved_name_match.log"
[ "$(grep -c 'error\[' "$match_log")" -eq 1 ] ||
    { cat "$match_log" >&2; fail "reserved name: expected exactly one error"; }
grep -Fq 'error[E009]' "$match_log" && fail "reserved name cascaded into E009"
grep -Fq '`match` is a reserved keyword and cannot name a binding; rename the binding, for example `matchValue`' \
    "$match_log" || fail "reserved name: message"
grep -Fq '`إذا` is a reserved keyword' "$WORK_DIR/invalid-reserved_name_ar.log" ||
    fail "reserved name: Arabic message must name the keyword as written"

echo "PASS: safety syntax parses in six languages with the documented AST"
