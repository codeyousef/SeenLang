# Collections

## Array\<T\>

The built-in dynamic array type. All Seen programs have access to `Array<T>`.

### Construction

```seen
let arr = Array<Int>()                // empty
let arr = [1, 2, 3, 4, 5]            // literal
let arr = Array<Int>.withLength(100)  // pre-sized
```

### Methods

| Method | Return | Description |
|--------|--------|-------------|
| `push(value: T)` | `Void` | Append element |
| `pop()` | `T` | Remove and return last element |
| `get(index: Int)` | `T` | Get element at index |
| `set(index: Int, value: T)` | `Void` | Set element at index |
| `length()` / `len()` / `size()` | `Int` | Number of elements |
| `isEmpty()` | `Bool` | True when there are no elements |
| `first()` / `last()` | `T` | First / last element; stops on an empty array like `get` |
| `insert(index: Int, value: T)` | `Void` | Insert, shifting later elements |
| `remove(index: Int)` / `removeAt(index: Int)` | `T` | Remove and return the element at index |
| `swap(i: Int, j: Int)` / `reverse()` | `Void` | Reorder in place |
| `truncate(length: Int)` / `clear()` | `Void` | Drop elements from the end / all elements |
| `reserve(n: Int)` / `tryReserve(n: Int)` | `Void` / `Bool` | Grow storage up front |
| `drain()` | `Array<T>` | Move every element into a new array, leaving this one empty |
| `contains(value: T)` / `indexOf(value: T)` | `Bool` / `Int` | Search with `==`; `indexOf` is -1 when absent. `T` is `Int`, `Float` or `String` |
| `sort()` | `Void` | Ascending in place (`Float`: NaN last; `String`: byte order). `T` is `Int`, `Float` or `String` |

`seen check` rejects any other method on an `Array`, and a wrong argument
count. `join(separator)` on `Array<String>` comes from `import str.string`.

### Runtime Array Functions

| Function | Description |
|----------|-------------|
| `seen_arr_new_str()` | Create empty string array |
| `seen_arr_new_ptr()` | Create empty pointer array |
| `seen_arr_push_str(arr, s)` | Push string |
| `seen_arr_push_i64(arr, val)` | Push integer |
| `seen_arr_push_f64(arr, val)` | Push float |
| `seen_arr_push_ptr(arr, ptr)` | Push pointer |
| `seen_arr_get_str(arr, idx)` | Get string at index |
| `seen_arr_get_i64(arr, idx)` | Get integer at index |
| `seen_arr_set_i64(arr, idx, val)` | Set integer at index |
| `seen_arr_set_str(arr, idx, s)` | Set string at index |
| `seen_arr_length(arr)` | Get array length |

### Example

```seen
var names = Array<String>()
names.push("Alice")
names.push("Bob")
names.push("Charlie")

for name in names {
    println("Hello, {name}!")
}
```

## Vec\<T\>

Contiguous vector with amortized O(1) push/pop and O(1) indexed access.
`Vec<T>` is the preferred performance-oriented growable sequence when callers
need repeated `get`, `set`, iteration, or conversion back to `Array<T>`.

```seen
import collections.vec
```

### Construction

```seen
let v = Vec<Int>.new()
let v = Vec<Int>.withCapacity(1000)
```

### Methods

| Method | Return | Description |
|--------|--------|-------------|
| `push(value: T)` | `Void` | Append element |
| `pop()` | `T` | Remove last |
| `get(index: Int)` | `T` | Get by index |
| `set(index: Int, value: T)` | `Void` | Set by index |
| `len()` | `Int` | Length |
| `isEmpty()` | `Bool` | Check empty |
| `capacity()` | `Int` | Total capacity |
| `clear()` | `Void` | Remove all elements |
| `reserve(capacity: Int)` | `Void` | Grow storage up front |
| `toArray()` | `Array<T>` | Copy into an `Array<T>` |

`tryWithCapacity`, `tryPush`, `tryReserve` and `tryToArray` return
`Result<_, AllocError>` instead of stopping when the allocation budget is
exhausted.

## HashMap\<K, V\>

Open-addressed hash map with backward-shift deletion. Iteration order is
non-deterministic. The native implementation hashes word keys directly and
String keys by their bytes; it never converts a key to text to hash it.
The source declaration mirrors the native 48-byte header and does not provide
an alternate bucket representation. Construct maps through their factories;
raw header literals cannot establish buffer ownership.

```seen
import collections.hash_map
```

### Construction

```seen
let map = HashMap<String, Int>()
let map = HashMap<String, Int>.withCapacity(100)
```

### Methods

| Method | Return | Description |
|--------|--------|-------------|
| `insert(key: K, value: V)` | `Bool` | Insert or update; true when the key was new, false when it replaced a value |
| `get(key: K)` | `Option<V>` | Lookup by key |
| `getOrDefault(key: K, defaultValue: V)` | `V` | Lookup without allocating an `Option` result |
| `containsKey(key: K)` | `Bool` | Probe without allocating an `Option` result |
| `getUnchecked(key: K)` | `V` | Direct lookup for hot paths after `containsKey`; missing keys are caller error |
| `remove(key: K)` | `Option<V>` | Remove by key |
| `removeOrDefault(key: K, defaultValue: V)` | `V` | Remove without allocating an `Option` result |
| `keys()` / `values()` | `Array<K>` / `Array<V>` | Copy snapshot of keys or values (requires Copy elements) |
| `len()` / `size()` | `Int` | Number of entries |
| `isEmpty()` | `Bool` | Check empty |
| `clear()` | `Void` | Remove all entries |
| `reserve(requiredEntries: Int)` | `Void` | Grow storage up front |

`tryWithCapacity`, `tryInsert` and `tryReserve` return `Result<_, AllocError>`
instead of stopping when the allocation budget is exhausted.

`getOrDefault` borrows its default and may return it. A default built in the
call (`map.getOrDefault(k, Entry{..})`) lives as long as the statement, except
that in `let x = ...` (also nested, `let n = f(map.getOrDefault(..))`) it lives
until `x`'s scope ends, and in `x = map.getOrDefault(..)` until the next such
assignment to `x` or the end of `x`'s scope. A borrow of the result therefore
cannot be returned as `r: borrow V`, and it cannot be used after `x` is
reassigned that way; bind the default to a local first when it must live
longer.

The compiler lowers `HashMap` method calls on common key/value types to
runtime functions. Those functions are internal; call the methods.

The native helper contract uses the table's actual key hash and physical slots:
`hashKey(key)` returns the native hash, `bucketIndex(hash)` masks it by the
current capacity, and `findEntryIndex(key)` returns the current occupied slot
or `-1`. Hashes and slots are implementation details, not persistent identifiers;
mutation or reservation can change slots. The former source fallback's hash of
`key.toString()` is not the native hash contract.

Native `insertWithHash` requires the native hash of its key. `writeEntry`
requires that hash and the existing key's slot or first available native probe
slot. Both perform normal owned insertion/replacement, update length themselves,
and may grow the table; callers must not separately adjust occupancy.
`markRemoved` requires an occupied slot and destroys both stored payloads.
`initializeBuckets` requires an empty map. Violating these helper preconditions
stops execution. `resize`/`tryResize` double bucket capacity while preserving
entries; the fallible form keeps all existing buffers and contents on failure.

### Example

```seen
var scores = HashMap<String, Int>()
scores.insert("Alice", 95)
scores.insert("Bob", 87)
scores.insert("Charlie", 92)

let alice = scores.get("Alice")
if alice.isSome() {
    println("Alice's score: {alice.unwrap()}")
}
```

## BTreeMap\<K, V\>

Ordered map based on B-tree. Keys are kept sorted.

```seen
import collections.btree_map
```

Same lookup and removal methods as HashMap, but `keys()` and `values()` are
returned in key order. `insert(key, value)` returns `Bool`. There are no
`try*` variants.

## HashSet\<T\>

Unordered set backed by `HashMap<T, Unit>`.

```seen
import collections.hashset
```

Methods: `insert`, `remove`, `contains`, `len`, `isEmpty`, `clear`, `reserve`,
plus `try*` variants. `StringHashSet` in the same module is the string-key
form.

## BTreeSet\<T\>

Ordered set backed by `BTreeMap<T, Unit>`.

```seen
import collections.btree_set
```

Methods: `insert`, `remove`, `contains`, `values`, `len`, `isEmpty`, `clear`.

## LinkedList\<T\>

Built-in doubly linked list. The compiler maps its methods to runtime calls.

### Methods

| Method | Description |
|--------|-------------|
| `pushFront(value: T)` / `pushBack(value: T)` | Add to front or back |
| `popFront()` / `popBack()` | Remove from front or back |
| `peekFront()` / `peekBack()` | Read front or back without removing |
| `len()` / `size()` | Length |
| `isEmpty()` | Check empty |
| `clear()` | Remove all elements |

## LinkList\<T\>

Doubly linked list whose nodes are owned by a `Pool<LinkListNode<T>>`.
`head`, `tail`, `prev` and `next` are `Link` values, so a node can be removed
from the middle in O(1). A handle to a removed node is stale, not dangling.

```seen
import collections.linked_list.{LinkList}

let list = LinkList<Int>.new()
let a = list.pushBack(1)
let b = list.pushBack(2)
list.remove(b)
```

| Method | Return | Description |
|--------|--------|-------------|
| `pushBack(value)` / `pushFront(value)` | `Link<LinkListNode<T>>` | Add a node |
| `insertAfter(at, value)` / `insertBefore(at, value)` | `Link<LinkListNode<T>>` | Insert next to a live node |
| `remove(n)` | `Bool` | Unlink and free; false if `n` is stale or not in this list |
| `contains(n)` | `Bool` | True when `n` is a live node of this list |
| `length()` / `isEmpty()` | `Int` / `Bool` | Size queries |
| `clear()` / `dispose()` | `Void` | Free every node |

## VecDeque\<T\>

Double-ended queue with O(1) front/back operations.

```seen
import collections.vecdeque
```

`VecDeque<T>` and the integer form `IntVecDeque` provide `pushBack`,
`pushFront`, `popFront`, `popBack`, `front`, `back`, `get`, `len`, `isEmpty`
and `clear`. Pops and reads return `Option`.

## SmallVec\<T\>

Inline-storage vector that avoids heap allocation for small sizes:

```seen
let sv = seen_small_vec_new(8)   // inline capacity of 8
seen_small_vec_push_i64(sv, 42)
let val = seen_small_vec_get_i64(sv, 0)
let len = seen_small_vec_length(sv)
seen_small_vec_clear(sv)
```

Falls back to heap when inline capacity is exceeded.

## StringHashMap\<V\>

Optimized `HashMap<String, V>` with string-specific hashing.

```seen
import collections.string_hash_map
```

## Map\<K, V\>

Compatibility map in `collections/map`. It uses `put(key, value)` instead of
`insert` and adds `containsValue(value)`. The compiler lowers it to the same
runtime as `HashMap`.

## ByteBuffer

Low-level byte storage for binary data. `ByteArray` and `ByteBuffer` use compact
runtime-backed byte storage and expose `Int` values at the API boundary.

```seen
import collections.byte_buffer

let bytes = ByteBuffer.withCapacity(1024)
bytes.reserve(4096)
bytes.push(255)
bytes.push(256)   // stored as 0
let value = bytes.get(0)
```

### Byte APIs

| Type | Description |
|------|-------------|
| `ByteArray` | Compact growable byte array |
| `ByteBuffer` | Convenience wrapper around `ByteArray` |
| `Int32Buffer` / `Int64Buffer` | Primitive integer buffer APIs backed by compact runtime storage |
| `Float32Buffer` / `Float64Buffer` | Primitive floating-point buffer APIs backed by native `float`/`double` storage |

| Method | Return | Description |
|--------|--------|-------------|
| `capacity()` | `Int` | Current allocated capacity |
| `tryReserve(requiredCapacity)` | `Bool` | Grow backing storage without aborting on allocation failure |
| `reserve(requiredCapacity)` | `Void` | Grow backing storage or panic with a Seen diagnostic |
| `push(value: Int)` | `Void` | Append byte, masked to `0..255` |
| `append(other)` | `Void` | Append another byte buffer |
| `get(index: Int)` | `Int` | Read byte |
| `set(index: Int, value: Int)` | `Void` | Write byte |
| `slice(start: Int, end: Int)` | same type | Copy a byte range |
| `reverse()` | `Void` | Reverse in place |
| `fill(value: Int)` | `Void` | Fill existing bytes |
| `toArray()` / `toIntArray()` | `Array<Int>` | Convert to integer byte values |

## Algorithms

Shared collection algorithms for performance-sensitive integer and floating-point
paths.

```seen
import collections.algorithms
```

Module path: `collections/algorithms`.

| Function / Type | Description |
|-----------------|-------------|
| `binarySearchInt(values, needle)` | Return matching index or `-1` |
| `lowerBoundInt(values, needle)` | First insertion slot not less than `needle` |
| `upperBoundInt(values, needle)` | First insertion slot greater than `needle` |
| `unstableSortInt(values)` | In-place introsort with insertion sort for small partitions and a heapsort depth fallback |
| `stableSortInt(values)` | Stable sorted copy |
| `radixSortInt(values)` | Signed integer radix sort that preserves negative/positive ordering |
| `IntPriorityQueue.min()` / `.max()` | Binary heap priority queues |
| `binarySearchFloat(values, needle)` | Return matching float index or `-1` |
| `lowerBoundFloat(values, needle)` | First float insertion slot not less than `needle` |
| `upperBoundFloat(values, needle)` | First float insertion slot greater than `needle` |
| `unstableSortFloat(values)` | In-place introsort for `Array<Float>` |
| `stableSortFloat(values)` | Stable sorted float copy |
| `FloatPriorityQueue.min()` / `.max()` | Binary heap priority queues for floats |

## BitSet

Compact bit set.

```seen
import collections.bit_set
```

## StringBuffer

Mutable string buffer used by parser, compiler, and text-heavy runtime code.

```seen
import collections.string_buffer
```

## StdString

`collections/std_string` provides `StdString`, a stdlib wrapper around string
operations that need a class-style surface.

## Pool\<T\>

`Pool<T: Linkable>` owns many `@linkable` objects. Everything else refers to
them through `Link<T>` values, which can be copied, stored in fields and
collections, and form cycles. Using a link after its object was destroyed
stops the program with `link.stale`; it never reads freed memory.

```seen
import collections.pool.{Pool}

@linkable
class Entity { var hp: Int; var target: Link<Entity>? }

let world = Pool<Entity>.new()
let a = world.add(Entity{ hp: 10, target: null })
let b = world.add(Entity{ hp: 12, target: a })
world.destroy(a)
b.target.isAlive()   // false
```

| Method | Return | Description |
|--------|--------|-------------|
| `add(item)` | `Link<T>` | Take ownership and return a link |
| `destroy(l)` | `Bool` | Free the object; every link to it becomes stale |
| `remove(l)` | `T?` | Hand the object back to the caller |
| `contains(l)` | `Bool` | True when `l` names a live object of this pool |
| `linkAt(index)` | `Link<T>` | Link to a slot; slot order changes on removal |
| `links()` | `Array<Link<T>>` | Snapshot of links to every object |
| `length()` / `isEmpty()` | `Int` / `Bool` | Size queries |
| `clear()` / `dispose()` | `Void` | Free every object |

`add`, `remove`, `destroy` and `contains` are O(1). Link counters are in
`memory/link`; see [Memory](memory.md#links).
