# Memory Model

Seen uses ownership and a compile-time **reference check** for ordinary
references. It also provides checked links (`Link<T>`) and regions for
graphs. These mechanisms require neither a garbage collector nor lifetime
annotations.

The 0.23.0 development compiler checks ownership, references, regions and
unsafe operations in user modules and migrated library modules. Some
standard-library and compiler modules still have migration exemptions.
Automatic drop is decided once for the whole program. Importing even one
exempt module, directly or indirectly, disables automatic drop in user code
too. The compiler still checks the migrated modules in that program.
[Migration list](../compiler_seen/src/typechecker/safety_mode.seen) ·
[Safety-mode contract](../tests/misc_root_tests/seen_safety_mode_contract.sh)

The design documents describe the intended model and its inference rules.
[Memory-safety design](design/memory-safety-model.md) ·
[Ownership inference](design/safety-ergonomics.md)

## The four ways to hold a value

| How you hold it | Written as | Who frees it | Aliases | Checked |
|---|---|---|---|---|
| Owned | `let`/`var`, a field or an element of type `T` | the owner, automatically when drop is enabled | none: it moves | compile time |
| Borrowed | a borrowing parameter, `let x = obj.field`, `ref x = place` | nobody: the owner outlives it | shared XOR exclusive, cannot be kept | compile time |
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

A partial move transfers an owned field from a local owner, an owned
parameter or an owned receiver. For example, passing `pair.left` to an
`own` parameter leaves `pair.right` usable. Reading the moved field or
passing `pair` as a whole is an error until the field is refilled.
Automatic drop releases the remaining fields when enabled.
[Partial-move examples](../tests/memory/test_partial_move_paths.seen) ·
[Use after a field move](../tests/fixtures/safety-own/invalid/partial_move_whole_used.seen)

A class with a user-written `drop()` must reach its destructor with its
fields intact. The destructor can dismantle its own receiver. Elsewhere,
use an operation that leaves a valid field or removes a collection element.
[Destructor restriction](../tests/fixtures/safety-own/invalid/partial_move_user_destructor.seen)

| Operation | Effect |
|---|---|
| `take(slot)` | moves the value out of a nullable field and leaves `null` |
| `replace(slot, newValue)` | moves the old value out and stores the new one |
| `swap(a, b)` | exchanges two places |
| `arr.pop()`, `arr.remove(i)` | move an element out of an array |

For an owned field, `let x = obj.field` borrows it and `ref x = obj.field`
borrows it exclusively. `var x = obj.field` takes the field when the path
permits a partial move. If `obj` is borrowed, `var x` can instead borrow
the field. Assigning an unrelated fresh owner to that binding is rejected.
[Field bindings](../tests/fixtures/safety-own/happy/borrow_bindings.seen) ·
[Invalid rebinding](../tests/fixtures/safety-own/invalid/var_borrow_new_owner.seen)

When the compiler cannot work out the type of a binding, it reports
`E_OWNERSHIP_TYPE_UNRESOLVED` and asks for a type annotation. It never guesses.

## Automatic drop

With automatic drop enabled, an owner is dropped when its scope ends, when it is overwritten, and when the
value that contains it is dropped. Every way out of a scope runs the drops:
falling through, `break`, `continue`, `return`, `?` and `throw`. `defer` and
`errdefer` blocks run first. Locals drop in reverse order of declaration.

A new value that is not bound to a name is a temporary. It is dropped at
the end of its statement, for example in `make(k).count` or
`make(k).items.length()`. A binding that would outlive the temporary is
rejected with `E_BORROW_ESCAPES`. If an owned field of a temporary is handed
to an owner, as in `return make(k).items`, the field moves out and the rest
of the temporary is dropped. If a class on the field's path declares its own
`drop()`, the move is rejected with `E_OWNERSHIP_MOVE_FROM_PLACE`, as it is
for a local: bind the value and use `replace(...)` or `take(...)`.
A `for` loop over a field of a temporary, as in `for x in make(k).items`,
keeps the temporary until the loop ends; so does a loop through a class's
`iter()` protocol (`for x in make(k).bag`), which also drops the iterator
`iter()` made after the loop.
[Temporary field reads](../tests/memory/test_temporary_field_reads.seen)

`found ?: fallback` used where an owner is required, as in
`return find(k) ?: fallback`, an `own` argument or a store, hands over
whichever arm ran. The payload moves out of its `T?` box, and the box is
then dropped on its own. A named fallback moves too. Read only within its
statement, a fresh `T?` from a call is a temporary, as in `find(k)?.length`
or `(find(k) ?: other).length()`.
[Nullable expressions](../tests/memory/test_nullable_expressions.seen)
The same holds for `find(k).unwrap()`, `find(k).expect(..)`, `find(k)!!`,
a safe call such as `find(k)?.size()` and a chain such as
`find(k)?.make().count`: the box, its payload and each fresh value inside
the chain are dropped when the statement ends. A String payload kept by a
binding is copied first.
A `?.` value kept as a `T?` is a fresh box: for a scalar or String member it
owns its own copy, for a fresh result (`a?.make()`) it owns that result, and
for a class or Array field (`a?.inner`) it is a header around the borrowed
field that frees only itself. `find(k)!!` and `find(k).expect(..)` kept by a
binding or an `own` parameter move the payload out of the fresh box, which is
then dropped.
A fresh `T?` that is only read is a temporary as well: compared
(`find(k) == null`, `find(a) == find(b)`), tested with `in`, used as a
`when` subject or as text. When both arms of `a ?: b` are nullable, the
result is the box of the arm that ran. The box of a fresh arm belongs to the
binding, to the statement, or to the owner the result is handed to. A named
arm handed to an owner moves, as in `return named ?: find(k)` or
`let x = find(k) ?: named`.
[Safe call temporaries](../tests/memory/test_safe_call_temporaries.seen)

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
dropped twice. A legal partial move can also free an owned field early.
In safe code, freeing a borrowed owner is `E_DROP_NOT_OWNER`. A link
does not own its target.

Inside `unsafe`, `this.field.free()` through a borrowed receiver releases the
field's storage in place and leaves it in the field. Assigning the field later
in the same block (`this.field = v`) would drop that storage again, so it is
`E_OWNERSHIP_USE_AFTER_MOVE`: assign the field without the `free()`, and the
assignment drops the old value whole. A `free()` on a path that then leaves
the block (`return`, `break`) is not affected. A field written without
`this.` is not tracked by this check.

Drops are not run when the program stops on a panic (index out of bounds,
stale link, allocation failure).

When a dependency disables automatic drop, scope exit alone does not
release ordinary owners. Follow the resource's explicit cleanup contract in
that build. The release gate checks for outstanding migration exemptions.
[Migration release gate](../tests/misc_root_tests/seen_safety_migration_release_gate.sh)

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
closure that outlives the call, or returned with the lifetime of a local
owner. A returned borrow must have a surviving owner the compiler can
identify, such as a borrowed parameter, the receiver or a tracked global.
Storing a borrow can produce `E_BORROW_ESCAPES`. Returning a borrow of
a local owner produces `E_BORROW_RETURN_ROOT`.

A `var` borrow may be pointed at another place, also at a place owned by an
inner block. It must not be used after that block drops the owner
(`E_BORROW_ESCAPES`). Pointing it elsewhere again before the next use is
accepted.
[Rejected](../tests/fixtures/safety-borrow/invalid/outlived_owner_element.seen) ·
[Accepted](../tests/fixtures/safety-borrow/happy/repointed_borrow_outlives_inner_owner.seen)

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
their names say. Enumerating or disposing of the pool visits its live entries.

Only linkable classes carry the 8-byte link header. Mark the class
`@linkable`. **In progress:** the compiler also infers linkability for a class
used as a link target, so the annotation can be left out; until that is
finished in every context, write `@linkable`.

`Link<T>?` stores null as zero in the 64-bit link. `if let`, `?.` and
`??` can test a nullable link. [Nullable link example](../tests/memory/test_link_nullable.seen)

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
`transmute` and raw memory intrinsics. Ordinary mutable globals have a
separate copy per thread. Replacing a shared mutable global requires
`unsafe`. [Global storage rules](migration/unsafe-enforcement.md#mutable-globals-are-thread-local)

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
`E_UNSAFE_SAFE_DECLARATION`. The reference check still tracks Seen
references inside an `unsafe` block. For example, writing to a value while
a reference returned by a foreign call is live can produce
`E_BORROW_CONFLICT`. The caller is responsible for the lifetime, aliasing
and ownership of raw addresses it passes across that boundary.
[Foreign reference conflict](../tests/fixtures/safety-borrow/invalid/ref_result_binding_overlap.seen) ·
[FFI](ffi.md)

An `extern` whose symbol is a Seen function of the same program
(`extern fun Ledger_settle(...)` for the method `Ledger.settle`) is a forward
declaration. A parameter written without a word is `own` when the
definition takes ownership of it, so callers hand over what the definition
consumes. A written word must agree with the definition on ownership: a
`borrow` extern in front of a definition that frees its argument is
`E_OWNERSHIP_EXTERN_CONVENTION`. Such a definition's result is owned, unless
it lends only from globals; callers of the extern then borrow it too.
[Transfer](../tests/fixtures/safety-own/happy/extern_forward_transfers.seen) ·
[Mismatch](../tests/fixtures/safety-own/invalid/extern_borrow_owning_definition.seen)

## Closures and threads

Ordinary closure literals that capture enclosing locals still have
incomplete compiler support in this development version. For
`parallel_for`, the compiler supports immutable `Share` captures held
until the workers join. [Known limitations](known-limitations.md#language-and-code-generation)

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

A cleanup that can fail must not lose its owner. A standard-library
`release()` that frees the object on success returns
`Result<Bool, Refused<T, E>>` (`core.ownership`): when it fails, for example
because the resource is still busy, the error hands the object back intact in
`owner`, beside `error`. Operations that take an owner and can reject it, such
as `AsyncFdStream.take`, report rejection the same way.

```seen
var device = GpuDevice.open(provider, report, limits).intoOk()
let busy = device.release()
if busy.isErr() {
    let refused = busy.intoErr()
    println(refused.error.code)        // "gpu.busy"
    device = refused.owner             // the device is usable again
}
```

Generic owners do the same: `GpuBuffer<T>.release()` returns
`Result<Bool, Refused<GpuBuffer<T>, GpuError>>` and
`WorkerCompletionQueue<T>.release()` returns
`Result<Bool, Refused<WorkerCompletionQueue<T>, AsyncError>>`. Each closed
instantiation (`GpuBuffer<UInt32>`) gets its own class, in which the refusal
type is closed too.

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
| `E_OWNERSHIP_MOVE_FROM_PLACE` | an attempted field or element move lacks ownership or would leave an invalid container |
| `E_OWNERSHIP_TYPE_UNRESOLVED` | the type of a binding is unknown; add an annotation |
| `E_OWNERSHIP_EXTERN_CONVENTION` | an extern forward declaration of a Seen function writes a convention its definition does not have |
| `E_DROP_NOT_OWNER` | `.free()` on something that is not an owner |
| `E_BORROW_CONFLICT` | a value is changed, moved or freed while borrowed, or read while exclusively borrowed |
| `E_BORROW_EXCLUSIVE_OVERLAP` | two `ref` arguments of one call overlap |
| `E_BORROW_IMMUTABLE` | a write through a shared borrow |
| `E_BORROW_ESCAPES` | a borrow is stored, captured or returned |
| `E_CLOSURE_ESCAPING_BORROW` | a closure or trailing block that may outlive its frame captures a borrow |
| `E_BORROW_RETURN_ROOT` | a returned borrow lacks a surviving owner the compiler can identify |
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
