# Memory Model

Seen uses region-based memory management with no garbage collector. Memory is managed through regions, arenas, ownership semantics, and compile-time lifetime tracking.

## Allocation Failure

Seen 0.23.0 development treats allocation failure as part of memory safety. A program can set
or inherit a process allocation budget with `SEEN_MEMORY_LIMIT_BYTES`; runtime
allocation helpers track used bytes, peak bytes, and allocation failures.

Allocation-heavy APIs should prefer fallible forms that return
`Result<T, AllocError>`:

```seen
import core.result.{Result, Ok}
import core.unit.{Unit}
import memory.allocation.{AllocError, ensureAllocationBudget, memoryStats}

fun reserveScratch(bytes: Int) r: Result<Unit, AllocError> {
    ensureAllocationBudget(bytes)?
    return Ok(Unit{})
}
```

Existing infallible APIs remain available for compatibility, but the runtime now
routes core growth paths through budget-aware helpers and reports a Seen
allocation failure diagnostic instead of relying on the host to OOM-kill the
process.

### Memory statistics

```seen
import memory.allocation.{setMemoryLimitBytes, memoryStats}

setMemoryLimitBytes(128 * 1024 * 1024)
let stats = memoryStats()
println("peak bytes: {stats.peakBytes}")
```

`MemoryStats` reports `limitBytes`, `usedBytes`, `peakBytes`,
`remainingBytes`, and `allocationFailures`.

## Stack vs Heap

Primitive types (`Int`, `Float`, `Bool`, `Char`) live on the stack. Classes are heap-allocated and accessed via handles (pointers stored as `i64`). Arrays use heap-allocated backing storage.

```seen
let x = 42          // stack
let name = "hello"  // string data on heap, handle on stack
let arr = [1, 2, 3] // array data on heap, handle on stack
```

## Ownership

### Cross-thread ownership

`Send` permits ownership transfer to another task. `Share` permits concurrent
immutable access. These are compiler-proven structural contracts rather than
unchecked marker implementations:

```seen
@share
class SharedId {
    let value: Int
}

@share
class SharedPair<T: Share> {
    let first: T
    let second: T
}
```

A mutable array is neither made safe by nesting it in an annotated class nor by
passing it through a generic without the matching bound. Mutable shared state
must live behind `Atomic<T>`, `Mutex<T>`, `RwLock<T>`, or another declared
synchronization type. `Arc<T>` requires `T: Share`; `BoundedChannel<T>` requires
`T: Send`. These constraints are enforced across imports and parallel captures.

The synchronization API uses move-only owners and guards. Closing one copied
integer handle cannot transfer authority: native handles are typed,
generation-checked registry identities, while the Seen owner is the only public
resource lifetime. Stale or reused handles fail with `sync.invalid`.

### `own` -- exclusive ownership

```seen
fun processData(own data: Array<Int>) {
    // data is exclusively owned here
    // caller can no longer use it
}
```

### `move` -- transfer ownership

```seen
let a = Array<Int>()
let b = move a  // ownership transferred to b
// a is no longer valid
```

### `borrow` -- temporary read access

```seen
fun printData(borrow data: Array<Int>) {
    // read-only access, caller retains ownership
    for item in data {
        println("{item}")
    }
}
```

### `ref` -- reference (pointer)

```seen
fun increment(ref counter: Int) {
    counter = counter + 1
}
```

### `inout` -- mutable reference

```seen
fun swap(inout a: Int, inout b: Int) {
    let temp = a
    a = b
    b = temp
}
```

## Regions

A region frees a group of allocations together. Everything allocated inside
the block, including the results of calls made there, comes from the region
and is released when the block ends, on every path out of it: falling
through, `return`, `break`, `continue` and `?`.

```seen
var total = 0
region gameFrame {
    let particles = Array<Particle>()
    particles.push(Particle{x: 1, y: 2})
    total = total + particles.length()   // Copy values leave freely
}                                        // all of it is freed here
```

The block may be named (`region gameFrame { }`), take a strategy
(`region bump { }`) or neither (`region { }`).

Inside a region values may alias freely: cyclic and shared mutable graphs
need no frees and no runtime checks, because nothing is released before the
region ends. In exchange a region value may not leave its region:

| Code | Rejected |
|---|---|
| `E_REGION_ESCAPE` | returning or throwing a region value, assigning it to a variable, field or element that outlives the block, pushing it into an outer collection, storing it in a global, passing it to an `own` parameter, capturing it in a closure that leaves the block, handing it to another thread |
| `E_REGION_OUTER_MUTATION` | changing an owned value that lives outside the region (outer `Copy` variables stay writable) |
| `E_REGION_DROP_TYPE` | creating a value whose type declares `drop` or is `@c_resource`: the region frees memory without running code, so the destructor would never run |

Two forms move data across the boundary:

```seen
fun label(i: Int) r: String {
    region {
        let text = "item " + i.toString()
        return promote(text)          // a copy allocated outside the region
    }
    return ""
}

region {
    let line = readLine()
    outside {
        history.push(promote(line))   // outer values are writable here
    }
}
```

`promote(v)` copies a `String`, an array of `Copy` elements, or an object
whose class has a `clone()` method. `outside { }` suspends the region:
allocation inside it goes to the enclosing allocator and outer values may be
changed.

Arrays, strings, class instances and the runtime containers (`Vec`,
`HashMap`/`Map`, `BTreeMap`, `LinkedList`, `SmallVec`, `ByteArray` and the
sets and buffers built on them) are all allocated from the region and freed
with it.

There is no separate `arena { }` block: `region { }` is the arena. The
runtime arena functions below remain available for manual use.

### Runtime Arena API

```seen
let a = seen_arena_new(1048576)     // 1MB arena
let idx = seen_arena_alloc(a, 64)   // allocate 64 bytes
let ptr = seen_arena_get(a, idx)    // convert index to pointer
seen_arena_reset(a)                  // bulk free
seen_arena_free(a)                   // release arena
```

## Stack Regions

LIFO allocation for temporary data:

```seen
let region = seen_stack_region_new(4096)
let ptr = seen_stack_region_alloc(region, 32)
seen_stack_region_pop(region, 32)
seen_stack_region_destroy(region)
```

## Pool Regions

Fixed-size block allocation for uniform objects:

```seen
let pool = seen_pool_region_new(64, 100)  // 64-byte blocks, 100 of them
let block = seen_pool_region_alloc(pool)
seen_pool_region_free(pool, block)
seen_pool_region_destroy(pool)
```

## Memory-Mapped Regions

For file-backed memory:

```seen
let mapped = seen_mapped_new(path, size, flags)
let data = seen_mapped_data(mapped)
seen_mapped_sync(mapped)
seen_mapped_free(mapped)
```

## Defer

Execute cleanup code when leaving a scope, regardless of how the scope exits:

```seen
fun processFile(path: String) r: String {
    let file = File.open(path)
    defer { file.close() }

    return file.readContent()
    // file.close() runs here automatically
}
```

### errdefer

Only runs when scope exits via error:

```seen
fun allocateResources() r: Result<Handle, String> {
    let handle = acquire()
    errdefer { release(handle) }

    configure(handle)?  // if this fails, handle is released
    return Ok(handle)
}
```

## Layout Control

### `@packed`

Remove padding between struct fields:

```seen
@packed
class NetworkHeader {
    var version: Int
    var flags: Int
    var length: Int
}
```

### `@cache_line`

Align to cache line boundary (typically 64 bytes):

```seen
@cache_line
class HotData {
    var counter: Int
}
```

### `@trivially_copyable`

Mark a type as safe to memcpy:

```seen
@trivially_copyable
class Vec2 {
    var x: Float
    var y: Float
}
```

## Safety Annotations

### `@move`

Enforce move semantics on a type:

```seen
@move
class UniqueHandle {
    var fd: Int
}
```

Once moved, the original binding becomes invalid.

### Move-only owned resources

P0-OWN-001 defines `seen-owned-resource-v1`. Classes marked `@move` and
`@c_resource` have exactly one active binding. Passing or assigning one of
these values transfers ownership and compile-time lexical analysis rejects a
later read with `E_OWNERSHIP_USE_AFTER_MOVE`. When transfer occurs on only one
control-flow path, a read after the join is rejected with
`E_OWNERSHIP_POSSIBLY_MOVED`; the compiler never guesses that the resource is
still valid. Runtime source nulling remains a defense-in-depth check.

The standard library exposes `OwnedResourceToken` and
`acquireOwnedResource`. Resource identities are canonical bounded ASCII,
generation and active-resource limits are explicit, cancellation fails before
acquisition, and `release` is idempotent. The token is native Seen and adds no
foreign ABI boundary. Closure capture and cross-task transfer require their
later dedicated ownership analyses and are not implied by this contract.

The host trace verifier, `scripts/check_owned_resources.py`, accepts owner,
resource and nonempty move-target identities of 1–128 ASCII lowercase letters,
digits, `-`, `.`, or `_`. Empty targets are reserved for non-move operations.
Its compiled character scan preserves that grammar and duplicate-JSON-field
rejection; it does not relax the pinned five-warmup, 30-sample, hard-5% benchmark.

## Related

- [Concurrency](concurrency.md) -- thread safety with `@send`/`@sync`
- [API Reference: Sync](api-reference/sync.md) -- Mutex, AtomicInt
