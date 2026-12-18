# seen/sdl3

Direct bindings to SDL3 (`libSDL3`): initialization, windows, the event
queue, keyboard and mouse state, audio streams, gamepads and virtual
joysticks, Vulkan and Metal surfaces, with small helpers that turn C out
parameters into Seen values.

Requests `ffi`, `unsafe` and `native-link` (links `-lSDL3`). Tests run under
`SDL_VIDEODRIVER=dummy` and `SDL_AUDIODRIVER=dummy`.
