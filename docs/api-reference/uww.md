# UWW

Package: `seen/uww` (`packages/seen_uww`; import `seen_uww.fixed` and
`seen_uww.mod`). It requests the `ffi` and `unsafe` capabilities for the UWW
host imports.

UWW modules support deterministic Universal World Wide runtime targets and
fixed-point arithmetic.

| Type | Module | Purpose |
|------|--------|---------|
| `Fixed32` | `seen_uww.fixed` | 32-bit fixed-point number |
| `Fixed64` | `seen_uww.fixed` | 64-bit fixed-point number |
| `Fixed128` | `seen_uww.fixed` | 128-bit fixed-point number |
| `SaturatingFixed64` | `seen_uww.fixed` | Saturating fixed-point arithmetic |
| `WrappingFixed64` | `seen_uww.fixed` | Wrapping fixed-point arithmetic |
| `UWWRandom` | `seen_uww.mod` | Deterministic random source |
| `UWWStorage` | `seen_uww.mod` | Deterministic storage wrapper |
| `UWWContext` | `seen_uww.mod` | UWW runtime context |
