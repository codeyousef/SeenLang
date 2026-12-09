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
    grep -Eq 'call ptr @seen_inline_storage_alloc\(i64 88, i64 8\)' "$body"
    grep -Eq 'call void @seen_inline_storage_free\(ptr (nonnull )?%[^,]+, i64 88, i64 8\)' "$body"
    # Check every warmup/loop allocation and free, not merely one matching call.
    if grep -F '@seen_inline_storage_alloc(' "$body" |
        grep -Ev 'call ptr @seen_inline_storage_alloc\(i64 88, i64 8\)'; then
        echo "FAIL: ordinary class allocation changed requested size/alignment ($profile)" >&2
        exit 1
    fi
    if grep -F '@seen_inline_storage_free(' "$body" |
        grep -Ev 'call void @seen_inline_storage_free\(ptr (nonnull )?%[^,]+, i64 88, i64 8\)'; then
        echo "FAIL: ordinary class free changed requested size/alignment ($profile)" >&2
        exit 1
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
grep -Eq 'call ptr @seen_inline_storage_alloc\(i64 %[^,]+, i64 %[^)]+\)' "$ORDINARY_IR"
grep -Eq 'call void @seen_inline_storage_free\(ptr %[^,]+, i64 %[^,]+, i64 %[^)]+\)' "$ORDINARY_IR"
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
