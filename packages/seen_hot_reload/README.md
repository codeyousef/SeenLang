# seen/hot-reload

Load, reload and unload shared modules at run time and call into them
(`HotModule`), watch files for changes (`HotReloadWatcher`), and carry state
across reloads (`HotState`, `StateSnapshot`).

The compiler links the hot-reload runtime when a program declares the
`__seen_hotreload_*` entry points. Requests `file`, `dynamic-load` and `ffi`.
