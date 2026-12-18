# Audio

Audio is not part of `seen_std`. Two packages provide it, each bound directly
to a real C library:

| Package | Module | Types | Library |
|---------|--------|-------|---------|
| `seen/audio` (`packages/seen_audio`) | `seen_audio.wav`, `seen_audio.mixer` | `WavData`, `AudioMixer`, `SoundHandle` | SDL3 audio streams via `seen/sdl3` |
| `seen/openal` (`packages/seen_openal`) | `seen_openal.openal` | `OpenALDevice` | OpenAL 1.1 (`libopenal`) |

Raw OS audio bindings remain under `platform/linux/*` and `platform/darwin/*`.
