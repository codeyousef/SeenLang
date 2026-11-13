target triple = "x86_64-pc-windows-msvc"
%SeenString = type { i64, ptr }

declare %SeenString @seen_echo(%SeenString) nounwind readonly
declare i64 @seen_size(%SeenString, i64) nounwind readonly

define %SeenString @seen_user(%SeenString %value) {
entry:
  ret %SeenString %value
}

define i64 @seen_probe(%SeenString %value) {
entry:
  %echoed = call %SeenString @seen_echo(%SeenString %value)
  %size = call i64 @seen_size(%SeenString %echoed, i64 1)
  ret i64 %size
}
