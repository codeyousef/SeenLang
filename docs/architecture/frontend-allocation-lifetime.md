# GPU frontend allocation lifetime

`lowerGpuSource` is the owning source-to-IR boundary. Its frontend result and AST
are borrowed from an exclusive `OwnedFrontend` session. GPU lowering clones the
data that survives in the returned IR or diagnostics, then releases the session.
Callers release that independent result through its existing ownership API.

The Seen allocation owner records allocator provenance, addresses and byte sizes
in a fixed open-addressed table. It permits at most 262,144 live records and
256 MiB of temporary allocations. Exceeding either limit stops with
`E_GPU_FRONTEND_LIMIT`. Tombstones permit repeated allocation/free cycles without
growing metadata. Capture is paused during lowering so independent IR does not
enter the temporary owner. Notifications remain attached while paused to account
for explicit frees or reallocations of captured storage.

## What may outlive release

`OwnedFrontend.result` and `OwnedGpuCli.result` are borrows of their owner:
`release()` consumes the owner, so the checker rejects any AST node, array,
map or parse result read from `result` that is used after it
(`E_BORROW_CONFLICT`; fixtures `owner_node_escape.seen`,
`owner_cli_escape.seen`).

A `String` read from `result` copies implicitly, so the checker cannot tie it
to the owner. The runtime therefore reports counted String blocks to the
owner as kind 3, and the owner seals the session when the frontend (or CLI
parse) returns: every recorded String gets the non-owning view header
(`SEEN_RC_HEADER_VIEW`). Drops leave a view alone, and every consumer that
keeps one (binding, return, field, element, entry, owning parameter, global)
takes an owned copy of its own, so nothing that outlives `release()` shares
storage it frees. Frontend reference counts need not be exact: the owner,
not the session's drops, frees each sealed String exactly once.
`owner_string_escape_contract.seen` keeps frontend and CLI Strings in each of
those holders past release under ASan and requires the exact allocation
baseline after they drop.

`release()` seals any String still unsealed, detaches, frees every
non-String record, then every String record: a recorded map releasing its
entries finds sealed views and leaves them to the second pass.

The raw `FrontendAllocationOwner` frees every captured allocation whatever
still holds it, so `attach`, `seal`, `detach`, `release` and the table
mutators are `@unsafe` (`owner_raw_capture.seen`); `runOwnedFrontendCompat`
and `parseOwnedGpuArtifactCli` are the safe entry points.

The runtime-v15 release retains the runtime-v14 callback ABI, which only reports
allocation, reallocation and release events. Registration is exclusive and local
to the calling thread; callbacks
cannot recursively observe their own storage. Seen decides retention, lookup,
limits, allocator selection and final cleanup. Metadata is allocated before
registration and released after removing the observer. Aligned, pool, budgeted
and unbudgeted allocations retain their original release convention.

Runtime-v15 additionally requires `seen_deterministic_argument_view` and
`seen_deterministic_environment_view`. These allocation-free reads borrow the
immutable process-start snapshot for the process lifetime; callers must not
modify or free the returned strings. They never read later ambient mutations.
Newly compiled standard-library deterministic contexts require both symbols and
cannot use runtime-v14. The native boundary adds no context, grant or fallback
policy; those decisions remain in Seen. Frozen bootstrap manifests retain the
compatibility identity of their historical artifacts.

`parseOwnedGpuArtifactCli` applies the same owner to GPU option parsing, including
inline-value copies and error construction. Its `OwnedGpuCli` result borrows argv
and exposes an immutable parsed view until release. It detaches notifications
after parsing so a source-frontend owner can run independently. Captured storage
must not be individually freed or reallocated while detached; its Strings are
sealed before it detaches, so a String kept from the snapshot is an owned copy
and the parse result itself is a borrow. Releasing the snapshot frees its recorded storage
and metadata without disturbing another observer.

Parser UI registries and recovery counters are swapped for private session
scratch, then restored before releasing captured storage. Sessions are serial:
the legacy parser has global state and is not safe for concurrent frontend
sessions. AST views must not escape session release. CPU compiler frontend
lifetimes remain governed by their existing compilation scope.
Parser recovery makes the owned result unsuccessful even when the legacy
frontend leaves its success flag set. Source-to-IR lowering rejects that partial
tree with `E_GPU_SOURCE` and releases the same temporary owner.

The frontend ownership contract repeats successful and rejected source lowering,
checks surviving IR after frontend cleanup, and requires exact allocation
baselines. The allocation owner contract grows all four native hash-map storage
shapes, verifies lookups and tombstone replacement, and requires the same baseline
after releasing each session. Both run in fast, ThinLTO, UBSan and ASan profiles;
ASan retains leak detection.
