# Memory

Modules: `memory/allocation`, `memory/introspection`, `memory/link`,
`memory/aligned_buffer`, `memory/mapped_file`, `memory/mapped_region`,
`memory/pool_region`, `memory/stack_region`

These modules expose allocation-budget helpers, runtime counters, link
counters, and region-style memory helpers.

| Type | Module | Purpose |
|------|--------|---------|
| `AllocError` | `memory/allocation` | Allocation failure details for `Result` APIs |
| `MemoryStats` | `memory/allocation` | Current runtime memory limit, usage, peak, remaining budget, and failures |
| `OwnedBuffer<T>` | `memory/aligned_buffer` | Move-only aligned buffer; `allocate(...)` and `close()` |
| `MappedFile` / `MappedWindow` | `memory/mapped_file` | Read-only mapped file and checked windows into it |
| `MappedRegion` | `memory/mapped_region` | Memory-mapped allocation region |
| `PoolRegion` | `memory/pool_region` | Pool-backed allocation region |
| `StackRegion` | `memory/stack_region` | Stack-like allocation region |

## Allocation budget

```seen
import memory.allocation.{setMemoryLimitBytes, memoryStats, ensureAllocationBudget}
```

| Function | Return | Description |
|----------|--------|-------------|
| `setMemoryLimitBytes(bytes)` | `Void` | Set the process allocation budget |
| `memoryStats()` / `MemoryStats.current()` | `MemoryStats` | Snapshot of limit, used, peak, remaining and failure count |
| `memoryRemainingBytes()` | `Int` | Remaining tracked budget |
| `memoryReservedBytes()` | `Int` | Recyclable pool capacity not currently checked out |
| `allocationBudgetAvailable(bytes)` | `Bool` | Check the budget without allocating an error |
| `ensureAllocationBudget(bytes)` | `Result<Unit, AllocError>` | Check the budget before a fallible allocation |

## Runtime counters

`memory/introspection` reads runtime state for tests, benchmarks and
diagnostics. Callers do not need `unsafe`. All functions are
`@nondeterministic`.

| Function | Return | Description |
|----------|--------|-------------|
| `memoryUsedBytes()` | `Int64` | Live allocated bytes, including checked-out pool slots |
| `memoryPeakBytes()` | `Int64` | Highest committed byte count so far |
| `memoryPoolReservedBytes()` | `Int64` | Recyclable pool capacity not checked out |
| `memoryLimitBytes()` | `Int64` | Allocation budget in bytes, or 0 when unlimited |
| `liveAtomicCount()`, `liveMutexCount()`, `liveConditionCount()` | `UInt64` | Live sync objects |
| `liveExecutorThreadCount()`, `liveReadinessHandleCount()` | `UInt64` | Live executor threads and readiness handles |
| `monotonicNanos()` | `Int64` | Monotonic clock in nanoseconds |

Prefer these functions to local `extern` declarations of the same runtime
symbols (`seen_memory_used_bytes`, `seen_memory_limit_bytes`,
`seen_memory_reserved_bytes`, and so on).

## Links

`Link<T>` is a checked, copyable reference to a `@linkable` object. `Link<T>`,
`link(x)`, member access through a link and `isAlive()` are part of the
language. Using a link after its target was freed stops the program with
`link.stale`. Freeing a target while it is borrowed stops it with
`link.borrowed`. Neither can corrupt memory. `collections/pool` provides
`Pool<T>`, the usual owner of linked objects; see
[Collections](collections.md#poolt).

`memory/link` holds the queries that have no syntax of their own:

| Function | Return | Description |
|----------|--------|-------------|
| `linkLiveCount()` | `Int` | Live `@linkable` objects owned by the calling thread |
| `linkRetiredCount()` | `Int` | Link slots this thread has retired after heavy reuse |
| `linkReclaimedBytes()` | `Int` | Bytes of retired slots returned to the operating system |

See [Memory Model](../memory-model.md) for conceptual background.

## Optional aggregate values

An `Option<Record>` or `Record?` containing a `repr(C)` record owns its container
and a payload box. Creating it from a record value copies that value; creating
it from a record literal transfers the literal's temporary storage. Aggregate
payload layouts are bounded at 16 MiB; invalid or larger layouts report
`E_OPTION_LAYOUT`.

`unwrap()` checks presence and returns a record value copy. Repeated unwraps
remain valid while the Option owner is alive. Call `.free()` on the Option once
to release its payload box and container; a None Option releases its container.
An unwrapped value remains usable after that cleanup.

Pointer fields remain borrowed. Keep their buffer or region owner alive while
using the copied record. Releasing the Option leaves those pointees owned by
their original buffer or region, as with `Span<T>` and `PackedView`.

Passing or returning an aggregate record literal copies its value and releases
its temporary storage. Local aggregate initialization follows the same rule.
The copy preserves borrowed pointer fields; it does not extend their owners'
lifetimes. Both pooled and larger literal storage follow this cleanup rule.

Concrete generic record spellings such as `Span<UInt8>` and
`MutableSpan<UInt8>` retain aggregate value storage. Reading their fields reads
the descriptor, not a heap object at the descriptor's data address. Ordinary
functions and class methods pass these `@repr(C)` arguments by the same
aggregate-value ABI. This rule does not turn legacy compiler inline-data types
into foreign ABI records, and a copied span still borrows its original storage.

Prebuilt packages using these aggregate method arguments require
`seen-layout-abi-v3`. Rebuild packages with an earlier layout identity; their
method calling conventions are incompatible. Package consumption verifies both
the object-manifest SHA-256 and each referenced object's SHA-256 before linking.

`inference.span.packedGet` checks untrusted packed-view geometry and returns an
owned Option. `unsafePackedGet` returns a byte without allocating; its caller
must first prove the data owner remains alive, the index and bit multiplication
are in range, the bit width is 2..8, and every accessed byte is covered. The
bulk SIMD unpacker proves the full buffer range before using that primitive.
