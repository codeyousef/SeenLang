# Memory Model

Seen has no garbage collector and no lifetime annotations. Every value has one
owner, and the compiler frees it when the owner goes away. A compile-time
**reference check** makes sure no reference outlives what it points at and no
value is changed while something else reads it. For data that really is a
graph, Seen has checked links (`Link<T>`) and regions.

There is one set of rules for all code: your program, the standard library
and the compiler itself. There are no safety levels, modes or flags. Code that
must break a rule says so with `unsafe`.

The design is in [docs/design/memory-safety-model.md](design/memory-safety-model.md)
and [docs/design/safety-ergonomics.md](design/safety-ergonomics.md). This page
describes what the 0.23.0 development compiler implements. Parts that are
designed but not finished are marked **Planned** or **In progress**.

## The four ways to hold a value

| How you hold it | Written as | Who frees it | Aliases | Checked |
|---|---|---|---|---|
| Owned | `let`/`var`, a field or an element of type `T` | the owner, automatically | none: it moves | compile time |
| Borrowed | a parameter (the default), `let x = place`, `ref x = place` | nobody: the owner outlives it | shared XOR exclusive, cannot be kept | compile time |
| Linked | `Link<T>` | its owner | any number, copyable, storable | one generation compare per use |
| Region-bound | anything created inside `region { }` | the region, all at once | unrestricted | compile time (escape only) |

`Copy` values are not owned: they are copied. `Copy` types are the
primitives (`Int`, `Float`, `Bool`, `Char` and the fixed-width integers),
payload-free enums, SIMD vectors, raw pointers, `Link<T>`, and structs whose
fields are all `Copy`. Class instances, arrays, maps and other containers are
owned.

`String` is a value type. Using a string again after passing or storing it
copies it implicitly. The copy is cheap: strings are immutable and copies
share one buffer. `.clone()` on a string is allowed and does the same thing.
Mutable text lives in `StringBuilder`; `sb.view()` returns its current text as
a `String`.

## Ownership and moves

Every owned value has exactly one owner. Assigning it, storing it in a field,
element or collection, returning it, or passing it to an `own` parameter moves
it. The old name cannot be used afterwards:

```seen
class Item {
    var price: Int
}

fun main() r: Int {
    let a = Item{price: 3}
    let b = a                 // a moves to b
    println("{a.price}")      // error[E_OWNERSHIP_USE_AFTER_MOVE]
    return b.price
}
```

If only some paths moved the value, a later use is
`E_OWNERSHIP_POSSIBLY_MOVED`. Loops, `break`, `continue`, `return`, `?` and
`when` arms are all followed. Assigning a new value to a moved name makes it
usable again.

A value can leave a field or element only through an operation that leaves
the container valid:

| Operation | Effect |
|---|---|
| `take(slot)` | moves the value out of a nullable field and leaves `null` |
| `replace(slot, newValue)` | moves the old value out and stores the new one |
| `swap(a, b)` | exchanges two places |
| `arr.pop()`, `arr.remove(i)` | move an element out of an array |

`var x = obj.field` on an owned type is `E_OWNERSHIP_MOVE_FROM_PLACE`. Use
`let x = obj.field` to borrow it, `ref x = obj.field` to change it in place,
`.clone()` for a copy, or one of the operations above.

When the compiler cannot work out the type of a binding, it reports
`E_OWNERSHIP_TYPE_UNRESOLVED` and asks for a type annotation. It never guesses.

## Automatic drop

An owner is dropped when its scope ends, when it is overwritten, and when the
value that contains it is dropped. Every way out of a scope runs the drops:
falling through, `break`, `continue`, `return`, `?` and `throw`. `defer` and
`errdefer` blocks run first. Locals drop in reverse order of declaration.

A class can declare a destructor. It runs first; then the owned fields are
dropped in declaration order:

```seen
class Connection {
    var id: Int
    var buffer: Array<Int>

    fun drop() r: Void {
        println("closing {this.id}")
    }                                  // buffer is dropped after this
}
```

`.free()` on an owner is an early drop. It moves the owner, so nothing is
dropped twice. `.free()` on something that is not an owner (a borrowed
parameter, a field path, a link) is `E_DROP_NOT_OWNER`.

Drops are not run when the program stops on a panic (index out of bounds,
stale link, allocation failure).

**In progress:** automatic drop is implemented, but until the standard
library migration is finished it is switched on only for programs whose
modules have all been migrated. Other programs still compile and run with the
old behaviour: values without an explicit `.free()` leak instead of being
freed. This is safe, and it goes away before 0.23.0 ships.

## Parameters, receivers and results

A parameter can be passed three ways:

| Convention | Meaning |
|---|---|
| `borrow` | shared, read-only access for the call |
| `ref` | exclusive access for the call; the callee may change it |
| `own` (or `move`) | the callee takes ownership |

You normally write none of them. The compiler infers each one from the
function body and from what the function's callees need:

```seen
class Cart {
    var items: Array<Item>
    var total: Int

    fun add(item: Item) {            // inferred: ref this, own item
        this.total = this.total + item.price
        this.items.push(item)
    }

    fun count() r: Int {             // inferred: borrow this
        return this.items.length()
    }
}
```

The same works for the receiver (`this`) and for results: a function that
returns a place inside its receiver, such as `return this.items[0]`, returns a
borrow of it, not a new value.

An explicit word always wins and is checked. Write one when you want to fix a
public API, or on a callback type whose function changes an argument it
receives, such as `(ref Stats, Int) -> Int`. A written function type without
a word means `borrow`.

```seen
fun bump(ref this) r: Int           // receiver
fun finish(own this) r: Int
fun first(borrow this) r: borrow Cell   // result borrows from this
fun slot(ref this, index: Int) r: ref Cell
```

Two exceptions keep inference from changing what a program computes:

- A `Copy` parameter (an `Int`, for example) is never inferred `ref`. To write
  back into the caller's variable, write `ref`.
- A value type such as `String` is never inferred `own`. Storing it stores a
  copy.

To see what the compiler inferred, and which line forced each choice:

```bash
seen check --explain-conventions shop.seen
seen check --write-conventions shop.seen   # insert the inferred words into the source
```

The output names each inferred word and its reason:

```text
shop.seen:9 fun Cart.add(item: Item)         receiver ref    (writes this.total, line 10)
                                             item     own    (this.items.push(item), line 11)
shop.seen:14 fun Cart.count()                receiver borrow
```

A build that infers a stronger convention for a public function than the last
build prints `W_CONVENTION_CHANGED`.

## The reference check

A borrow is second-class: it can be passed down and bound to a local, but it
cannot be stored in a field, element, global or collection, captured by a
closure that outlives the call, or returned unless it points into the
receiver or a parameter. So a borrow never outlives the owner it came from,
and there is nothing to annotate. Storing one is `E_BORROW_ESCAPES`;
returning a borrow of a local is `E_BORROW_RETURN_ROOT`.

While a borrow is live (until its last use), the rules are shared XOR
exclusive:

- You cannot change, move, free or exclusively borrow a value while another
  borrow of it, or of a part of it, is live (`E_BORROW_CONFLICT`).
- You cannot read a value while an exclusive borrow of it is live
  (`E_BORROW_CONFLICT`).
- Two `ref` arguments of one call may not overlap
  (`E_BORROW_EXCLUSIVE_OVERLAP`).
- Writing through a `borrow` is `E_BORROW_IMMUTABLE`.

```seen
let first = items[0]       // borrow
items.push(Item{price: 1}) // error[E_BORROW_CONFLICT]: items may move while first reads it
println("{first.price}")
```

A `let` or `for` binding becomes exclusive by itself when the code writes
through it, so `for e in entities { e.hp = e.hp - 1 }` needs no extra word.
`ref x = place` and `for ref x in items` are also accepted.

**Iteration.** `for x in items` borrows `items` for the whole loop. Adding or
removing elements inside the loop is `E_BORROW_CONFLICT`. Index loops
(`while i < items.length()`) hold no borrow between statements and stay legal;
every access is bounds-checked.

**Two elements of one array.** `items[i]` and `items[j]` are different places
when the indices are different constants or `i` and `i + 1`. Otherwise two
exclusive element borrows compile to one runtime check, and the program stops
with `borrow.overlap` if `i == j`:

```seen
fun transfer(from: Account, to: Account, amount: Int) {   // both inferred ref
    from.balance = from.balance - amount
    to.balance = to.balance + amount
}

transfer(accounts[a], accounts[b], 10)    // one a != b check
```

**Methods that touch different fields.** The compiler records which fields of
`this` a method reads and writes. A loop over `this.items` may call a method
that only changes `this.total`.

`v.push(v.length())` is accepted: arguments are evaluated before the
receiver's exclusive borrow starts.

## Links: checked references

A `Link<T>` refers to an object without owning it. It is a 64-bit `Copy`
value, so it can be copied, stored in fields and collections, and form cycles.
Every use checks that the object is still alive:

```seen
import collections.pool.{Pool}

@linkable
class Entity {
    var hp: Int
    var target: Link<Entity>?
}

fun main() r: Int {
    let world = Pool<Entity>.new()
    let a = world.add(Entity{hp: 10, target: null})
    let b = world.add(Entity{hp: 12, target: a})
    a.target = b                     // a cycle, as written
    world.destroy(a)
    if b.target.isAlive() { return 1 }   // false: the link is stale, not dangling
    world.dispose()
    return 0
}
```

- `link(x)` makes a link to an owned or borrowed object.
- Field access and method calls through a link work like on the object.
- Using a link to a freed object stops the program with `link.stale`.
  `l.isAlive()` tests without stopping.
- Freeing an object while a link-based borrow of it is in use (a method
  call through the link, for example) stops the program with `link.borrowed`.
- Links and linkable objects stay on one thread (`E_LINK_SEND`).
- A link to a type that cannot be linked is `E_LINK_TARGET`.

`Pool<T>` (`collections.pool`) is the usual owner for many linked objects:
`add(item)` returns a link, `destroy(l)` frees the object, `remove(l)` hands it
back to the caller, and `contains`, `links`, `length` and `dispose` do what
their names say. All operations are O(1).

Only linkable classes carry the 8-byte link header. Mark the class
`@linkable`. **In progress:** the compiler also infers linkability for a class
used as a link target, so the annotation can be left out; until that is
finished in every context, write `@linkable`.

**Planned:** `?.` on links, implicit `link()` where a `Link<T>` is expected,
and closures that capture a link automatically.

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
with it. Linkable objects are not: they stay on the link allocator.

There is no separate `arena { }` block: `region { }` is the arena.

## `unsafe`

Some operations cannot be checked. Outside an `unsafe { }` block or an
`unsafe fun` they are `E_UNSAFE_REQUIRED`: dereferencing or doing arithmetic
on raw pointers, taking an address, calling an `extern` or `unsafe` function,
`transmute`, the raw memory intrinsics, and reading or writing a mutable
global that is not synchronised.

Write `unsafe` once, where you bind a foreign function. A foreign function
without pointers that cannot misbehave for any argument can be marked `@safe`
and is then called like any Seen function:

```seen
@safe
extern "C" fun getpid() r: Int32

fun main() r: Int {
    println("pid {getpid()}")
    return 0
}
```

A `@safe` declaration that takes or returns a raw pointer is
`E_UNSAFE_SAFE_DECLARATION`. `unsafe` turns off no other rule. See
[Unsafe enforcement](migration/unsafe-enforcement.md) and [FFI](ffi.md).

## Closures and threads

A closure passed to a function that only calls it during the call borrows
what it uses: shared if it only reads, exclusive if it writes. These borrows
take part in the reference check. A closure that is stored or returned cannot
capture a borrow (`E_BORROW_ESCAPES`).

**Planned:** closures that capture enclosing locals do not lower yet (see
[Known Limitations](known-limitations.md)); the capture rules for escaping
closures and tasks follow when they do.

Values cross threads only when the compiler proves it is safe. `Send` permits
ownership transfer to another task; `Share` permits concurrent read-only
access. Both are derived from the type's fields:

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

A mutable array is not made safe by nesting it in an annotated class or by
passing it through a generic without the matching bound. Mutable shared state
lives behind `Atomic<T>`, `Mutex<T>`, `RwLock<T>` or another synchronization
type. `Arc<T>` requires `T: Share`; `BoundedChannel<T>` requires `T: Send`.
These rules hold across imports and parallel captures. See
[Concurrency](concurrency.md).

## Resource types

Classes marked `@c_resource` wrap a native handle. They move like any owned
value and are released at scope exit. `@move` is still accepted, but every
owned type already moves, so it adds nothing.

The standard library exposes `OwnedResourceToken` and `acquireOwnedResource`
for bounded, generation-checked resource identities; `release` is idempotent.

## Allocation failure

Allocation failure is part of memory safety. A program can set or inherit a
process allocation budget with `SEEN_MEMORY_LIMIT_BYTES`; the runtime tracks
used bytes, peak bytes and allocation failures, and reports a Seen allocation
failure instead of relying on the host to kill the process.

Allocation-heavy code can check the budget first:

```seen
import core.result.{Result, Ok}
import core.unit.{Unit}
import memory.allocation.{AllocError, ensureAllocationBudget}

fun reserveScratch(bytes: Int) r: Result<Unit, AllocError> {
    ensureAllocationBudget(bytes)?
    return Ok(Unit{})
}
```

```seen
import memory.allocation.{setMemoryLimitBytes, memoryStats}

setMemoryLimitBytes(128 * 1024 * 1024)
let stats = memoryStats()
println("peak bytes: {stats.peakBytes}")
```

`MemoryStats` reports `limitBytes`, `usedBytes`, `peakBytes`,
`remainingBytes` and `allocationFailures`.

## Stack vs heap

Primitive types live on the stack. Classes are heap-allocated and handled
through 64-bit handles. Arrays and strings keep their data on the heap.

```seen
let x = 42          // stack
let name = "hello"  // literal data, no allocation
let arr = [1, 2, 3] // array data on heap, handle on stack
```

For manual allocation strategies the `memory` module has `StackRegion` (LIFO),
`PoolRegion` (fixed-size blocks) and `MappedRegion` (memory-mapped). See
[API Reference: Memory](api-reference/memory.md).

## Defer

Run cleanup code when leaving a scope, however the scope exits:

```seen
fun processFile(path: String) r: String {
    let file = File.open(path)
    defer { file.close() }
    return file.readContent()
}
```

`errdefer` runs only when the scope exits with an error:

```seen
fun allocateResources() r: Result<Handle, String> {
    let handle = acquire()
    errdefer { release(handle) }
    configure(handle)?  // if this fails, handle is released
    return Ok(handle)
}
```

## Layout control

| Annotation | Effect |
|---|---|
| `@packed` | no padding between fields |
| `@cache_line` | align to a cache line (64 bytes) |
| `@trivially_copyable` | the type may be copied with `memcpy` |

## Diagnostics

| Code | Meaning |
|---|---|
| `E_OWNERSHIP_USE_AFTER_MOVE` | a moved value is used |
| `E_OWNERSHIP_POSSIBLY_MOVED` | a value moved on some paths is used |
| `E_OWNERSHIP_MOVE_FROM_PLACE` | an owned value is moved out of a field or element |
| `E_OWNERSHIP_TYPE_UNRESOLVED` | the type of a binding is unknown; add an annotation |
| `E_DROP_NOT_OWNER` | `.free()` on something that is not an owner |
| `E_BORROW_CONFLICT` | a value is changed, moved or freed while borrowed, or read while exclusively borrowed |
| `E_BORROW_EXCLUSIVE_OVERLAP` | two `ref` arguments of one call overlap |
| `E_BORROW_IMMUTABLE` | a write through a shared borrow |
| `E_BORROW_ESCAPES` | a borrow is stored, captured or returned |
| `E_BORROW_RETURN_ROOT` | a returned borrow does not point into the receiver or a parameter |
| `E_BORROW_MIXED_INIT` | the branches of an `if`/`when` initializer disagree on borrow versus owner |
| `E_LINK_TARGET` | the target of a `Link` cannot be linked |
| `E_LINK_SEND` | a link or linkable object crosses threads |
| `E_REGION_ESCAPE` | a region value leaves its region |
| `E_REGION_OUTER_MUTATION` | an outer owned value is changed inside a region |
| `E_REGION_DROP_TYPE` | a type with a destructor is created inside a region |
| `E_UNSAFE_REQUIRED` | an unchecked operation outside `unsafe` |
| `E_UNSAFE_SAFE_DECLARATION` | `@safe` on a foreign function that uses pointers |
| `W_CONVENTION_CHANGED` | an inferred convention of a public function became stronger |

Runtime stops: `link.stale`, `link.borrowed`, `borrow.overlap`, index out of
bounds, null dereference and integer division by zero.

## Related

- [Concurrency](concurrency.md) -- thread safety with `@send`/`@share`
- [API Reference: Sync](api-reference/sync.md) -- Mutex, atomics
- [API Reference: Memory](api-reference/memory.md) -- allocation budgets and regions
- [Unsafe enforcement](migration/unsafe-enforcement.md)
