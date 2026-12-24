#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
ASAN_RUNNER="$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh"
SCOPE=seen-class-destruction-accounting
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
SOURCE="$ROOT_DIR/tests/fixtures/class-destruction-accounting/lifecycle.seen"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/class-destruction.XXXXXX")"

cleanup() {
    local status=$?
    case "$WORK_DIR" in
        "$SEEN_ARTIFACT_ROOT"/class-destruction.*)
            if [ "$status" -eq 0 ] && [ -z "${SEEN_KEEP_TMP:-}" ]; then
                [ -d "$WORK_DIR" ] && [ ! -L "$WORK_DIR" ] &&
                    rm -rf -- "$WORK_DIR"
            else
                echo "Preserved class-destruction artifacts: $WORK_DIR" >&2
            fi
            ;;
        *) status=1 ;;
    esac
    exit "$status"
}
trap cleanup EXIT

run_compiler() {
    bash "$ATTESTED_SEEN" "$COMPILER" "$@"
}

# Layout and physical allocator accounting are independent oracles. Fold the
# target's actual LLVM data layout so a request anywhere in the 81..96-byte
# pool class cannot accidentally satisfy the native 96-byte slot assertion.
OPT_BIN="$(command -v opt)" || {
    echo "LLVM opt is required for the independent class layout check" >&2
    exit 1
}
# Print one function of an LLVM module; opt drops the quotes of a symbol
# that needs none, so match both spellings.
extract_function() {
    local module=$1
    local name=$2
    awk -v plain="@$name(" -v quoted="@\"$name\"(" '
        /^define / && (index($0, plain) || index($0, quoted)) { inside = 1 }
        inside { print }
        inside && /^}/ { exit }
    ' "$module"
}
assert_exact_frees() {
    local profile=$1
    local body=$2
    local what=$3
    if grep -F '@seen_inline_storage_free(' "$body" |
        grep -Ev 'call void @seen_inline_storage_free\(ptr (align [0-9]+ )?(nonnull )?%[^,]+, i64 88, i64 8\)'; then
        echo "FAIL: $what free changed requested size/alignment ($profile)" >&2
        exit 1
    fi
}
assert_ordinary_layout() {
    local profile=$1
    local ir_dir=$2
    local module
    local modules=()
    for module in "$ir_dir"/*.ll; do
        [ -f "$module" ] || continue
        if grep -Eq '^define .*@exerciseOrdinaryClass\(' "$module"; then
            modules+=("$module")
        fi
    done
    if [ "${#modules[@]}" -ne 1 ]; then
        echo "FAIL: expected one ordinary class owner module ($profile)" >&2
        exit 1
    fi
    local folded="$WORK_DIR/ordinary-folded-$profile.ll"
    local body="$WORK_DIR/ordinary-layout-$profile.ll"
    timeout --foreground --kill-after=5s 60s "$OPT_BIN" -S \
        -passes=instcombine -o "$folded" "${modules[0]}" \
        >"$WORK_DIR/layout-$profile.log" 2>&1
    # instcombine marks a free of a just-allocated owner `ptr nonnull`; the
    # size and alignment are what this contract checks.
    sed -n '/^define .*@exerciseOrdinaryClass(/,/^}/p' "$folded" >"$body"
    grep -Eq 'call (align [0-9]+ dereferenceable_or_null\(88\) )?ptr @seen_inline_storage_alloc\(i64 88, i64 8\)' "$body"
    # Check every warmup/loop allocation and free, not merely one matching call.
    if grep -F '@seen_inline_storage_alloc(' "$body" |
        grep -Ev 'call (align [0-9]+ dereferenceable_or_null\(88\) )?ptr @seen_inline_storage_alloc\(i64 88, i64 8\)'; then
        echo "FAIL: ordinary class allocation changed requested size/alignment ($profile)" >&2
        exit 1
    fi
    assert_exact_frees "$profile" "$body" "ordinary class"
    # Under drop mode an explicit free() releases the owner through the
    # class's own drop glue (region-aware: __drop defers a regional object,
    # __region_drop releases heap storage). Follow that route: the caller
    # either frees the storage itself or calls the class glue, and the glue
    # releases exactly the 88-byte/alignment-8 request.
    local glue_calls=0
    if grep -Eq 'call void @"?LargeAccountedValue\.__drop"?\(' "$body"; then
        glue_calls=1
    fi
    if [ "$glue_calls" -eq 0 ] &&
        ! grep -Eq 'call void @seen_inline_storage_free\(' "$body"; then
        echo "FAIL: ordinary class owner is never released ($profile)" >&2
        exit 1
    fi
    if [ "$glue_calls" -eq 1 ]; then
        local drop_body="$WORK_DIR/ordinary-drop-$profile.ll"
        local storage_body="$WORK_DIR/ordinary-storage-$profile.ll"
        extract_function "$folded" 'LargeAccountedValue.__drop' >"$drop_body"
        extract_function "$folded" 'LargeAccountedValue.__region_drop' >"$storage_body"
        grep -Eq 'call void @"?LargeAccountedValue\.__region_drop"?\(' "$drop_body"
        if grep -F '@seen_inline_storage_free(' "$drop_body"; then
            echo "FAIL: ordinary class glue frees outside its storage release ($profile)" >&2
            exit 1
        fi
        if grep -F '@seen_inline_storage_alloc(' "$storage_body"; then
            echo "FAIL: ordinary class storage release allocates ($profile)" >&2
            exit 1
        fi
        grep -Eq 'call void @seen_inline_storage_free\(ptr (align [0-9]+ )?(nonnull )?%[^,]+, i64 88, i64 8\)' \
            "$storage_body"
        assert_exact_frees "$profile" "$storage_body" "ordinary class glue"
    else
        grep -Eq 'call void @seen_inline_storage_free\(ptr (align [0-9]+ )?(nonnull )?%[^,]+, i64 88, i64 8\)' "$body"
    fi
}

compile_and_run() {
    local profile=$1
    local output="$WORK_DIR/lifecycle-$profile"
    local ir_dir="$WORK_DIR/ir-$profile"
    local log="$WORK_DIR/$profile.log"
    local flags=(--no-cache --frozen --target-cpu=x86-64 --jobs 1
        --opt-jobs 1 --emit-module-ir-dir "$ir_dir")
    if [ "$profile" = release ]; then
        flags+=(--release --lto=thin)
    else
        flags+=(--fast)
    fi
    run_compiler check "$SOURCE" >"$log" 2>&1
    run_compiler compile "$SOURCE" "$output" "${flags[@]}" >>"$log" 2>&1
    assert_ordinary_layout "$profile" "$ir_dir"
    timeout --foreground --kill-after=5s 60s "$output" >>"$log" 2>&1
    grep -Fq 'PASS: compiler-generated class destruction restores accounting' \
        "$log"
}

compile_and_run fast
compile_and_run release

RELEASE_IR="$WORK_DIR/release.ll"
find "$WORK_DIR/ir-release" -maxdepth 1 -type f -name '*.ll' -print0 |
    sort -z | xargs -0 cat >"$RELEASE_IR"
# Preserve the raw aligned-storage ABI checks as well as the folded exact
# request checks above. Runtime accounting independently requires the physical
# 96-byte pool slot for this 88-byte/alignment-8 class.
ORDINARY_IR="$WORK_DIR/ordinary-class.ll"
sed -n '/^define .*@exerciseOrdinaryClass(/,/^}/p' "$RELEASE_IR" >"$ORDINARY_IR"
grep -Eq 'call (align [0-9]+ dereferenceable_or_null\([0-9]+\) )?ptr @seen_inline_storage_alloc\(i64 %[^,]+, i64 %[^)]+\)' "$ORDINARY_IR"
# The storage free is the caller's own, or the class glue's storage release.
extract_function "$RELEASE_IR" 'LargeAccountedValue.__region_drop' >>"$ORDINARY_IR"
grep -Eq 'call void @seen_inline_storage_free\(ptr (align [0-9]+ )?(nonnull )?%[^,]+, i64 %[^,]+, i64 %[^)]+\)' "$ORDINARY_IR"
if grep -Eq 'call void @free\(ptr %[^)]+\)' "$RELEASE_IR"; then
    echo "FAIL: compiler-generated class destruction still calls libc free" >&2
    exit 1
fi

ASAN_LOG="$WORK_DIR/asan.log"
run_compiler compile "$SOURCE" "$WORK_DIR/lifecycle-asan" --fast \
    --sanitize=address ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --frozen --target-cpu=x86-64 --jobs 1 \
    --opt-jobs 1 >"$ASAN_LOG" 2>&1
timeout --foreground --kill-after=5s 120s \
    bash "$ASAN_RUNNER" --target-root "$WORK_DIR" \
        --compile-log "$ASAN_LOG" -- "$WORK_DIR/lifecycle-asan" \
        >>"$ASAN_LOG" 2>&1
grep -Fq 'PASS: compiler-generated class destruction restores accounting' \
    "$ASAN_LOG"

echo "PASS: compiler-generated class destruction accounting contract"
