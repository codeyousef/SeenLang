# Concurrency

Seen provides bounded structured async, compiler-proven task transfer,
parallel loops, and synchronized shared ownership. Concurrency APIs require
explicit limits, ownership, cancellation, deadlines, and shutdown.

## Structured async

Import `async.mod`. Create finite limits, a deterministic executor, and a
scope-owned cancellation root. The scope owns its executor after construction:

```seen
let limits = AsyncLimits.bounded(16, 16, 8, 8, 1024)
let executor = DeterministicExecutor<Int>.create(limits).unwrap()
let scope = Scope<Int>.create(executor, CancellationSource.root(1))
let handle = scope.spawn(42, 0).unwrap()
scope.runUntilIdle()
let answer = scope.join(handle, joinContext()).unwrap()
scope.close()
```

`joinContext()` stands for an application helper that builds an
`AsyncOperationContext` with a deadline, limits, and a fallback policy.
`seen_std/tests/async/async-001d.seen` shows a complete one.

The ready queue is wake-driven and bounded. It coalesces duplicate wakes and
does not scan dormant tasks. Cancellation propagates once through its bounded
tree. Joins are typed and exactly once; stale or consumed handles fail with a
stable `async.*` error. `selectTaskId` and `raceTaskId` choose the lowest ready
task ID, and fan-out refuses work beyond its declared bound.

`@async` and `await` remain compiler syntax for coroutine lowering, but the
removed poll-all coordinator is not a public scheduling fallback. Production
coordination uses `async.mod` and explicit wake events.

## Parallel for

`parallel_for` uses bounded worker ranges and a compiler-generated typed capture
environment:

```seen
parallel_for i in 0..1000 {
    independent_work(i)
}
```

Captures are immutable, parent-owned `Share` borrows and remain alive until
every worker joins. Mutable outer-local captures are rejected unless the
compiler proves synchronized or disjoint mutation. Values moved into owned
task state must satisfy `Send`. Worker errors are selected by the lowest
failing iteration and sibling work is joined.

Each thread has its own copy of a mutable global of an ordinary type, so a
worker cannot change the copy the rest of the program reads. Naming such a
global in the body is `E_CAPTURE_MUTABLE`, and calling a function that writes
one, directly or through further calls in any module, is
`E_TASK_GLOBAL_WRITE`:

```seen
var hits: Int = 0
fun record(i: Int) r: Int { hits = hits + 1; return i }

parallel_for i in 0..1000 {
    record(i)          // E_TASK_GLOBAL_WRITE: the write is lost
}
```

Combine worker results through a synchronised global (`AtomicInt`, `Mutex`,
`AsyncIntReduction`) or return them and combine after the loop. A function
that keeps deliberate per-thread state writes it inside `unsafe { }`.

A call whose effects the checker cannot work out (a call through a function
value, or into code that calls one) is `E_TASK_GLOBAL_WRITE` when the program
has any code, in any module, that writes such a global outside `unsafe`:
that code could be what the call runs. Programs without such writes are not
affected. Executor tasks run on worker threads too: a closure stored in a
field of a `@send` or `@share` class is checked like a `parallel_for` body,
including writes it makes itself, and a named function stored there by its
effects.

## Synchronization

Import `sync.mod` for checked `Arc<T>`, atomics, bounded channels, scoped mutex
and reader/writer guards, poisoning, and lock-order diagnostics. Native Seen
owns capacity, cancellation, deadlines, ownership, and scheduling policy; only
the ledgered OS synchronization adapter crosses the native boundary.

See [Structured async](api-reference/async.md), [Synchronization](api-reference/sync.md),
and [Memory model](memory-model.md).
