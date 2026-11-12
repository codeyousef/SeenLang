# Migrating to enforced `unsafe` (Seen 0.23.0)

Seen 0.23.0 enforces `unsafe`. Raw pointer and foreign operations outside an
unsafe context are compile errors with the stable code `E_UNSAFE_REQUIRED`.
Earlier compilers parsed `unsafe { }` but only wrote a comment into the
generated LLVM IR and kept compiling.

```text
error[E_UNSAFE_REQUIRED]: call to extern function 'getpid' is only allowed in an unsafe context; wrap it in an `unsafe` block, or declare the enclosing function `unsafe fun` (see docs/migration/unsafe-enforcement.md)
  --> src/main.seen:5:5
```

The check runs before any code is generated, so `seen check`, `seen compile`,
`seen run` and `seen test` all report it. There is no opt-out: no flag,
manifest key, pragma or module marker switches it off, and it applies to
applications, packages and the standard library alike.

## Write `unsafe` once, at the binding

Ordinary code should almost never contain `unsafe`. The unsafety lives where
Seen meets foreign code or raw memory, and that place is small and audited:

1. **Declare pointer-free foreign functions `@safe`.** The attribute is your
   one audited statement that the function is sound for every argument
   value. Calls to it are then ordinary calls, and its name is an ordinary
   function value.

   ```seen
   @safe
   extern "C" fun getpid() r: Int32

   fun main() r: Int {
       println(getpid().toString())   // no unsafe needed
       return 0
   }
   ```

2. **Wrap everything else in a safe Seen function.** A foreign function that
   takes or returns a raw pointer cannot be `@safe`
   (`E_UNSAFE_SAFE_DECLARATION`). Keep it a plain `extern`, call it inside an
   `unsafe` block in a wrapper that establishes what it needs (a valid,
   live, large-enough buffer), and give the rest of your program the wrapper:

   ```seen
   extern "C" fun memset(target: *Void, value: Int32, count: UInt64) r: *Void

   fun clearBuffer(buffer: ByteBuffer) r: Void {
       unsafe {
           memset(buffer.data as *Void, 0 as Int32, buffer.length)
       }
   }
   ```

3. **Do the same for raw memory.** Put `ptr_deref*`, `ptr_store*`, pointer
   indexing and `transmute` behind small safe functions in the module that
   owns the memory, not at every use.

Runtime counters (`memoryUsedBytes()`, `memoryPeakBytes()`,
`memoryPoolReservedBytes()`, `memoryLimitBytes()`, `liveAtomicCount()`,
`liveMutexCount()`, `liveConditionCount()`, `liveExecutorThreadCount()`,
`liveReadinessHandleCount()`, `monotonicNanos()`) are already declared this
way in `memory.introspection`; import them instead of declaring the runtime
symbols yourself.

Do not mark a foreign function `@safe` if a wrong argument can break memory:
functions that free or destroy a resource (a second call is a double free),
take an address as an `Int`, or write through an argument. Give those a
safe owner instead, such as a class whose `release()` frees exactly once.

## What needs `unsafe`

| Operation | Example |
|-----------|---------|
| Raw pointer dereference | `*p` |
| Address-of, which creates a raw pointer | `&x` |
| Indexing or arithmetic on any raw pointer value | `p[i]`, `p + 1`, `this.data[i]`, `buffer()[0]` where the value has type `*T` or `ptr` |
| Pointer intrinsics | `ptr_deref*`, `ptr_store*`, `ptr_add`, `ptr_alloc_i32/i16/i8` |
| Reinterpreting bits | `transmute<T>(value)` |
| Raw memory intrinsics | `stackAlloc`, `constructAt`, `cstr_to_str`, `seen_pool_free`, `simd_unsafe_*` |
| Calling a foreign function that is not `@safe` | any `extern fun`, `extern "C" fun` or `@extern` declaration, including imported ones and `@cImport` bindings |
| Calling an `unsafe fun` | `readRaw(p)` where `unsafe fun readRaw(...)` |
| Taking a function value of either | `let f = getpid` for a plain `extern`; Seen function types carry no unsafe bit, so the value could otherwise be called from safe code |
| Reading a mutable global of an unsynchronised type | `return counter` where `var counter: Int` |
| Assigning a mutable global | `counter = 5` |

Global initializers are checked like any other code. They run once before
`main`, so reading another mutable global inside one is allowed.

A mutable global of a synchronised type (`AtomicInt`, `AtomicBool`,
`Atomic`, `Mutex`, `RwLock`, `Arc`, `BoundedChannel`, `AsyncQueue` and the
other standard-library types whose sharing comes from internal
synchronisation) can be read and used without `unsafe`; assigning the global
itself still needs it. Prefer an immutable `let` global holding such a type.

These stay safe, because they only inspect or produce a value: `ptr_is_null`,
`sizeof`, `alignof`, `offsetof`, `str_to_cstr`, casts between integers and
pointer types, declaring an `extern` function, holding or passing a pointer
value, and calls to the compiler's runtime intrinsics whose names start with
`__` (their signatures come from the compiler, not from your declaration).

The line follows Rust 2024 (`unsafe extern` blocks with `safe fn` items).
Two deliberate differences:

- `&x` needs `unsafe` today, because it produces an untracked raw address.
  When reference checking lands, `&x` producing a checked reference becomes
  safe, as in Rust.
- The body of an `unsafe fun` is an unsafe context, so one keyword migrates
  a whole low-level function.

## Unsafe contexts

```seen
extern "C" fun write(fd: Int32, data: *Void, count: UInt64) r: Int64

// 1. A block inside a safe function. Keep it as small as the invariant you
//    are vouching for.
fun writeAll(fd: Int32, text: String) r: Int {
    var written: Int64 = 0
    unsafe {
        written = write(fd, text.data() as *Void, text.length() as UInt64)
    }
    return written as Int
}

// 2. An unsafe function: the whole body is unsafe, and so is every call.
unsafe fun readSlot(address: Int) r: Int {
    return ptr_deref_i32(address)
}

class Cell {
    var address: Int

    @unsafe                     // methods use the attribute spelling
    fun load() r: Int { return ptr_deref_i32(this.address) }
}
```

`unsafe { }` is a statement, not an expression. To keep a result, declare the
binding first and assign inside the block. When a whole function is
low-level code behind a safe signature, make its body one `unsafe` block; the
compiler treats that exactly like the unwrapped statements, so it costs
nothing at run time.

## Migrating existing code

`seen check <entry.seen>` reports each site as `error[E_UNSAFE_REQUIRED]`
with file, line and column. Work from the bindings outwards:

1. In each module that declares foreign functions, mark the pointer-free
   ones that cannot misbehave for any argument `@safe`. This usually removes
   most errors in the rest of the program at once.
2. For the remaining foreign functions and raw-memory operations, add safe
   wrappers in the binding module and call those from ordinary code.
3. Declare low-level helpers whose callers must uphold a contract
   `unsafe fun`, and wrap their (few) call sites.
4. Replace mutable globals with `let` globals of a synchronised type, or
   wrap their accesses in `unsafe` when you guarantee single-threaded use.

## Not enforced yet

- Raw addresses carried as `Int` into foreign or standard-library functions
  that dereference them. A `@safe` declaration whose `Int` parameter is
  really an address is a false promise the compiler cannot detect; review
  `@safe` declarations like `unsafe` blocks.
- Indirect calls through a function value obtained inside an `unsafe` block
  and passed on: the value itself carries no unsafe bit.
- There is no `unsafe` expression form, `unsafe trait` or `unsafe impl`
  (the design does not call for them).
