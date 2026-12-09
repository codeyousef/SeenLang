#!/usr/bin/env bash
# x86-64 System V String ABI (codegen/ir_win64_abi.seen, lowerSysVStringAbi):
# external symbols with String-shaped aggregates get clang's exact
# signature (split (i64, ptr) pairs, byval once registers run out, literal
# { i64, ptr } results), so ThinLTO inlines runtime String functions into
# Seen code. Checks the lowered IR, that results are unchanged, and that
# the lowered build has no calls left where the unlowered one has two.
set -euo pipefail

ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-sysv-string-abi
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"

if [ "$(uname -m)" != x86_64 ]; then
    echo "PASS: System V String ABI contract (skipped: not x86-64)"
    exit 0
fi
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
WORK_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/sysv-abi.XXXXXX")"
FIXTURES="$ROOT_DIR/tests/fixtures/sysv-string-abi"
trap 'status=$?; [ $status -eq 0 ] && rm -rf -- "$WORK_DIR" || echo "Preserved: $WORK_DIR" >&2; exit $status' EXIT
fail() { echo "FAIL: System V String ABI contract: $*" >&2; exit 1; }
[ -s "$FIXTURES/module.ll" ] || fail "the LLVM input fixture is missing or empty"

bash "$ATTESTED_SEEN" "$COMPILER" compile \
    "$ROOT_DIR/compiler_seen/tests/sysv_string_abi.seen" "$WORK_DIR/lower" \
    --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 >"$WORK_DIR/driver.log" 2>&1 ||
    fail "the driver does not compile (see $WORK_DIR/driver.log)"
"$WORK_DIR/lower" "$FIXTURES/module.ll" "$WORK_DIR/lowered.ll" >/dev/null ||
    fail "the pass failed"
grep -Fq 'declare i64 @seen_byte_at(i64, ptr, i64)' "$WORK_DIR/lowered.ll" ||
    fail "a String argument is not split into (i64, ptr)"
grep -Fq 'declare { i64, ptr } @seen_pick(i64, ptr, i64, ptr, i64, ptr, ptr byval(%SeenString) align 8)' \
    "$WORK_DIR/lowered.ll" || fail "the fourth String is not byval / result not { i64, ptr }"
grep -Fq 'define i64 @seen_user_len(i64 %sv.a0.0, ptr %sv.a0.1)' "$WORK_DIR/lowered.ll" ||
    fail "an external Seen definition has no C ABI entry point"
grep -Fq 'declare i64 @seen_scalar_only(i64, ptr)' "$WORK_DIR/lowered.ll" ||
    fail "a scalar-only symbol changed"

clang -O2 -flto=thin -c "$FIXTURES/runtime.c" -o "$WORK_DIR/rt.o"
for variant in plain lowered; do
    source="$FIXTURES/module.ll"
    [ "$variant" = lowered ] && source="$WORK_DIR/lowered.ll"
    opt -O3 "$source" -o "$WORK_DIR/$variant.bc"
    clang -O2 -flto=thin -fuse-ld=lld "$WORK_DIR/$variant.bc" "$WORK_DIR/rt.o" \
        -o "$WORK_DIR/$variant" 2>"$WORK_DIR/$variant.link.log"
    set +e
    "$WORK_DIR/$variant" a b
    echo $? >"$WORK_DIR/$variant.status"
    set -e
    objdump -d --no-show-raw-insn "$WORK_DIR/$variant" |
        awk '/<main>:/,/^$/' | grep -cE 'call|jmp.*<seen_' \
        >"$WORK_DIR/$variant.calls" || true
done
[ "$(cat "$WORK_DIR/plain.status")" = 0 ] ||
    fail "the plain program disagrees with the independent expected value"
[ "$(cat "$WORK_DIR/lowered.status")" = 0 ] ||
    fail "the lowered program disagrees with the independent expected value"
[ "$(cat "$WORK_DIR/plain.calls")" = 2 ] ||
    fail "the plain program does not retain the two runtime String calls"
[ "$(cat "$WORK_DIR/lowered.calls")" = 0 ] ||
    fail "runtime String calls were not inlined after ThinLTO"
# AArch64 (Linux and Apple): clang's [2 x i64] form. Checked at the IR level
# (no AArch64 machine needed): after linking with the clang-compiled runtime
# and opt -O3, the lowered module has no runtime String calls left in main.
"$WORK_DIR/lower" "$FIXTURES/module.ll" "$WORK_DIR/a64.ll" aarch64 >/dev/null ||
    fail "the AArch64 pass failed"
grep -Fq 'declare i64 @seen_byte_at([2 x i64], i64)' "$WORK_DIR/a64.ll" ||
    fail "AArch64: a String argument is not [2 x i64]"
grep -Fq 'declare [2 x i64] @seen_pick([2 x i64], [2 x i64], [2 x i64], [2 x i64])' \
    "$WORK_DIR/a64.ll" || fail "AArch64: String result is not [2 x i64]"
for triple in aarch64-unknown-linux-gnu arm64-apple-macosx14.0.0; do
    clang --target="$triple" -O2 -S -emit-llvm "$FIXTURES/runtime.c" -o - |
        sed -E 's/"(target-cpu|target-features|tune-cpu)"="[^"]*"//g' \
        >"$WORK_DIR/rt-$triple.ll"
    for variant in plain lowered; do
        source="$FIXTURES/module.ll"
        [ "$variant" = lowered ] && source="$WORK_DIR/a64.ll"
        { echo "target triple = \"$triple\""; cat "$source"; } \
            >"$WORK_DIR/m-$triple-$variant.ll"
        llvm-link "$WORK_DIR/m-$triple-$variant.ll" "$WORK_DIR/rt-$triple.ll" \
            -o "$WORK_DIR/l-$triple-$variant.bc"
        opt -O3 "$WORK_DIR/l-$triple-$variant.bc" -S -o "$WORK_DIR/l-$triple-$variant.ll"
    done
    lowered_calls=$(awk '/define.*@main/,/^}/' "$WORK_DIR/l-$triple-lowered.ll" |
        grep -cE 'call .*@seen_(byte_at|pick|user_len)' || true)
    [ "$lowered_calls" = 0 ] || fail "$triple: runtime String calls were not inlined"
done

echo "PASS: System V String ABI contract (AArch64 Linux and Apple [2 x i64] inlined; split pairs, byval, C entry points; inlined after ThinLTO: $(cat "$WORK_DIR/plain.calls") calls -> 0)"
