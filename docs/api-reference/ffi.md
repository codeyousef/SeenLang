# FFI

Modules: `ffi/c_types`, `ffi/cinterop`

The FFI stdlib modules provide C type mapping helpers and string conversion
utilities used with `extern fun` and `seen import-c`.

| Type or Function | Module | Purpose |
|------------------|--------|---------|
| `cTypeToSeen(cType)` / `seenTypeToC(seenType)` | `ffi/c_types` | Map a C type spelling to a Seen type and back |
| `getCTypeSize(cType)` / `getCTypeAlignment(cType)` | `ffi/c_types` | C type size and alignment in bytes |
| `isNondeterministicCType(cType)` | `ffi/c_types` | True for C types whose values are host-dependent |
| `CFunctionSignature` | `ffi/c_types` | Parsed C function signature; `toSeenExtern()` renders an `extern fun` |
| `CString`, `toCString`, `fromCString` | `ffi/cinterop` | bootstrap wrapper around a Seen `String`; not a raw NUL-terminated `char *` |

For an actual native string boundary, use a reviewed shim or the runtime
`seen_str_to_cstr`/`seen_cstr_to_str` helpers and document who owns any allocated
copy. Release a pointer returned by `seen_str_to_cstr` exactly once with
`seen_cstr_free`; `seen_cstr_to_str` returns a borrowed view. A Seen `String` is
the `{ length, data }` `SeenString` representation.

Related guide: [Foreign Function Interface](../ffi.md).
