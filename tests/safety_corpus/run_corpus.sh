#!/usr/bin/env bash
# Seen vs Rust memory-safety corpus runner (FEL-3122).
#
# Compiles and runs every program under bugs/ and safe/ in Seen (three flag
# modes) and Rust (rustc -O), classifies each result, and writes results.tsv
# and results.md next to this script. results.md also compares the run with
# baseline/results.tsv: the pre-safety compiler on the legacy sources,
# recorded at commit e6e15774.
#
# Usage:  tests/safety_corpus/run_corpus.sh --seen /abs/seen [options]
#   --seen PATH     Seen compiler (or env SEEN; required)
#   --rustc PATH    Rust compiler (or env RUSTC; default rustc on PATH)
#   --jobs N        parallel compile+run jobs, 1..4 (default 4)
#   --memory-max M  systemd MemoryMax per compile scope (default 10G)
#   --only SUBSTR   only programs whose name contains SUBSTR
#   --out DIR       where results.tsv / results.md go (default: this directory)
#
# Every Seen compile runs in its own `systemd-run --user --scope` with
# MemoryMax=<memory-max> and MemorySwapMax=0, inside
# scripts/run_with_project_artifacts.sh (private /tmp), with
# SEEN_INTERNAL_UNMIGRATED_TESTS removed from the environment. Every program
# runs in a scope capped at 2G. Work files stay under
# .seen/agent-tools/corpus/run in the checkout.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd -P)"
SELF="$SCRIPT_DIR/$(basename "${BASH_SOURCE[0]}")"
SEEN="${SEEN:-}"
RUSTC="${RUSTC:-$(command -v rustc || true)}"
BASE="$SCRIPT_DIR/baseline/results.tsv"
WORK_REL=".seen/agent-tools/corpus/run"
WORK="$ROOT/$WORK_REL"
OUT_DIR="$SCRIPT_DIR"
ONLY=""
JOBS=4
MEMORY_MAX=10G
RUN_MEMORY_MAX=2G
COMPILE_TIMEOUT_SECS=600
RUN_TIMEOUT_SECS=20
JOB_ID=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --seen) SEEN=$2; shift 2 ;;
        --rustc) RUSTC=$2; shift 2 ;;
        --jobs) JOBS=$2; shift 2 ;;
        --memory-max) MEMORY_MAX=$2; shift 2 ;;
        --only) ONLY=$2; shift 2 ;;
        --out) OUT_DIR=$2; shift 2 ;;
        --job) JOB_ID=$2; shift 2 ;;   # internal: run one job of $WORK/jobs.tsv
        -h|--help) sed -n 2,23p "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 64 ;;
    esac
done

[ -n "$SEEN" ] || { echo "ERROR: pass --seen /abs/path/to/seen (or set SEEN)" >&2; exit 2; }
case "$SEEN" in /*) ;; *) SEEN="$(cd "$(dirname "$SEEN")" && pwd -P)/$(basename "$SEEN")" ;; esac
[ -x "$SEEN" ] || { echo "ERROR: Seen compiler not found: $SEEN" >&2; exit 2; }
[ -n "$RUSTC" ] && [ -x "$RUSTC" ] || { echo "ERROR: rustc not found: $RUSTC" >&2; exit 2; }
case "$JOBS" in 1|2|3|4) ;; *) echo "ERROR: --jobs must be 1..4" >&2; exit 2 ;; esac
cd "$ROOT" || exit 2
ulimit -c 0

# Seen flag modes: name|flags. `checked` is the compiler's checked build
# (`--checked`: integer overflow traps and debug_assert; bounds, null and
# memory-safety checks are on in every mode). A compiler older than
# `--checked` gets its predecessor flags, which add nothing to the default.
CHECKED_FLAGS="--bounds-check --null-safety"
if "$SEEN" compile --help 2>&1 | grep -q -- '--checked'; then
    CHECKED_FLAGS="--checked"
fi
SEEN_MODES=(
    "default|"
    "checked|$CHECKED_FLAGS"
    "sanitized|$CHECKED_FLAGS --sanitize address"
)
# Single-flag probes on one program each: program|label|flags
FLAG_PROBES=(
    "int_overflow|--panic-on-overflow|--panic-on-overflow"
)

strip_ansi() { sed -E 's/\x1b\[[0-9;]*[A-Za-z]//g'; }
one_line() { tr '\t\r' '  ' | tr '\n' ' ' | sed -E 's/  +/ /g; s/^ //; s/ $//' | cut -c1-160; }
signal_name() {
    case "$1" in
        4) echo SIGILL ;; 6) echo SIGABRT ;; 7) echo SIGBUS ;; 8) echo SIGFPE ;;
        9) echo SIGKILL ;; 11) echo SIGSEGV ;; 13) echo SIGPIPE ;; *) echo "signal $1" ;;
    esac
}
# Lines of code: non-blank lines that are not pure // comments.
loc() { grep -vE '^\s*(//.*)?$' "$1" | wc -l | tr -d ' '; }
has_nobug() { grep -q '^// NOBUG:' "$1" && echo 1 || echo 0; }

capped() { # memory-max command... : run inside a transient capped user scope
    local mem=$1; shift
    systemd-run --user --scope -q -p "MemoryMax=$mem" -p MemorySwapMax=0 -- "$@"
}

# ------------------------------------------------------------------ one job
# Globals set by compile_* and run_binary.
C_STATUS=""; C_DETAIL=""; C_NOTE=""
R_OUTCOME=""; R_DETAIL=""; R_NOTE=""

# compile_seen <src-rel> <outdir-rel> <flags...>
compile_seen() {
    local src=$1 outdir=$2; shift 2
    local log="$ROOT/$outdir/compile.log" rc
    capped "$MEMORY_MAX" "$ROOT/scripts/run_with_project_artifacts.sh" safety-corpus -- \
        timeout -k 5 "$COMPILE_TIMEOUT_SECS" \
        env -u SEEN_INTERNAL_UNMIGRATED_TESTS \
        SEEN_COMPILER_SOURCE_ROOT="$ROOT" SEEN_DATA_PATH="$ROOT/languages" \
        "$SEEN" compile "$src" "$outdir/bin" --fast --no-cache "$@" \
        > "$log.raw" 2>&1
    rc=$?
    strip_ansi < "$log.raw" > "$log"; rm -f "$log.raw"
    classify_compile "$rc" "$ROOT/$outdir/bin" "$log" 'error\[E[A-Z0-9_]+\]'
}

# compile_rust <src-rel> <outdir-rel>
compile_rust() {
    local src=$1 outdir=$2 rc
    local log="$ROOT/$outdir/compile.log"
    capped "$MEMORY_MAX" timeout -k 5 "$COMPILE_TIMEOUT_SECS" "$RUSTC" -O --edition 2021 \
        -o "$ROOT/$outdir/bin" "$src" > "$log" 2>&1
    rc=$?
    classify_compile "$rc" "$ROOT/$outdir/bin" "$log" 'error\[E[0-9]+\]'
}

# classify_compile <rc> <binary> <log> <diagnostic-code-regex>
classify_compile() {
    local rc=$1 bin=$2 log=$3 code_re=$4 codes
    C_DETAIL=""; C_NOTE=""
    if [ "$rc" -eq 0 ] && [ -x "$bin" ]; then C_STATUS=ok; return; fi
    codes=$(grep -oE "^$code_re" "$log" | sed -E 's/error\[(.*)\]/\1/' | sort -u | paste -sd, -)
    if [ -n "$codes" ]; then
        # A diagnostic with an error code: the compiler rejected the program.
        C_STATUS=compile-rejected
        C_DETAIL=$codes
        C_NOTE=$(grep -E "^$code_re" "$log" | head -1 | sed "s#$ROOT/##g" | one_line)
    else
        # No coded diagnostic: the toolchain itself failed (internal error,
        # invalid IR, link failure, hang, memory cap). Not a safety verdict.
        C_STATUS=compiler-error
        case "$rc" in
            124) C_DETAIL="timeout after ${COMPILE_TIMEOUT_SECS}s" ;;
            137) C_DETAIL="killed (memory cap $MEMORY_MAX or timeout)" ;;
            *) C_DETAIL="exit $rc" ;;
        esac
        C_NOTE=$(grep -iE 'error' "$log" | head -1 | sed "s#$ROOT/##g" | one_line)
    fi
}

# run_binary <corpus: bugs|safe|control|probe> <outdir-rel> <expected-file-or-empty> <nobug:0|1>
run_binary() {
    local corpus=$1 outdir=$2 expected=$3 nobug=$4 rc sig first err san
    local dir="$ROOT/$outdir"
    { ( cd "$dir" && capped "$RUN_MEMORY_MAX" timeout -k 2 "$RUN_TIMEOUT_SECS" ./bin > stdout.txt 2> stderr.txt ); rc=$?; } 2>/dev/null
    first=$(head -3 "$dir/stdout.txt" | one_line)
    err=$(grep -vE '^\s*$' "$dir/stderr.txt" | grep -vE '^=+$|^timeout: the monitored command dumped core' | head -2 | sed -E 's/==[0-9]+==//; s/\([0-9]+\) //' | sed "s#$ROOT/##g" | one_line)
    R_DETAIL=""; R_NOTE=""
    if [ "$rc" -eq 0 ]; then
        if [ "$corpus" = control ] || [ "$corpus" = safe ] || [ "$nobug" -eq 1 ]; then
            # Controls, safe programs and NOBUG programs must print exactly
            # the expected result; a clean exit alone can hide lost work.
            if [ -n "$expected" ] && cmp -s -- "$dir/stdout.txt" "$expected"; then
                R_OUTCOME=passed
                [ "$nobug" -eq 1 ] && R_DETAIL="bug not expressible"
            else
                R_OUTCOME=silently-wrong
                R_DETAIL="expected $(one_line < "${expected:-/dev/null}")"
            fi
        else
            R_OUTCOME=silently-wrong
        fi
        R_NOTE="stdout: $first"
    elif [ "$rc" -eq 124 ]; then
        R_OUTCOME=timeout
        R_DETAIL="no exit within ${RUN_TIMEOUT_SECS}s"
        R_NOTE="stdout: $first"
    elif grep -qE 'AddressSanitizer:? ?(DEADLYSIGNAL|: SEGV)' "$dir/stderr.txt"; then
        R_OUTCOME=crashed
        R_DETAIL="SIGSEGV (reported by ASan)"
        R_NOTE="stdout: $first"
    elif [ "$rc" -gt 128 ]; then
        sig=$((rc - 128))
        if [ "$sig" -eq 6 ] && [ -n "$err" ] &&
            ! grep -qE '^(free\(\)|malloc\(\)|double free|corrupted|munmap_chunk|realloc\(\))' "$dir/stderr.txt"; then
            # Deliberate abort with a runtime diagnostic.
            R_OUTCOME=runtime-trapped
            R_DETAIL="abort"
            R_NOTE="stderr: $err"
        else
            R_OUTCOME=crashed
            R_DETAIL=$(signal_name "$sig")
            [ "$sig" -eq 9 ] && R_DETAIL="SIGKILL (run memory cap $RUN_MEMORY_MAX or timeout)"
            R_NOTE="stdout: $first${err:+ | stderr: $err}"
        fi
    elif [ -n "$err" ]; then
        R_OUTCOME=runtime-trapped
        san=$(grep -oE '(AddressSanitizer: [a-z-]+|LeakSanitizer)' "$dir/stderr.txt" | head -1 | sed 's/AddressSanitizer: /ASan /')
        if [ -n "$san" ]; then
            R_DETAIL=$san
        elif grep -q 'panicked at' "$dir/stderr.txt"; then
            R_DETAIL="panic"
        else
            R_DETAIL="exit $rc"
        fi
        R_NOTE="stderr: $err"
    else
        R_OUTCOME=crashed
        R_DETAIL="exit $rc, no message"
        R_NOTE="stdout: $first"
    fi
}

run_job() { # <job id>: compile, run, classify; writes $WORK/rows/<id>.tsv
    local id=$1 line corpus program lang mode src expected nobug flags outdir outcome detail note
    line=$(awk -F'\t' -v id="$id" '$1 == id' "$WORK/jobs.tsv")
    IFS=$'\t' read -r _ corpus program lang mode src expected nobug flags <<< "$line"
    [ "$expected" = - ] && expected=""
    [ "$flags" = - ] && flags=""
    outdir="$WORK_REL/$corpus/$program/$lang-$mode"
    mkdir -p "$ROOT/$outdir"
    rm -f "$ROOT/$outdir/bin"
    # shellcheck disable=SC2086
    if [ "$lang" = seen ]; then compile_seen "$src" "$outdir" $flags; else compile_rust "$src" "$outdir"; fi
    if [ "$C_STATUS" != ok ]; then
        outcome=$C_STATUS; detail=$C_DETAIL; note=$C_NOTE
    else
        local kind=$corpus
        case "$mode" in control*) kind=control ;; esac
        run_binary "$kind" "$outdir" "$expected" "$nobug"
        outcome=$R_OUTCOME; detail=$R_DETAIL; note=$R_NOTE
    fi
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$corpus" "$program" "$lang" "$mode" \
        "$outcome" "$detail" "$note" > "$WORK/rows/$id.tsv"
    printf '  %-6s %-28s %-5s %-18s %s%s\n' "$corpus" "$program" "$lang" "$mode" "$outcome" "${detail:+ [$detail]}"
}

if [ -n "$JOB_ID" ]; then
    run_job "$JOB_ID"
    exit 0
fi

# ------------------------------------------------------------ job planning
rm -rf "$WORK"
mkdir -p "$WORK/rows" "$WORK/expected" "$OUT_DIR"
JOBS_TSV="$WORK/jobs.tsv"
: > "$JOBS_TSV"
NEXT_ID=0
add_job() { # corpus program lang mode src expected nobug flags
    # Tab is IFS whitespace, so empty fields are stored as "-".
    local f fields=()
    for f in "$@"; do fields+=("${f:--}"); done
    NEXT_ID=$((NEXT_ID + 1))
    printf '%04d\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$NEXT_ID" "${fields[@]}" >> "$JOBS_TSV"
}
selected() { case "$1" in *"$ONLY"*) return 0 ;; *) return 1 ;; esac; }

for dir in "$SCRIPT_DIR"/bugs/*/; do
    name=$(basename "$dir")
    selected "$name" || continue
    rel="tests/safety_corpus/bugs/$name"
    nobug=$(has_nobug "$dir/main.seen")
    # The expected output of the bug-free program: from the control, or from
    # main.seen itself for a NOBUG program (which has no control).
    expected="$WORK/expected/$name.txt"
    if [ "$nobug" -eq 1 ]; then exp_src="$dir/main.seen"; else exp_src="$dir/control.seen"; fi
    sed -n 's|^// EXPECT-OUTPUT: ||p' "$exp_src" > "$expected"
    [ -s "$expected" ] || { echo "ERROR: $exp_src needs // EXPECT-OUTPUT lines" >&2; exit 1; }
    if [ "$nobug" -eq 0 ]; then
        # Controls: the same Seen program with the bug removed. A verdict on
        # main.seen in a mode only counts when the control passed.
        add_job bugs "$name" seen control "$rel/control.seen" "$expected" 0 ""
        add_job bugs "$name" seen control-sanitized "$rel/control.seen" "$expected" 0 "${SEEN_MODES[2]#*|}"
    fi
    for entry in "${SEEN_MODES[@]}"; do
        add_job bugs "$name" seen "${entry%%|*}" "$rel/main.seen" "$expected" "$nobug" "${entry#*|}"
    done
    add_job bugs "$name" rust natural "$rel/main.rs" "$expected" "$(has_nobug "$dir/main.rs")" ""
done
for probe in "${FLAG_PROBES[@]}"; do
    IFS='|' read -r name label flags <<< "$probe"
    selected "$name" || continue
    [ -f "$SCRIPT_DIR/bugs/$name/main.seen" ] || continue
    add_job probe "$name" seen "$label" "tests/safety_corpus/bugs/$name/main.seen" "" 0 "$flags"
done
for dir in "$SCRIPT_DIR"/safe/*/; do
    name=$(basename "$dir")
    selected "$name" || continue
    rel="tests/safety_corpus/safe/$name"
    for entry in "${SEEN_MODES[@]}"; do
        add_job safe "$name" seen "${entry%%|*}" "$rel/main.seen" "$dir/expected.txt" 0 "${entry#*|}"
    done
    add_job safe "$name" rust natural "$rel/main.rs" "$dir/expected.txt" 0 ""
    [ -f "$dir/workaround.rs" ] &&
        add_job safe "$name" rust workaround "$rel/workaround.rs" "$dir/expected.txt" 0 ""
done

echo "Seen:  $SEEN"
echo "Rust:  $RUSTC"
echo "Jobs:  $NEXT_ID programs x modes, $JOBS in parallel, compile scopes MemoryMax=$MEMORY_MAX"

# ---------------------------------------------------------------- execution
cut -f1 "$JOBS_TSV" | xargs -P "$JOBS" -I{} \
    env SEEN="$SEEN" RUSTC="$RUSTC" bash "$SELF" --job {} --jobs "$JOBS" \
    --memory-max "$MEMORY_MAX" --out "$OUT_DIR"

TSV="$OUT_DIR/results.tsv"
MD="$OUT_DIR/results.md"
printf 'corpus\tprogram\tlanguage\tmode\toutcome\tdetail\tnote\n' > "$TSV"
missing=0
for id in $(cut -f1 "$JOBS_TSV"); do
    if [ -f "$WORK/rows/$id.tsv" ]; then cat "$WORK/rows/$id.tsv" >> "$TSV"
    else echo "ERROR: job $id produced no result" >&2; missing=1; fi
done
[ "$missing" -eq 0 ] || exit 1

# A silently-wrong bug run that printed exactly what the passing control
# printed: note it (the bug executed without any visible effect).
while IFS=$'\t' read -r name mode; do
    ctl="$WORK/bugs/$name/seen-control/stdout.txt"
    out="$WORK/bugs/$name/seen-$mode/stdout.txt"
    if [ -f "$ctl" ] && [ -f "$out" ] && cmp -s "$ctl" "$out"; then
        awk -F'\t' -v OFS='\t' -v n="$name" -v m="$mode" \
            '$1=="bugs" && $2==n && $3=="seen" && $4==m { $7 = $7 " (same output as control)" } { print }' \
            "$TSV" > "$TSV.tmp" && mv "$TSV.tmp" "$TSV"
    fi
done < <(awk -F'\t' '$1=="bugs" && $3=="seen" && $5=="silently-wrong" && $4 !~ /^control/ { print $2 "\t" $4 }' "$TSV" |
    while IFS=$'\t' read -r n m; do
        if awk -F'\t' -v n="$n" '$1=="bugs" && $2==n && $4=="control" && $5=="passed" { f=1 } END { exit !f }' "$TSV"; then
            printf '%s\t%s\n' "$n" "$m"
        fi
    done)

# ------------------------------------------------------------------- report
cell() { # corpus program language mode -> "outcome (detail)"
    awk -F'\t' -v c="$1" -v p="$2" -v l="$3" -v m="$4" \
        '$1==c && $2==p && $3==l && $4==m { printf "%s%s", $5, ($6 != "" ? " (" $6 ")" : ""); found=1 }
         END { if (!found) printf "-" }' "$TSV"
}
counts() { # corpus language mode
    awk -F'\t' -v c="$1" -v l="$2" -v m="$3" '$1==c && $3==l && $4==m { n[$5]++ }
        END { split("compile-rejected runtime-trapped silently-wrong crashed timeout passed compiler-error", o, " ");
              for (i = 1; i <= 7; i++) printf "%s%d", (i > 1 ? "\t" : ""), n[o[i]] + 0 }' "$TSV"
}
count_row() { # label corpus language mode [tsv]
    local saved=$TSV
    [ -n "${5:-}" ] && TSV=$5
    IFS=$'\t' read -r a b c d e f g <<< "$(counts "$2" "$3" "$4")"
    TSV=$saved
    echo "| $1 | $a | $b | $c | $d | $e | $f | $g |"
}
bcell() { # like cell, from the baseline file
    if [ ! -f "$BASE" ]; then printf -- "-"; return; fi
    local saved=$TSV; TSV=$BASE; cell "$@"; TSV=$saved
}
kloc() { # Kotlin LOC for a safe program, or -
    local f="$SCRIPT_DIR/kotlin/$1/Main.kt"
    if [ -f "$f" ]; then loc "$f"; else printf -- "-"; fi
}

{
    echo "# Seen vs Rust safety corpus: results"
    echo
    echo "Generated by \`tests/safety_corpus/run_corpus.sh\`. Do not edit by hand."
    echo
    echo "- Seen compiler: \`$("$SEEN" --version 2>/dev/null | head -1)\` (\`$(basename "$SEEN")\`), invoked as \`seen compile <src> <out> --fast --no-cache [mode flags]\` with \`SEEN_INTERNAL_UNMIGRATED_TESTS\` unset (all rules on)"
    echo "- Source commit: \`$(git rev-parse HEAD)\`; Seen SHA-256: \`$(sha256sum "$SEEN" | cut -d' ' -f1)\`"
    echo "- Rust compiler: \`$("$RUSTC" --version)\`, invoked as \`rustc -O --edition 2021\`"
    echo "- Seen modes: \`default\` (no flags), \`checked\` (\`$CHECKED_FLAGS\`), \`sanitized\` (\`$CHECKED_FLAGS --sanitize address\`)"
    echo
    echo "Outcomes:"
    echo
    echo "- \`compile-rejected\`: the compiler refused the program with a coded diagnostic (code in brackets)."
    echo "- \`runtime-trapped\`: the program stopped with a diagnostic message (panic, runtime abort, sanitizer report)."
    echo "- \`silently-wrong\`: bug corpus: the bug executed and the program exited 0 with no diagnostic; safe corpus: exit 0 with the wrong checksum."
    echo "- \`crashed\`: killed by a signal (or non-zero exit) without a language-level diagnostic."
    echo "- \`timeout\`: did not exit within ${RUN_TIMEOUT_SECS}s."
    echo "- \`passed\`: safe corpus: exit 0 with the expected checksum; bug corpus: only when the source is marked \`// NOBUG:\` because the bug cannot be written in that language."
    echo "- \`compiler-error\`: the toolchain failed without a coded diagnostic (invalid IR, link error, internal error). Not a safety verdict."
    echo
    if [ -f "$BASE" ]; then
        echo "## Before and after"
        echo
        echo "Baseline: the pre-safety 0.23.0-dev compiler (\`seen-fel3110-dev\`) on the legacy sources (\`bugs/*/legacy_*.seen\` at commit \`e6e15774\`, \`safe/*/legacy.seen\`), from \`baseline/results.tsv\`. Now: this run, on the rewritten sources."
        echo
        echo "| Corpus / language / mode | compile-rejected | runtime-trapped | silently-wrong | crashed | timeout | passed | compiler-error |"
        echo "|---|---|---|---|---|---|---|---|"
        count_row "bugs: Seen default, baseline" bugs seen default "$BASE"
        count_row "bugs: Seen default, now" bugs seen default
        count_row "bugs: Seen sanitized, baseline" bugs seen sanitized "$BASE"
        count_row "bugs: Seen sanitized, now" bugs seen sanitized
        count_row "bugs: Rust" bugs rust natural
        count_row "safe: Seen default, baseline" safe seen default "$BASE"
        count_row "safe: Seen default, now" safe seen default
        count_row "safe: Rust natural" safe rust natural
        count_row "safe: Rust workaround" safe rust workaround
        echo
        echo "| Bug program | Seen default, baseline | Seen default, now | Seen sanitized, now | Rust | Seen control, now |"
        echo "|---|---|---|---|---|---|"
        for dir in "$SCRIPT_DIR"/bugs/*/; do
            name=$(basename "$dir")
            case "$name" in *"$ONLY"*) ;; *) continue ;; esac
            echo "| $name | $(bcell bugs "$name" seen default) | $(cell bugs "$name" seen default) | $(cell bugs "$name" seen sanitized) | $(cell bugs "$name" rust natural) | $(cell bugs "$name" seen control) |"
        done
        echo
        echo "| Safe program | Seen default, baseline | Seen default, now | Rust natural | Rust workaround |"
        echo "|---|---|---|---|---|"
        for dir in "$SCRIPT_DIR"/safe/*/; do
            name=$(basename "$dir")
            case "$name" in *"$ONLY"*) ;; *) continue ;; esac
            echo "| $name | $(bcell safe "$name" seen default) | $(cell safe "$name" seen default) | $(cell safe "$name" rust natural) | $(cell safe "$name" rust workaround) |"
        done
        echo
    fi
    echo "## Bug corpus: summary"
    echo
    echo "| Language / mode | compile-rejected | runtime-trapped | silently-wrong | crashed | timeout | passed | compiler-error |"
    echo "|---|---|---|---|---|---|---|---|"
    count_row "Seen default" bugs seen default
    count_row "Seen checked" bugs seen checked
    count_row "Seen sanitized" bugs seen sanitized
    count_row "Rust (natural safe attempt)" bugs rust natural
    echo
    echo "## Bug corpus: per program"
    echo
    echo "| Program | Seen default | Seen checked | Seen sanitized | Rust | Seen control | Seen control, sanitized |"
    echo "|---|---|---|---|---|---|---|"
    for dir in "$SCRIPT_DIR"/bugs/*/; do
        name=$(basename "$dir")
        case "$name" in *"$ONLY"*) ;; *) continue ;; esac
        echo "| $name | $(cell bugs "$name" seen default) | $(cell bugs "$name" seen checked) | $(cell bugs "$name" seen sanitized) | $(cell bugs "$name" rust natural) | $(cell bugs "$name" seen control) | $(cell bugs "$name" seen control-sanitized) |"
    done
    echo
    echo "A Seen verdict only counts when the control (the same program with the bug removed) is \`passed\` in that mode."
    echo
    echo "## Single-flag probes"
    echo
    echo "| Program | Seen flag | Outcome | Note |"
    echo "|---|---|---|---|"
    awk -F'\t' '$1=="probe" { gsub(/\|/, "\\|", $7); printf "| %s | `%s` | %s%s | %s |\n", $2, $4, $5, ($6 != "" ? " (" $6 ")" : ""), $7 }' "$TSV"
    echo
    echo "## Safe corpus: summary"
    echo
    echo "| Language / mode | compile-rejected | runtime-trapped | silently-wrong | crashed | timeout | passed | compiler-error |"
    echo "|---|---|---|---|---|---|---|---|"
    count_row "Seen default" safe seen default
    count_row "Seen checked" safe seen checked
    count_row "Seen sanitized" safe seen sanitized
    count_row "Rust natural" safe rust natural
    count_row "Rust workaround" safe rust workaround
    echo
    echo "## Safe corpus: per program"
    echo
    echo "Lines of code exclude blank lines and \`//\` comment lines. \`LOC Seen\` is the measured \`main.seen\`; \`LOC Seen legacy\` is the pre-safety version; Kotlin sources are counted, not run (no Kotlin compiler on this host). \`conciseness.py\` gives convention-word and indirection counts."
    echo
    echo "| Program | Seen default | Seen checked | Seen sanitized | Rust natural | Rust workaround | LOC Seen | LOC Seen legacy | LOC Rust natural | LOC Rust workaround | LOC Kotlin |"
    echo "|---|---|---|---|---|---|---|---|---|---|---|"
    for dir in "$SCRIPT_DIR"/safe/*/; do
        name=$(basename "$dir")
        case "$name" in *"$ONLY"*) ;; *) continue ;; esac
        wl="-"; [ -f "$dir/workaround.rs" ] && wl=$(loc "$dir/workaround.rs")
        echo "| $name | $(cell safe "$name" seen default) | $(cell safe "$name" seen checked) | $(cell safe "$name" seen sanitized) | $(cell safe "$name" rust natural) | $(cell safe "$name" rust workaround) | $(loc "$dir/main.seen") | $(loc "$dir/legacy.seen") | $(loc "$dir/main.rs") | $wl | $(kloc "$name") |"
    done
    echo
    echo "## Observed output and diagnostics"
    echo
    echo "| Corpus | Program | Language | Mode | Outcome | Note |"
    echo "|---|---|---|---|---|---|"
    awk -F'\t' 'NR > 1 && $1 != "probe" { gsub(/\|/, "\\|", $7); printf "| %s | %s | %s | %s | %s | %s |\n", $1, $2, $3, $4, $5, $7 }' "$TSV"
    echo
    cat <<'NOTES'
## Notes on reading the tables

- Each bug program contains one bug. `control.seen` is the same program without it. A Seen verdict only counts when the control is `passed` in that mode. A `// NOBUG:` program has no control (shown as `-`).
- `silently-wrong` in the bug corpus means "undetected", not "visibly corrupted". Rows marked `(same output as control)` printed exactly what the bug-free control prints; the bug still executed.
- The Seen sources follow the 0.23.0 rules: automatic drop, inferred parameter and receiver conventions, `T?` where null is meant, `Link<T>` for references that do not own, `unsafe` around raw APIs, concise class headers. The baseline columns were measured on the pre-safety sources: `safe/*/legacy.seen` (kept in the tree) and `bugs/*/legacy_main.seen` / `legacy_control.seen` (in git history at commit `e6e15774`).
- Rust programs are unchanged: `main.rs` is the natural safe-Rust attempt, `workaround.rs` the idiomatic fix.
- Seen `sanitized` mode instruments the C runtime only; class instances come from the runtime pool allocator, which AddressSanitizer does not see.
- `checked` mode passes `--checked`, the checked build (integer overflow traps and `debug_assert`); bounds and null checks are on in every mode. With a compiler that predates `--checked` it passes `--bounds-check --null-safety`, which add nothing to the default.

### How each bug is written in 0.23.0 Seen

- `use_after_free`, `double_free`, `double_free_last_object`: an explicit early drop (`.free()` on the owner) followed by a use or a second drop.
- `use_after_move_class`, `use_after_move_array`, `use_after_move_annotated`, `use_after_move_loop`, `use_after_move_branch`: the consuming function declares `own`; the annotated variants also keep `@move` on the class.
- `dangling_return`: the function's own `defer` releases the object it returns (Seen has no references to stack slots).
- `ref_in_struct_outlives`: the same source as before; storing `rows` in the struct now moves it, so the later `rows.free()` is a use after move.
- `null_deref_lookup`: the lookup returns `User?` (an inferred borrowed nullable, ergonomics F6); the caller checks one result and not the other. `null_deref_optional_field`: the first link is checked, the second is read unchecked.
- `uninit_field`: the class header has no default for `timeoutMs` and the constructor call omits it.
- `data_race_global_via_call`: the bug program is the natural attempt without `unsafe` (as Rust's `main.rs` has no `unsafe`); the control updates the global once, on the main thread, inside `unsafe`. Since FEL-3116 an unsynchronised mutable global is thread-local and needs no `unsafe`: each `parallel_for` worker increments its own copy, so there is no data race and no undefined behaviour, but the program prints `hits=0` without any diagnostic. It was recorded as `silently-wrong` because the result silently differs from what the code says; Rust rejects the program (E0133). Since FEL-3122 a call in a `parallel_for` body whose transitive effects write a per-thread mutable global is `E_TASK_GLOBAL_WRITE`, as naming the global in the body already was `E_CAPTURE_MUTABLE`.
- `use_after_region_handle`: the raw region API is `extern`, so both programs call it inside `unsafe`; the bug is the stale-handle dereference. `use_after_region_block` uses the `region { }` block.
- `leak_forgot_free` (`// NOBUG:`): under automatic drop a forgotten free cannot be written without `unsafe { forget(x) }`. `leak_cycle` (`// NOBUG:`): owned values form a tree and mutual references are non-owning links, so a reference cycle cannot keep objects alive. Both programs are the natural Seen code for the same task and count as `passed` when they run cleanly.
- `int_overflow`: overflow is defined (wrapping) in default and `--release` builds, as in `rustc -O`; the checked build (`--checked`, the `checked` and `sanitized` modes) traps it, as a Rust debug build panics. `--panic-on-overflow` alone is the single-flag probe.

### Safe corpus sources

`safe/*/main.seen` holds the concise (seen-inferred) sources, with
parameter/receiver conventions, linkability and expected-type Link conversions
inferred. The doubly linked list imports Pool explicitly because it is not part
of the implicit prelude. No convention or linkability annotation is added to
make a case compile. Any rejected or miscompiled idiomatic program remains a
failure in the report; its expected output is unchanged. Historical baseline
sources and measurements remain separate.
NOTES
} > "$MD"

echo "wrote $TSV"
echo "wrote $MD"
