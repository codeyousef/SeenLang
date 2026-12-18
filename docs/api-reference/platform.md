# Platform Modules

Since 0.24, OS windowing, audio and input bindings are first-party packages
that call the system libraries directly, with no C shim:

| Package | Contents |
|---------|----------|
| `seen/sdl3` (`packages/seen_sdl3`) | SDL3: init, timers, events, windows, keyboard/mouse state, clipboard, Vulkan and Metal surfaces, gamepads, virtual joysticks, audio streams |
| `seen/window` (`packages/seen_window`) | A portable `Window` and typed events on SDL3 |
| `seen/gamepad` (`packages/seen_gamepad`) | Gamepad hotplug, buttons with edges, deadzones and rumble on SDL3 |
| `seen/audio` (`packages/seen_audio`) | WAV decoding and an exact software mixer feeding an SDL3 device |
| `seen/openal` (`packages/seen_openal`) | OpenAL devices, buffers, sources and the listener |
| `seen/platform-linux` (`packages/seen_platform_linux`) | ALSA PCM, PipeWire, libevdev, libinput and X11 (libxcb); its Wayland module still awaits a direct rewrite |
| `seen/platform-windows` (`packages/seen_platform_windows`) | Win32 windows, input and timers (User32/Kernel32) and XInput 1.4 |
| `seen/steam` (`packages/seen_steam`) | The Steamworks flat C API |

Each package lists its system library under `[native.dependencies]` and
requests the `ffi`, `unsafe` and `native-link` capabilities, which the
consuming project grants in `[package-grants]`.

Still in the standard library, pending their own packages:

| Platform | Modules |
|----------|---------|
| Darwin | `platform/darwin/cocoa`, `platform/darwin/coreaudio`, `platform/darwin/gamecontroller`, `platform/darwin/metal` |
| Linux | `platform/linux/vulkan` (moves to `seen/vk`) |
| Web | `platform/web/webgpu` |

Compilation targets are documented separately in
[Compilation Targets](../targets.md). Linux platform APIs are shared by
`linux-x86_64`, `linux-arm64`, and `linux-riscv64`; RISC-V runtime feature
reporting intentionally exposes scalar SIMD fallback behavior until RVV support
is added.
