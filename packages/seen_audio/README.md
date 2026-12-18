# seen/audio

A float audio mixer on an SDL3 playback stream, and a WAV decoder (8-bit and
16-bit PCM to float samples). `mixBlock()` mixes without a device, so mixing
runs and is tested offline; `init()` opens the default playback device and
`update()` keeps a short, bounded amount of audio queued on it.

Depends on `seen/sdl3`. Requests `ffi`, `file` (WAV loading) and `unsafe`.
Tests run with `SDL_AUDIODRIVER=dummy`.
