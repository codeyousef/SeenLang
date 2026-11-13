; Independent C oracle: runtime.c implements the three declarations below.
; Four distinct String values force the fourth argument onto the stack in the
; SysV C ABI. The result carries both the selected length and selected bytes.
%SeenString = type { i64, ptr }

@.first = private constant [8 x i8] c"first___"
@.second = private constant [8 x i8] c"ABCDEFGH"
@.third = private constant [8 x i8] c"abcdefgh"
@.fourth = private constant [8 x i8] c"fourth__"

declare i64 @seen_byte_at(%SeenString, i64)
declare %SeenString @seen_pick(%SeenString, %SeenString, %SeenString, %SeenString)
declare i64 @seen_scalar_only(i64, ptr)

; External Seen definitions also need a C ABI entry point, even though the
; direct Seen caller can use an internal aggregate implementation.
define i64 @seen_user_len(%SeenString %value) {
entry:
  %length = extractvalue %SeenString %value, 0
  ret i64 %length
}

define i32 @main(i32 %argc, ptr %argv) {
entry:
  %count = sext i32 %argc to i64
  %tooSmall = icmp slt i64 %count, 1
  %tooLarge = icmp sgt i64 %count, 5
  %invalid = or i1 %tooSmall, %tooLarge
  br i1 %invalid, label %badInput, label %probe
badInput:
  ret i32 2
probe:
  %secondLength = add i64 %count, 2
  %thirdLength = add i64 %count, 3
  %fourthLength = add i64 %count, 1
  %first0 = insertvalue %SeenString zeroinitializer, i64 %count, 0
  %first = insertvalue %SeenString %first0, ptr @.first, 1
  %second0 = insertvalue %SeenString zeroinitializer, i64 %secondLength, 0
  %second = insertvalue %SeenString %second0, ptr @.second, 1
  %third0 = insertvalue %SeenString zeroinitializer, i64 %thirdLength, 0
  %third = insertvalue %SeenString %third0, ptr @.third, 1
  %fourth0 = insertvalue %SeenString zeroinitializer, i64 %fourthLength, 0
  %fourth = insertvalue %SeenString %fourth0, ptr @.fourth, 1
  %picked = call %SeenString @seen_pick(%SeenString %first, %SeenString %second, %SeenString %third, %SeenString %fourth)
  %index = sub i64 %count, 1
  %actualByte = call i64 @seen_byte_at(%SeenString %picked, i64 %index)
  %actualLength = call i64 @seen_user_len(%SeenString %picked)
  ; a.len < d.len always chooses b. Its bytes start at ASCII A, independent
  ; of both the ABI pass and the runtime's result assembly.
  %expectedByte = add i64 %count, 64
  %wrongByte = icmp ne i64 %actualByte, %expectedByte
  %wrongLength = icmp ne i64 %actualLength, %secondLength
  %wrong = or i1 %wrongByte, %wrongLength
  %status = zext i1 %wrong to i32
  ret i32 %status
}
