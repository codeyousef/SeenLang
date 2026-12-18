# seen/gamepad

A unified gamepad layer on SDL3's gamepad API. `GamepadManager.poll()`
handles hotplug, refreshes every open pad and keeps the previous button state,
so `pressed`/`released` report edges. Sticks are normalized to [-1, 1] with a
scaled deadzone, triggers to [0, 1]; buttons and axes use SDL's numbering.

```seen
let pads = GamepadManager.new()
pads.init()
pads.poll()
```

Depends on `seen/sdl3`. Requests `ffi` and `unsafe`. Tests use SDL's virtual
joystick under the dummy video driver.
