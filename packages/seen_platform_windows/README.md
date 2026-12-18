# seen/platform-windows

Win32 windows, input and timers and XInput gamepads for Seen, calling
`user32.dll`, `kernel32.dll` and `xinput1_4.dll` directly (no C shim). Strings
cross as NUL-terminated UTF-16 for the `W` entry points.

```seen
import seen_platform_windows.win32.{Win32Window, WM_QUIT}

let window = Win32Window.create("My App", 800, 600)
while window.isRunning() == 1 { let _ = window.pollEvents() }
window.close()
```

`Win32Window` uses `DefWindowProcW` as its window procedure, so no Seen code
runs inside the system's message dispatch. `XInputGamepad` polls one of four
controller slots and applies the standard thumbstick deadzones and trigger
threshold. Build for Windows with `--target windows-x86_64`. The package
requests the `ffi`, `unsafe` and `native-link` capabilities.
