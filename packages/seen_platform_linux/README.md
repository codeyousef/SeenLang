# seen/platform-linux

Direct Linux platform bindings: ALSA PCM playback (`libasound`), PipeWire
streams (`libpipewire-0.3`), evdev and libinput input devices, X11 over XCB,
and Wayland windows over `libwayland-client` and xdg-shell. Each module calls its system library itself; there is no C shim.

Requests `ffi`, `unsafe` and `native-link`. Tests use the ALSA null PCM, a
PipeWire thread loop, in-memory evdev devices, a private Xvfb server and a private
compositor without a screen, so nothing appears on the desktop.
