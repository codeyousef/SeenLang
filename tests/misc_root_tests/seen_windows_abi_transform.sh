#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

cat > "$TMP_DIR/input.ll" <<'IR_EOF'
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"

%SeenString = type { i64, ptr }

@.str = private unnamed_addr constant [1 x i8] c"\00"

declare %SeenString @borrowed_result(ptr) nounwind readonly
declare %SeenString @indexed_result(ptr) nounwind willreturn memory(argmem: read)

declare void @seen_arr_push_str(ptr nonnull, i64, ptr) nounwind willreturn
define internal void @__seen_w64n.seen_arr_push_str(ptr %sv.a0, %SeenString %sv.a1) alwaysinline align 2 {
  %sv.a1.0 = extractvalue %SeenString %sv.a1, 0
  %sv.a1.1 = extractvalue %SeenString %sv.a1, 1
  call void @seen_arr_push_str(ptr %sv.a0, i64 %sv.a1.0, ptr %sv.a1.1)
  ret void
}

declare { i64, ptr } @seen_str_concat_ss(i64, ptr, i64, ptr) nounwind readonly
define internal %SeenString @__seen_w64n.seen_str_concat_ss(%SeenString %sv.a0, %SeenString %sv.a1) alwaysinline align 2 {
  %sv.a0.0 = extractvalue %SeenString %sv.a0, 0
  %sv.a0.1 = extractvalue %SeenString %sv.a0, 1
  %sv.a1.0 = extractvalue %SeenString %sv.a1, 0
  %sv.a1.1 = extractvalue %SeenString %sv.a1, 1
  %sv.r = call { i64, ptr } @seen_str_concat_ss(i64 %sv.a0.0, ptr %sv.a0.1, i64 %sv.a1.0, ptr %sv.a1.1)
  %sv.r0 = extractvalue { i64, ptr } %sv.r, 0
  %sv.r1 = extractvalue { i64, ptr } %sv.r, 1
  %sv.v0 = insertvalue %SeenString undef, i64 %sv.r0, 0
  %sv.v1 = insertvalue %SeenString %sv.v0, ptr %sv.r1, 1
  ret %SeenString %sv.v1
}

define { i64, ptr } @exported_echo(i64 %sv.a0.0, ptr %sv.a0.1) align 2 {
  %sv.a0.v0 = insertvalue %SeenString undef, i64 %sv.a0.0, 0
  %sv.a0.v = insertvalue %SeenString %sv.a0.v0, ptr %sv.a0.1, 1
  %sv.r = call %SeenString @__seen_w64n.exported_echo(%SeenString %sv.a0.v)
  %sv.r0 = extractvalue %SeenString %sv.r, 0
  %sv.r1 = extractvalue %SeenString %sv.r, 1
  %sv.c0 = insertvalue { i64, ptr } undef, i64 %sv.r0, 0
  %sv.c1 = insertvalue { i64, ptr } %sv.c0, ptr %sv.r1, 1
  ret { i64, ptr } %sv.c1
}
define internal %SeenString @__seen_w64n.exported_echo(%SeenString %value.arg) align 2 {
entry:
  ret %SeenString %value.arg
}

define %SeenString @roundtrip(%SeenString %value.arg) {
entry:
  %slot = alloca %SeenString
  store %SeenString %value.arg, ptr %slot
  %loaded = load %SeenString, ptr %slot
  ret %SeenString %loaded
}

define void @caller(ptr %fnptr) {
entry:
  %ptr = getelementptr [1 x i8], ptr @.str, i64 0, i64 0
  %a = insertvalue %SeenString undef, i64 0, 0
  %b = insertvalue %SeenString %a, ptr %ptr, 1
  %c = call %SeenString @roundtrip(%SeenString %b)
  %d = call %SeenString @borrowed_result(ptr %ptr)
  %e = call %SeenString @indexed_result(ptr %ptr)
  call void @__seen_w64n.seen_arr_push_str(ptr %ptr, %SeenString %c)
  %f = call %SeenString @__seen_w64n.seen_str_concat_ss(%SeenString %d, %SeenString %e)
  call void %fnptr(%SeenString %f)
  ret void
}
IR_EOF

python3 "$ROOT_DIR/scripts/ll_win64_abi.py" "$TMP_DIR/input.ll" "$TMP_DIR/output.ll" >/dev/null

rg -q 'define void @roundtrip\(ptr sret\(%SeenString\) %_sret_out, ptr byval\(%SeenString\) %value.arg.byval\)' "$TMP_DIR/output.ll"
rg -q '  %value.arg = load %SeenString, ptr %value.arg.byval' "$TMP_DIR/output.ll"
rg -q 'store %SeenString %value.arg, ptr %slot' "$TMP_DIR/output.ll"
rg -q 'declare void @borrowed_result\(ptr sret\(%SeenString\), ptr\) nounwind$' "$TMP_DIR/output.ll"
rg -q 'declare void @indexed_result\(ptr sret\(%SeenString\), ptr\) nounwind willreturn$' "$TMP_DIR/output.ll"
rg -q 'declare void @seen_arr_push_str\(ptr, ptr byval\(%SeenString\)\) nounwind willreturn$' "$TMP_DIR/output.ll"
rg -q 'declare void @seen_str_concat_ss\(ptr sret\(%SeenString\), ptr byval\(%SeenString\), ptr byval\(%SeenString\)\) nounwind$' "$TMP_DIR/output.ll"
rg -q 'define void @exported_echo\(ptr sret\(%SeenString\) %_sret_out, ptr byval\(%SeenString\) %sv\.a0\.byval\) align 2 \{' "$TMP_DIR/output.ll"
rg -q 'call void %fnptr\(ptr byval\(%SeenString\) %_byval_[0-9]+\)' "$TMP_DIR/output.ll"
if rg -q 'declare void @(borrowed_result|indexed_result|seen_str_concat_ss).*\b(readonly|memory\()' "$TMP_DIR/output.ll"; then
    echo 'Windows sret declaration kept a value-return memory attribute' >&2
    exit 1
fi
if rg -q '^(declare|define) .*\{ i64, ptr \}' "$TMP_DIR/output.ll"; then
    echo 'Windows ABI transform left an unwrapped SysV { i64, ptr } signature' >&2
    exit 1
fi

OPT="$(command -v opt-20 2>/dev/null || command -v opt 2>/dev/null || true)"
if [[ -n "$OPT" ]]; then
    "$OPT" -passes=verify -disable-output "$TMP_DIR/output.ll"
fi
LLC="$(command -v llc-20 2>/dev/null || command -v llc 2>/dev/null || true)"
if [[ -n "$LLC" ]]; then
    "$LLC" "$TMP_DIR/output.ll" -o "$TMP_DIR/output.s" -mtriple=x86_64-w64-mingw32 -O0 --filetype=asm
fi

echo "windows ABI transform byval parameter test passed"
