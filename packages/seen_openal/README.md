# seen/openal

OpenAL 1.1 for Seen, bound directly to the OpenAL C API of the system
`libopenal` (OpenAL Soft; no C shim). `OpenALDevice` owns a device and its
current context; buffers and sources are OpenAL names.

```seen
import seen_openal.openal.{OpenALDevice, AL_FORMAT_MONO16}

let audio = OpenALDevice.open("")
let buffer = audio.createBuffer()
audio.bufferPcm16(buffer, AL_FORMAT_MONO16, samples, 44100)
let source = audio.createSource()
audio.setSourceBuffer(source, buffer)
audio.play(source)
audio.shutdown()
```

Requires `libopenal` (Arch: `openal`, Debian/Ubuntu: `libopenal-dev`). For a
headless run, OpenAL Soft's null output is selected with `ALSOFT_DRIVERS=null`.
The package requests the `ffi`, `unsafe` and `native-link` capabilities.
