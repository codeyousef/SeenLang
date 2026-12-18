# seen/uww

Deterministic helpers for UWW (Universal World Wide) runtimes:
`seen_uww.fixed` provides 32-bit, 64-bit (32.32) and 128-bit fixed-point
numbers with saturating and wrapping variants, all exact and
platform-independent, and `seen_uww.mod` binds the UWW host imports (storage,
logging, timestamps, SHA-256, Ed25519 verification, deterministic random).

`seen_uww.fixed` is pure Seen and runs anywhere; `seen_uww.mod` needs a UWW host
that provides the `uww_*` imports. See `examples/uww_game.seen`. The package
requests the `ffi` and `unsafe` capabilities.
