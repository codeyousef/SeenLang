# seen/window

Windows and input events on SDL3: `Window`, `WindowConfig`, `Event` with
key, mouse, wheel, resize and gamepad payloads, and the `EVENT_*` codes and
key codes.

```seen
let window = Window.open(WindowConfig.new("game", 1280, 720))
while window.shouldClose() == 0 {
    var event = window.pollEvent()
    while event.eventType != EVENT_NONE { event = window.pollEvent() }
}
window.destroy()
```

Depends on `seen/sdl3`. Requests `ffi` and `unsafe`. Tests run under SDL's
dummy video driver and never open a window on the desktop.
