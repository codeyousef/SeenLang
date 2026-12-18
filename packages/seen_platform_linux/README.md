# seen/platform-linux

Direct Linux platform bindings: ALSA PCM playback (`libasound`), PipeWire
streams (`libpipewire-0.3`), evdev and libinput input devices, and X11 over
XCB. Each module calls its system library itself; there is no C shim.

Requests `ffi`, `unsafe` and `native-link`. Tests use the ALSA null PCM, a
PipeWire thread loop, in-memory evdev devices and a private Xvfb server, so
nothing appears on the desktop. The Wayland module is not yet functional: it
needs C callbacks into Seen for protocol listeners.
