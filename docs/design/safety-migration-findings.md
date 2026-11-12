# Memory-safety migration findings (internal, FEL-3128)

Rules, checker gaps and compiler bugs found while migrating the standard
library foundation (`core`, `collections`, `str`, `memory`, `sync`,
`ownership.seen`, `error.seen`). Each entry names the place, the pattern, what
happens today and what the design or implementation should allow. "Verified"
means reproduced with the compiler built from `safety/stdlib` 701c50ee
(ownership checker and local type resolution of `safety/ownership`, shared
kernel 66c4d986) unless another tool is named. Probes are in
`.seen/agent-tools/stdlib/t/` on this branch.

## Blockers (a module cannot leave the list with identical behaviour)

### F1. No way to move a value out of a place that stays valid

Pattern: `Option.Replace` (`core/option.seen:61`), `Result.unwrap`/`expect`/
`unwrapErr`/`unwrapOr`/`swap` (`core/result.seen:55-95`), `Vec.pop`/`get`
(`collections/vec.seen:84-97`), `VecDeque` front/back accessors
(`collections/vecdeque.seen:114-152`), `BTreeMap.remove` (`btree_map.seen:78-106`).

Today: every one returns an element or field of a borrowed receiver, which
is `E_OWNERSHIP_MOVE_FROM_PLACE`. The design's answer (O6) is `take()`,
`replace(ref slot, own new)`, `swap(ref a, ref b)`, `pop`, `remove`. Only the
built-in `Array.pop/remove` exist; the others do not, and `unsafe { }` does
not relax moves, so the standard library cannot implement them either.
Design 3.10 lists `alias(x)` for this; it is not implemented.

Behaviour constraint: `Result.unwrap` cannot simply become "consume the
receiver and `pop()` the payload", because still-unmigrated compiler code
unwraps the same `Result` twice (a heuristic scan finds 343 functions in
`compiler_seen/src` and `seen_std/src` that call `.unwrap()`/`.expect()` on
one name more than once, for example `bootstrap/verifier.seen:85`,
`codegen/gpu_artifact.seen:20`).

Should allow: compiler-provided `take`, `replace` and `swap` intrinsics
(design O6), available in safe code; `Result.unwrap` declared as consuming
its receiver (the checker already models built-in `Result.unwrap` that way,
`ownership_checker.seen:645-648`) and switched to `pop()` once the compiler
itself is migrated.

### F2. Two owned fields cannot be moved out of one owned value

`core/error.seen` `typedSeenError(spec)` builds a `SeenError` from
`spec.operation` and `spec.message`. Verified (probe `p5.seen`):

```seen
fun convert(move spec: Spec) r: Pair { return Pair{ x: spec.a, y: spec.b } }
// E_OWNERSHIP_USE_AFTER_MOVE: 'spec' is used after it was moved
fun convert2(move spec: Spec) r: Pair { let a = spec.a; let b = spec.b; return Pair{ x: a, y: b } }
// E_OWNERSHIP_MOVE_FROM_PLACE twice: 'a' and 'b' are borrows
```

O7 consumes the whole local at the first field move, and O5 makes `let a =
spec.a` a borrow, so the mitigation in design section 5 ("bind the other
fields first") does not work. Rust accepts both forms (partial moves). The
migration copies the strings instead (`errorStringCopy`). Should allow:
moving several distinct fields of an owner local whose class has no user
`drop` (each field path moves once; the local is consumed when the first one
moves), or a destructuring `let`.

### F3. `.clone()` is not lowered by code generation

Verified (probe `p6.seen`): `String.clone()` compiles and returns the text
`"0"` (on a literal, a concatenation and a field alike); `Array.clone()` and a
class `.clone()` fail to link (`undefined symbol: Array_clone`,
`Item_clone`). Every checker message suggests `.clone()`. Until this is fixed
a migration that follows the fix-it silently corrupts strings. The migration
uses `errorStringCopy` (`core/error.seen`, a `substring(0, length)` copy) and
an explicit element loop for `SecretBytes.reveal`. Should: lower
`String.clone()` to `seen_string_clone_owned`, Array and class clone to a
generated shallow-or-deep copy (deep for owned element types), or make the
checker stop suggesting `.clone()` for types without one.

### F4. `String` as an owned type makes every "return the input" path a move

`str/string.seen` (all 19 of its `E_OWNERSHIP_MOVE_FROM_PLACE`): `trim`,
`trimStart`, `trimEnd`, `removePrefix`, `removeSuffix`, `ensurePrefix`,
`ensureSuffix`, `padStart`, `padEnd`, `replaceAll`, `join` (single part),
`StringBuilder.append` (stores its argument), `StringBuilder.toString` (one
part), `copyParts`, `mergeAdjacent`. Today's alternatives are a consuming
`move text` (callers lose their string) or a copy on the fast path
(an allocation on every no-op `trim`, inside the unmigrated compiler that
runs these bodies). The owner has decided strings copy implicitly with a
shared buffer; with that rule all of these pass unchanged. `str/string.seen`
therefore stays on the list until the checker implements it. The `move`
words added on `String` parameters elsewhere (report, "annotations inference
should remove") exist only because of this.

### F5. Shallow-release idiom after aliasing out the payload

`Result.releaseContainer()` (`core/result.seen:49-53`) frees the two storage
arrays after `unwrap()` aliased the payload out; callers do
`let e = r.unwrapErr(); r.releaseContainer()` (`sync/atomic.seen:112,206`,
`compiler_seen/src/codegen/gpu/*_emitter.seen`). Under the rules,
`this.okStorage.free()` is `E_DROP_NOT_OWNER` even with an owned receiver,
and the checker treats `unwrapErr` as consuming, so the second call is
`E_OWNERSHIP_USE_AFTER_MOVE`. With automatic drop the idiom is unnecessary
(drop the consumed `Result`), but until drop mode is on, deleting the call
leaks the container. Blocks `core/result.seen` and `sync/atomic.seen`.

Decision (coordinator, 2026-11-12): delete the idiom now and accept the
interim leak. **Tried and not committed**, for two measured reasons:

1. The leak is observable. Deleting the 822 calls (73 modules) makes tests
   that assert allocation baselines fail: `seen_std/tests/async/async-002e.seen`
   ("stream/process/DNS lifecycle leaked allocations"),
   `tests/cross_platform_asynchronous_i_o/completion_contract.seen` (IO-002A
   "deterministic cleanup live-allocation baseline") and
   `diagnostics_contract.seen` ("completion I/O contract failed"). These run
   in the acceptance lanes, so the deletion is a regression there until drop
   mode is on.
2. Removing the calls does not by itself unblock the modules: after it, the
   survey with the merged `safety/ownership` checker found only 4 more
   passing modules (`io/iocp_file`, `simd/arm_kernels`,
   `compute/vulkan_queue`, `compute/vulkan_timeline`); the rest are blocked
   by F18.

`core/result.seen` cannot switch `unwrap` and friends to the consuming
`pop()` form either: unmigrated callers unwrap the same `Result` twice
(`seen_std/tests/error/err_001d_error_policy.seen:18-20` and about 20 more
stdlib and regression tests abort with "called unwrap() on Err result").
Those call sites are use-after-move under the rules and get fixed when they
migrate; `core/result.seen` goes last.

**Leak-free alternative, ready except for one checker gap.** A consuming
accessor pair on `Result`, written in the still-listed module:

```seen
@receiver_convention(own)
fun intoOk() r: T {          // let v = r.unwrap(); r.releaseContainer()
    if not this.isOk or this.okStorage.length() == 0 {
        abort("called unwrap() on Err result")
    }
    let value = this.okStorage.pop()
    this.releaseContainer()
    return value
}
// intoErr() likewise; releaseContainer() itself gets @receiver_convention(own)
```

It frees exactly what the old pair freed, passes the frozen seed, and a
script converted 470 of the 822 call sites
(`let x = r.unwrap(); r.releaseContainer()` -> `let x = r.intoOk()`, the
`unwrapErr` and `.free()` variants likewise); the other 352 discard a
`Result<Unit>`/`Result<Bool>` and become a consuming `releaseContainer()`.
Blocked because local type resolution resolves the payload type of
`unwrap`/`unwrapErr` by name only (`local_types.seen`, the special case for
`unwrap`/`expect`/`unwrapOr`/`getOrElse`/`unwrapErr`), so every
`let error = r.intoErr()` is `E_OWNERSHIP_TYPE_UNRESOLVED`. Resolving a
generic class method's declared return type with the receiver's type
arguments (F9 family, ownership engineer) unblocks it; nothing else is
needed. The decorator is required while `core/result.seen` is listed
(inference does not look into listed bodies).

### F20. `Result.intoOk()`/`intoErr()` miscompile as library methods

With safety/ownership fb63994a the checker accepts the consuming pair
(the 470 converted call sites resolve and pass), but the generated code is
wrong at run time. Written either with `pop()` or as exactly the old pair
(`let v = this.unwrap(); this.releaseContainer(); return v`), programs using
it crash: "double free or corruption" or "free(): invalid size"
(`seen_std/tests/async/async-002b,002d,002f.seen`,
`tests/inference_simd/arm_dot_contract.seen`), "seen_result_release_boxed_aggregate:
invalid payload" (`qwen_prerequisites.seen`), SIGSEGV
(`fs_001_contract.seen`, the IO-002A completion and diagnostics contracts),
and an optimizer IR type error (`'%19' defined with type 'i64' but expected
'%SeenString'`, `compute/vulkan_pipeline_artifact.seen` through
`cpu_contract.seen`). `Result` payload handling is special-cased at call
sites (boxed aggregate payloads, the runtime release helper), and that
lowering does not happen inside a generic method of `Result`. The inline pair
at the call site works; the same pair moved into a method does not. Needs
codegen support (drop/values engineer): lower `intoOk`/`intoErr` like the
call-site pair, or make generic `Result` methods use the same payload
convention. Until then the conversion stays uncommitted (script and
`Result` version are in this worktree's `.seen/agent-tools/stdlib/`).

### F19. A convention word on a generic parameter breaks generic inference in codegen

`fun Ok<T, E>(move value: T)` makes every inferred call `Ok(x)` fail in
code generation: `E_GENERIC_AGGREGATE cannot prove inferred generic function
arguments: seen_std.src.core.result::Ok` (compiling
`seen_std/tests/json_builder_basic.seen`, from `io/file.seen`). The
convention prefix (`move:T`) reaches the generic-argument inference as part
of the type. Belongs to the drop/codegen owner (the same family as F12, where
`own:`/`ref:` prefixes are not stripped).

### F17. The frozen seed does not know `take`, `replace` or `swap`

`replace(this.value, value)` in `core/option.seen` fails the seed with
`E009: unresolved function 'replace'`. Every module the compiler imports is
compiled by the seed in the full tier, so those modules cannot use the F1
intrinsics until the seed refresh (ergonomics 10.4). `core/option.seen`
stays listed for this reason (`Option.Replace`).

### F6. Lookups that return a stored value inside `Option`/`Result`

`BTreeMap.get(key) r: Option<V>` returns `Some(this.entries.get(i).value)`;
`HashMap`, `Map`, `StringHashMap`, `HashSet`, `list_utils.getOrDefault` do the
same. A borrow cannot be stored in an `Option` (B2), `V` is generic so there
is no copy, and the B4 form `r: borrow V?` is a different (native nullable)
return type, i.e. an API change. B4 also forbids
`getOrDefault(key, default) r: borrow V` returning either a receiver place or
the borrowed `default` (Rust accepts it with one lifetime on both). Should
allow: borrowed optional results of library `Option<T>` (or migrate the
library maps to `T?`), and B4 results tied to the receiver and named borrowed
parameters together.

### F7. Containers built on "logical length plus aliasing"

`Vec` keeps elements past `length` after `pop`/`clear`
(`collections/vec.seen:84-108`), copies elements into a new array on growth
(`tryReserve`, `:132-138`) and in `toArray`; `BTreeMap` shifts with
`set(i, get(i - 1))` (`btree_map.seen:174-193`); `HashMap` aliases its
vectors into `var` locals and writes them back (`hash_map.seen:78-108`).
Every pattern duplicates an owned element. They are fixable (swap-based
shifting, `data.length() == length`, mutating through the field place), but
each needs either `Vec.swap` or F1's `take`, and `Vec`'s accessors need F1 or
F6. Not done: the behaviour change in unmigrated callers could not be
excluded.

### F15. A secret cannot be revealed without copying it

`SecretBytes.reveal` and `SecretString.reveal` (`core/secret.seen:55-73`,
`:95-113`) return `Ok(this.material)`: the caller receives the secret's own
storage, which `clear()` later wipes in place. The ownership checker rejects
this (`this.material` is a field of a borrowed receiver). The owner requires
that a secret is never duplicated into memory `clear()` cannot wipe, so a
copy is not acceptable. The right shapes are a borrowed result (a read-only
view valid until the next mutation of the secret) or a callback
`reveal { bytes -> ... }`. Neither is expressible today: a borrow cannot be
returned inside `Result` (B2), `r: borrow T` cannot be spelled in a
seed-compiled module (F11), and closures that capture do not lower. Both
`core.secret` and the `secret` surface stay on the list until a borrowed
`Result`/nullable return (or capturing closures) exist.

### F21. Inference gaps measured on the remaining standard library

Measurement only (nothing committed): with `move` added automatically to
every borrowed parameter the checker flags, on the 148 still-listed modules,
the 312 borrowed-parameter violations split as follows. These are the cases
convention inference (ergonomics E1) must cover so that no explicit word is
written.

| Gap | Sites |
|---|---|
| parameter stored into a new object literal (constructor-like) | 162 |
| parameter passed to a consuming call (`push`, `insert`, `Ok`, `Err`, `Some`, an `own` parameter) | 73 |
| parameter stored into a field or element of an existing object | 47 |
| parameter returned | 30 |

By parameter type: 109 non-String, non-generic (inference), 149 `String`
(implicit string copies, F4), 39 bare generic `T` (inference, and F19 for
codegen). Adding the 109 words unblocked only `core/option.seen` (and
`collections/pool.seen`, left to the links engineer): every other module is
also blocked by F18, F20 or F4.

## Checker and compiler issues found on the way

### F8. Built-in `Array.get(i)` result is treated as an owner (soundness hole)

Verified with the ownership driver of `safety/ownership`:

```seen
let items = Array<Item>()
items.push(Item{ w: 1 })
let a = items.get(0)      // accepted as a fresh owner
let n = keep(a)           // keep(move i: Item) frees it
let b = items[0]          // the array still holds the freed Item
```

No diagnostic. `items[0]` in the same position is correctly a borrow.
`get` should classify like indexing (a borrow of the element), as
`pop`/`remove` classify as moves. Owner: local types / ownership checker.

### F9. Local type resolution misses cross-module static constructors

`let builder = StringBuilder.new()` in `str/escape.seen`,
`collections/std_string.seen`, `collections/string_buffer.seen` (and inside
`str/string.seen` itself) is `E_OWNERSHIP_TYPE_UNRESOLVED`. Migrated code
adds `: StringBuilder`; inference should remove it.

### F10. Generic extension functions need `fun <T>`

`fun Option<T>.expect(...)` (`core/prelude.seen:20,27`) reports
`E_TYPE_UNKNOWN: unknown type 'T'` once the module is checked. The fix
`fun <T> Option<T>.expect` passes the current compiler but the frozen seed
parses it as a function named `<` (`E_DECL_DUPLICATE` on the second one), so
the spelling may only be used in modules the compiler does not import
(`core.prelude` is not imported). `collections/list_utils.seen` already uses
it.

### F11. Receiver and borrowed-return conventions cannot be spelled in seed-compiled modules

`fun m(ref this)` and `r: borrow T` are rejected by the frozen seed. The
parser on safety/parser represents them as internal decorators
`@receiver_convention(...)` and `@return_convention(...)`; writing those by
hand is accepted by the seed and by today's compiler (probe `p4.seen`, both
compile and run correctly) and is read by the ownership checker and the reference check.
Not used in the committed migration (the owner requires inferred receiver
conventions); recorded because a module that the reference check rejects for
a missing `ref this` before inference lands has no other spelling.

### F12. `own:` and `ref:` parameters still miscompile on this branch

`fun add(own t: String, ref u: Array<Int>)` fails in the optimizer
(`'%11' defined with type '%SeenString' but expected 'ptr'`, probe `p4.seen`
before its edit). The migration uses `move` everywhere; safety/drop
3c37d28d fixes the codegen.

### F13. The safety-mode contract's `--help` test can fail on a clean build

`tests/misc_root_tests/seen_safety_mode_contract.sh:112-116` greps the
`--help` output for `safety`; in this branch's quick-build acceptance it
failed although `seen --help` run by hand contains neither word. The work
directory is `$SEEN_ARTIFACT_ROOT/safety-mode.XXXXXX`, so any path echoed by
the attested runner matches. Belongs to the foundation owner; not changed
here.

### F14. Merge risk with safety/unsafe

`safety/unsafe` commit 97b1ce15 re-indented whole bodies of
`memory/*.seen`, `sync/{atomic,channel,contracts,mutex}.seen` and
`collections/byte_buffer.seen` (wrapping them in `unsafe { }`). This branch
changes single signature lines in `memory/mapped_file.seen` and
`sync/contracts.seen`; expect small conflicts there when the two merge.

## What blocks the remaining standard-library directories

Surveyed module by module with all rules (helper `survey.sh`). Dominant
causes, in order:

- F5 (`x.unwrap(); x.releaseContainer()` and other `.free()` on fields and
  elements): almost every remaining module of `io` (completion_queue,
  linux_uring, windows_iocp, worker_queue, macos_*), `async` (23 modules),
  `compute` (42 modules), `crypto/sha256`, `crypto/md5`, `json` (builder,
  parser, value, canonical, float_format), `formats/safetensors`,
  `determinism/context`, `fs/file`, `fs/operations`. These are the
  `E_OWNERSHIP_USE_AFTER_MOVE` and `E_DROP_NOT_OWNER` counts in the report.
  They become migratable when automatic drop lands (delete the shallow
  release) or when `Result` gets a consuming accessor that frees its own
  storage.
- F4 (strings): `str/string`, `env/env` (`getOrDefault` returns its default),
  `process/process` (`result.output`), `time/time` and `ffi/cinterop`
  (string error builders), most `framework` modules, `platform/linux/*`
  window/audio wrappers that store names.
- F1/F6 (stored generic values returned): `uww/mod` (returns `this.rng`),
  `collections` maps, `inference/span`, `simd/ir_types`,
  `simd/dispatch_plan`.
- Unrelated pre-existing errors: `net/poll` and `net/tcp` (`E009`
  unresolved `__Poll*` intrinsics), `scripting/lua`, `input/*`,
  `platform/windows/*` (`E_TYPE_UNKNOWN`), `graphics/renderer`
  (`E_TYPE_ARITY`). They fail `seen check` on their own once local type
  resolution runs.

### F16. Local type resolution does not know SIMD constructor builtins

`var sums = f32x4(...)` and `let mask = mask4(...)` are
`E_OWNERSHIP_TYPE_UNRESOLVED` (`simd/arm_blocks.seen:6`,
`x86_blocks.seen:10,23,37,55`, `memory_operations.seen:144,149,154`). The
migration adds the type; inference should remove it. Same family as F9.

## Structures for the links engineer

Shared-reference designs that need `Link<T>` or a pool, not ownership fixes:
`collections/linked_list.seen`, `collections/pool.seen` (not touched, being
rebuilt), `sync/arc.seen` (`Arc.clone` stores `this.state` in a second `Arc`,
`arc.seen:78`), `sync/channel.seen` (`slot.unwrap()` on a borrowed slot,
`channel.seen:237`), `sync/mutex.seen` (`MutexGuard`, `RwLockReadGuard` and
`RwLockWriteGuard` store the borrowed lock `this` in a field,
`mutex.seen:105,281,315`; a guard needs a `Link` to its lock, a `@view` type,
or a scoped `withLock { }` API; the other 9 sites are F1 accessors and stored
`value` parameters).
