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

`scripts/check_safe_foreign_declarations.py` compares every `@safe`
declaration with its C definition or prototype (the Seen runtime, other C in
the repository, or the installed system headers, with handle typedefs
resolved) and fails when a pointer, or an integer the C side uses as an
address or handle, hides behind a Seen integer. `--demote` removes `@safe`
from every declaration it cannot verify on the current host; re-add one only
where its header is available to verify it (Cocoa and Metal on macOS).

Do not mark a foreign function `@safe` if a wrong argument can break memory:
functions that free or destroy a resource (a second call is a double free),
take an address as an `Int`, or write through an argument. Give those a
safe owner instead, such as a class whose `release()` frees exactly once.

The owner pattern for a foreign resource:

```seen
extern "C" fun vkDestroyPipeline(device: Int, pipeline: Int, allocator: Int) r: Void

class Pipeline {
    var device: Int
    var handle: Int
    var live: Bool

    // The only place the destroy function is called, and only once.
    fun release() r: Void {
        if not this.live { return }
        this.live = false
        unsafe { vkDestroyPipeline(this.device, this.handle, 0) }
    }
}
```

Keep the raw handle private to the binding module, give the class a
`release()` (or, once drop elaboration lands, a drop) that destroys exactly
once, and let game code hold the class instead of the handle.

## What needs `unsafe`

| Operation | Example |
|-----------|---------|
| Raw pointer dereference | `*p` |
| Address-of, which creates a raw pointer | `&x` |
| Reading a class handle's address as an integer | `node as Int`, `this as UInt64` |
| Casting an object to a raw pointer (its untracked address) | `node as *Int` |
| Using a raw pointer as a class handle | `p as Node` |
| Indexing or arithmetic on any raw pointer value | `p[i]`, `p + 1`, `this.data[i]`, `buffer()[0]` where the value has type `*T` or `ptr` |
| Pointer intrinsics | `ptr_deref*`, `ptr_store*`, `ptr_add`, `ptr_alloc_i32/i16/i8` |
| Reinterpreting bits | `transmute<T>(value)` |
| Raw memory intrinsics | `stackAlloc`, `constructAt`, `cstr_to_str`, `seen_pool_free`, `simd_unsafe_*` |
| Calling a foreign function that is not `@safe` | any `extern fun`, `extern "C" fun` or `@extern` declaration, including imported ones and `@cImport` bindings |
| Calling an `unsafe fun` | `readRaw(p)` where `unsafe fun readRaw(...)` |
| Taking a function value of either | `let f = getpid` for a plain `extern`; Seen function types carry no unsafe bit, so the value could otherwise be called from safe code |
| Using a shared mutable global whose resolved type is not a synchronised standard-library type | a `var` of a user class named `Mutex` |
| Assigning a shared (synchronised-type) mutable global | `counter = AtomicInt.create(...)` |

Global initializers are checked like any other code.

### Mutable globals are thread-local

A `var` global of an ordinary type (numbers, strings, arrays, your classes)
has one copy per thread. Reading and assigning it needs no `unsafe`, and no
data race is possible: the main thread's copy starts from the initializer at
program start, and every thread the runtime starts (workers, `parallel_for`,
executors) runs the initializer for its own copy before your code. Changes a
worker makes are invisible to other threads.

```seen
var requests: Int = 0              // per thread
var scratch: Array<Int> = Array<Int>()

fun handle() r: Void {
    requests = requests + 1        // no unsafe: this thread's copy
    scratch.push(requests)
}
```

A `var` global of a synchronised standard-library type (`AtomicInt`,
`AtomicBool`, `Atomic`, `Mutex`, `RwLock`, `Arc`, `BoundedChannel`,
`AsyncQueue`, `AsyncWaitGroup`, `AsyncBarrier`, `AsyncIntReduction`) is shared
by the whole process; use it for state threads must see together. Using it
needs no `unsafe`, but replacing it (`counter = ...`) does, because other
threads may hold the old value. Prefer a `let` global for shared state.

Rust makes every access to a `static mut` unsafe; Seen gives each thread its
own copy instead, so ordinary code never writes `unsafe` for a global.

The one place a per-thread copy would silently lose work is a task: a write a
`parallel_for` worker makes is gone when the worker finishes. A
`parallel_for` body that calls a function writing a mutable global of an
ordinary type, directly or through further calls in any module, is
`E_TASK_GLOBAL_WRITE`. Put the write in `unsafe { }` when per-thread state is
what you want:

```seen
fun remember(value: Int) r: Int {
    unsafe {                       // this worker's own scratch value
        scratch = scratch + value
        return scratch
    }
}
```

These stay safe, because they only inspect or produce a value: `ptr_is_null`,
`sizeof`, `alignof`, `offsetof`, `str_to_cstr`, `null as *T`, casts between
integers and pointer types and between pointer types, declaring an `extern` function, holding or passing a pointer
value, and calls to the compiler's runtime intrinsics whose names start with
`__` (their signatures come from the compiler, not from your declaration).

The line follows Rust 2024 (`unsafe extern` blocks with `safe fn` items).
Two deliberate differences:

- `&x` needs `unsafe` today, because it produces an untracked raw address.
  When reference checking lands, `&x` producing a checked reference becomes
  safe, as in Rust.
- The body of an `unsafe fun` is an unsafe context, so one keyword migrates
  a whole low-level function.

### Reading a handle's address

`node as Int` (or any integer type) inside `unsafe` reads the address of the
object `node` refers to. It does not move, consume or borrow `node`: the
handle stays usable and is dropped or passed on exactly as if the cast were
not there, so the integer is only valid while `node` is alive. To give an
owner to native code, pass it to a parameter declared `own`, as
`seen_executor_sync_adopt(own state: ...)` does; a cast never hands
ownership over. A cast to a raw pointer (`node as *Void`) reads the address
the same way.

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

### Classes whose fields carry a safety invariant

Seen has no member visibility: every field is reachable wherever the class
is (`pub` on a member is accepted and has no effect). When a class's methods
rely on its fields for memory safety (an owner that frees the addresses it
recorded, a buffer whose length bounds raw reads), declare the class
`@unsafe`. Its own methods, static ones included, use the fields freely.
Everywhere else, reading or writing one of its fields, or building it with a
struct literal, is an unsafe operation (`E_UNSAFE_REQUIRED`); calling its
methods is not, unless the method itself is `@unsafe`.

```seen
@unsafe
class Ledger {
    var count: Int
    var slots: Array<Int>

    static fun create() r: Ledger { return Ledger{count: 0, slots: Array<Int>()} }
    fun record(value: Int) r: Void { this.slots.push(value); this.count = this.count + 1 }
}

fun forge(ledger: Ledger) r: Void {
    ledger.count = 7            // error[E_UNSAFE_REQUIRED]
    unsafe { ledger.count = 7 } // allowed: the caller vouches for it
}
```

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

- Raw addresses carried as `Int` into foreign functions whose C source is not
  in this repository: the contract script can only compare declarations
  bound to the Seen runtime; review other `@safe` declarations like `unsafe`
  blocks.
- A method call on a class-typed thread-local global borrows it; the borrow
  checker must treat any call that may touch the same global as a conflict.
- Indirect calls through a function value obtained inside an `unsafe` block
  and passed on: the value itself carries no unsafe bit.
- There is no `unsafe` expression form, `unsafe trait` or `unsafe impl`
  (the design does not call for them).
