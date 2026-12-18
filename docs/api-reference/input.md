# Input

Gamepad input is not part of `seen_std`. The `seen/gamepad` package
(`packages/seen_gamepad`, module `seen_gamepad.gamepad`) provides
`GamepadManager` and `GamepadState` on SDL3's gamepad API through `seen/sdl3`:
hotplug, button edges (`pressed`/`released`), sticks normalized to [-1, 1] with
a scaled deadzone, triggers to [0, 1], and rumble.

Keyboard and mouse events come from `seen/window` (`packages/seen_window`).
