# Foreign Function Interface (FFI)

Seen interoperates with C through `extern` function declarations and the runtime C library.

## Calling C from Seen

### extern fun

Declare C functions with `extern fun`:

```seen
extern fun malloc(size: UInt64) r: *Void
extern fun free(value: *Void)
extern fun strlen(value: *const UInt8) r: UInt64
```

Use pointer types for C pointer parameters. A Seen `String` is the two-field
`SeenString` value described below; it is not implicitly a NUL-terminated
`char *`. Convert or wrap C strings explicitly and verify every declaration
against the C header for the selected target.

Compiler and standard-library internals still contain legacy `__`-prefixed
empty-body declarations. They are a bootstrap compatibility path, not the
public FFI grammar. Application code should use explicit `extern fun`:

```seen
fun __OpenFile(path: String, mode: String) r: Int {}
fun __ReadFile(fd: Int) r: String {}
fun __CloseFile(fd: Int) r: Int {}
```

### Using C functions

The compiler cannot check what C code does, so calling a foreign function
needs `unsafe` (`E_UNSAFE_REQUIRED` otherwise):

```seen
extern fun strlen(value: *const UInt8) r: UInt64

fun cLength(text: *const UInt8) r: UInt64 {
    unsafe {
        return strlen(text)
    }
}
```

Write `unsafe` once, at the binding. A foreign function without pointers that
cannot misbehave for any argument can be declared `@safe` and is then called
like any Seen function:

```seen
@safe
extern fun seen_memory_used_bytes() r: Int

fun main() {
    println("Seen-managed bytes: {seen_memory_used_bytes()}")
}
```

`@safe` on a declaration that takes or returns a raw pointer is
`E_UNSAFE_SAFE_DECLARATION`; wrap such a function in a Seen function that
checks its arguments and calls it inside `unsafe`. Do not mark a function
`@safe` if a wrong argument can break memory. See
[Unsafe enforcement](migration/unsafe-enforcement.md).

### Linking C libraries

Pass linker flags via the compiler:

```bash
seen compile app.seen app    # automatically links -lm -lpthread
```

Native Linux links the math and pthread runtime dependencies by default. Other
targets use their target-specific runtime libraries; do not add POSIX link
assumptions to Windows, Android, or Apple builds.

Additional libraries (e.g., `-lvulkan`) are added when GPU features are used.

### Project-local system libraries

For native shims that live inside your project, declare the library in `Seen.toml` and add a local search path:

```toml
[native.dependencies]
seen_platform = { path = "native/lib" }
```

`path` is resolved relative to the nearest `Seen.toml`. Seen adds `-L<resolved-path>` during linking. On native Linux/macOS builds it also records that directory as a runtime search path, so `seen compile` outputs run without extra `LIBRARY_PATH` or `LD_LIBRARY_PATH` wrappers.

Legacy `{ system = true }` entries under `[dependencies]` remain accepted, but
new manifests should use `[native.dependencies]`.

## Importing C declarations

Generate Seen bindings from a C header file:

```bash
seen import-c <header.h>
```

This parses the C header and outputs `extern fun` declarations.

Imported function parameters and returns use the same scalar/pointer mapping
as imported record fields and callback aliases: C `int` uses `Int32`, not the
64-bit Seen `Int`; `float` uses `Float32`, and C string pointers remain pointer
types rather than `SeenString` values. Callback typedefs retain their complete
`fn(Parameters) -> Return` signature through frontend checking; `Ptr` denotes
an opaque pointer, not a parameterized owning pointer. Malformed callback
types and unknown component types fail before LLVM emission.

Extern scalar declarations and calls retain the target's integer-extension
attributes together. In particular, signed/unsigned 8- and 16-bit C arguments
and results use `signext`/`zeroext` on Linux x86-64 and Apple ARM64. Windows x64
and Linux ARM64 do not use those attributes; RV64 additionally sign-extends
32-bit integer arguments and results, including unsigned ones. These rules
do not change ordinary Seen-to-Seen calls. Imported aliases retain their
underlying signedness; pointer types do not acquire integer attributes.

The current declaration ABI represents raw `*T` addresses as one `i64` word
on these 64-bit targets; opaque `Ptr` and function-pointer values use LLVM
`ptr`. Neither representation is the two-word `SeenString` aggregate. Inspect
both declared and call-site layouts when adapting a C header.

Bindings still require ABI review for the selected target, especially C
`long`, `long double`, plain `char`, and platform-dependent typedefs. A native
Linux callback test does not certify every C type or another target's ABI.

## Exposing Seen to C

Seen declarations exposed to C need an ABI reviewed against emitted LLVM IR.
`pub` controls Seen visibility; it is not by itself a native export. Use
`@export` to preserve an unmangled symbol, `@repr(C)` for supported
layout-sensitive data, and inspect the object signature before publishing a
header.

```seen
@export
fun add(a: Int, b: Int) r: Int {
    return a + b
}
```

An `@export` function is also a C callback: pass its name where the C
function takes a function pointer, or write `add as *Void` for its address.
C calls it with C types, so declare `Int32` for `int`, `*Void` for a pointer.

From C:

```c
#include <stdint.h>
extern int64_t add(int64_t a, int64_t b);

int main() {
    int64_t result = add(3, 4);
    printf("%lld\n", result);
}
```

## C-Compatible Layout

Use `@repr(C)` for C-compatible struct layout:

```seen
@repr(C)
class NetworkPacket {
    var version: Int
    var flags: Int
    var payload_size: Int
}
```

## Type Mapping

| Seen Type | C Type | LLVM IR |
|-----------|--------|---------|
| `Int` | `int64_t` | `i64` |
| `Float` | `double` | `double` |
| `Bool` | `bool` / `int64_t` | `i1` / `i64` |
| `String` | `SeenString` (struct) | `{i64, ptr}` |
| `Array<T>` | `SeenArray*` | `ptr` |

### SeenString layout

```c
typedef struct {
    int64_t len;
    char* data;
} SeenString;
```

On 64-bit little-endian targets a text of 1 to 14 bytes may be held in these
two words themselves, with the top bit of the second one set. The same text can
come in either form.

- The `String` arguments of an `extern` function always arrive as length and
  address, so C code reads `len` and `data` as before. The address is valid
  for the duration of the call; copy the bytes to keep them.
- Every other `String` that C code receives (an element of an array, a field of
  a struct, the result of an exported Seen function, an argument of a callback)
  is read with `seen_str_len(s)` and `seen_str_ptr(&s)` from `seen_runtime.h`.
  For a short text the address points into the variable `s` itself and is
  valid only as long as `s` is.
- C code makes a `String` with `seen_str_make(bytes, length)`, which keeps the
  address.

### SeenArray layout

```c
typedef struct {
    int64_t len;
    int64_t cap;
    int64_t element_size;
    void* data;
} SeenArray;
```

## Runtime C Library

The Seen runtime (`seen_runtime/seen_runtime.c`) provides ~170 C functions that are linked with every Seen program. These handle:

- Memory allocation
- String operations (`seen_str_concat_ss`, `seen_str_eq_ss`, etc.)
- Array operations (`seen_arr_push_*`, `seen_arr_get_*`, etc.)
- File I/O (`__OpenFile`, `__ReadFile`, etc.)
- Process management (`__seen_fork`, `__seen_waitpid`, etc.)
- Narrow synchronization OS adapters (`seen_sync_atomic_*`,
  `seen_sync_mutex_*`, `seen_sync_condition_*`, and `seen_sync_rwlock_*`)
- SIMD operations (`seen_simd_f4_*`, `seen_simd_f8_*`, etc.)
- Arena/pool/region allocators

## C Interop Utilities

The standard library currently provides bootstrap compatibility wrappers in
`seen_std/src/ffi/`:

```seen
import ffi.cinterop.{CString, toCString, fromCString}

let wrapped = toCString("hello")
let text = fromCString(wrapped)
```

`CString` currently stores a Seen `String`; `toCString` does not allocate a
NUL-terminated `char *`. At a real C boundary, use the reviewed runtime
conversion helpers (`seen_str_to_cstr` returns an allocated copy) or a native
shim with an explicit ownership contract.

Release every non-null pointer returned by `seen_str_to_cstr` exactly once with
`seen_cstr_free`. `seen_cstr_to_str` creates a borrowed view and does not take
ownership of its input.

Type mapping helpers:

```seen
let seen_type = cTypeToSeen("int64_t")     // "Int"
let c_type = seenTypeToC("Int")            // "int64_t"
let size = getCTypeSize("int64_t")          // 8
let align = getCTypeAlignment("int64_t")    // 8
```

## Related

- [CLI Reference](cli-reference.md) -- build flags and linking
- [API Reference: Core](api-reference/core.md) -- built-in types
- [Compiler Architecture](compiler-architecture.md) -- how extern is compiled
