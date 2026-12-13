# Seen Memory Safety Model

Status: design proposal for FEL-3117 (ownership by default), FEL-3118
(automatic drop), FEL-3119 (borrow rules without lifetime annotations) and
FEL-3120 (regions). Nothing in this document is implemented yet. Every
statement about the current compiler cites a file and line that was read while
writing it; cost figures are instruction counts derived from the design, not
measurements.

## 0. Summary

**Model: owned trees, scoped borrows, checked links, free-aliasing regions.**

Aliasing is only dangerous because something can be freed, moved or resized
while an alias exists. Seen therefore offers exactly three ways to hold an
object, and each removes the danger differently:

| Tier | How you hold it | Who frees | Aliases | Checked |
|---|---|---|---|---|
| Owned | `let`/`var`/field/element of type `T` | the single owner, automatically | none (moves) | compile time |
| Borrowed | `borrow`/`ref` parameter, `let x = place`, `ref x = place` | nobody (owner outlives it) | shared XOR exclusive, cannot escape its scope | compile time |
| Linked | `Link<T>` to a `@linkable` object | its owner | any number, copyable, storable | one generation compare at use |
| Region-bound | anything allocated inside `region { }` | the region, in bulk | unrestricted | compile time (escape only) |

Borrows are second-class (Hylo, Swift `inout`/`borrowing`, Mojo): they can be
passed down and bound locally but never stored, so no lifetime variable ever
needs a name. The one thing second-class borrows cannot express, long-lived
cross references, is covered by `Link<T>` (generational references as in Vale)
and by regions. The programmer never writes a lifetime.

Measured against the owner's five objectives:

1. Every safe-Rust rejection in section 3 is rejected, at compile time for
   owned and borrowed values. `Link` moves staleness to a deterministic runtime
   check; the comparable Rust (`Weak::upgrade`, `slotmap`, `RefCell`) is also
   runtime-checked.
2. Graphs, parent pointers, doubly linked lists, two mutable elements of one
   array and callbacks over mutable state compile as written (section 2).
3. No lifetime syntax exists.
4. Owned and borrowed tiers add no runtime work beyond a null test at drops the
   optimizer cannot resolve. `Link` costs one load and compare per use.
5. Checking is one intraprocedural pass per function over signatures only: no
   lifetime inference, no whole-program analysis.

## 1. The current compiler (what we build on)

- **Move checker.** `semanticBindingIsMoveOnly` restricts tracking to `@move`,
  `@c_resource` and Send-not-Share classes
  (`typechecker/lexical_semantic.seen:719-738`). Only simple variable names are
  tracked (`semanticSimpleVariableName`, `:679-685`; `semanticConsumeSimpleMove`,
  `:757-764`). State lives in `ScopedBindings.moveStates` with values
  0 available, 1 moved, 2 possibly moved (`typechecker/semantic_registry.seen:1488-1548`).
  Errors are `E_OWNERSHIP_USE_AFTER_MOVE` and `E_OWNERSHIP_POSSIBLY_MOVED`
  (`lexical_semantic.seen:747-753`).
- **Gaps in that checker.** A `while` body is checked once with the pre-loop
  state, so a move in iteration *k* is not seen by a textually earlier use in
  iteration *k+1* (`lexical_semantic.seen:1307-1316`). `for` bodies do not merge
  move states at all (`:1317-1331`). `when` arms are skipped (`:951-960`).
  Closure parameters and many locals have identity `Unknown`
  (`:939-940`, `:1259-1264`), which the move test treats as "not move-only"
  (`:723`).
- **Parameter conventions.** The parser accepts `move`, `borrow`, `ref`, `own`
  (`parser/real_parser.seen:2827-2840`); they are recorded per parameter
  (`lexical_semantic.seen:470-481`, `semantic_registry.seen:633-701`). An
  unannotated parameter currently *consumes* a move-only argument
  (`lexical_semantic.seen:787-789`). `inout`, documented in
  `docs/memory-model.md`, is not in that parser list.
- **No reference check.** The lifecycle prover explicitly defers borrow and
  `ref` fields to a later reference check
  (`semantic_registry.seen:1107-1111`).
- **Lifecycle properties exist.** `Copy`, `Equatable`, `Drop`, `Send`, `Share`
  are derived structurally per declaration
  (`semantic_registry.seen:104-111`, `:1215-1260`). `Send`/`Share` and
  `parallel_for` capture checks are real (`lexical_semantic.seen:1154-1217`).
- **Drop.** Scope-exit cleanup exists only for `@c_resource`, implemented as
  "load slot, skip if zero, call destructor"
  (`codegen/ir_autofree_state.seen:11-61`,
  `codegen/ir_function_entry_exit.seen:53-99`) and wired into returns with the
  returned binding skipped (`codegen/ir_return_statement_driver.seen:171-222`).
  `emitAutoFreeLocalsState` (`ir_autofree_state.seen:63-87`) is imported by
  `main_compiler.seen:263` and has no other reference in `compiler_seen/src`.
  Everything else is manual `.free()` (`codegen/ir_method_call_plan.seen:243`).
- **Allocation.** Class instances are `seen_pool_alloc` (size <= 80) or
  `seen_checked_malloc`, zero-filled, and handled as `i64`
  (`codegen/ir_class_constructor_gen.seen:28-46`). Freed pool slots go straight
  back on a freelist (`seen_runtime/seen_runtime.c:278-295`), so a dangling
  handle silently reads a recycled object.
- **Regions.** `region {}` lowers to create/push, the body, pop/destroy
  (`codegen/ir_stmt_gen.seen:263-292`, `codegen/ir_stmt_driver.seen:154-163`);
  no allocation inside is routed to the region. `RegionChecker`
  (`typechecker/region_checker.seen:15`) is referenced nowhere else.
  `seen_runtime/seen_region.c:412-505` has generation-checked handles backed by
  a global table with a linear free-slot scan (`:427-434`).
- **A defect to delete.** Every `borrow` parameter emits
  `__seen_region_alloc_handle(ptr region, ptr arg)`
  (`codegen/ir_function_param_meta.seen:180-190`, `:326-329`), declared as
  returning `i64` (`codegen/ir_decl_runtime_memory.seen:27`). The C function
  takes `(SeenRegion*, int64_t size)` and returns a three-field struct
  (`seen_runtime/seen_region.h:58-62`, `:128`). The call allocates a block sized
  by a pointer value and discards the result. Work item R1 removes it.
- **Closures** only lower when they capture nothing
  (`docs/known-limitations.md:89-91`), so capture rules are free to design.
- **Pipeline constraints.** The semantic check can run in a forked worker per
  module (`main_compiler.seen:8296-8311`), so the checker cannot hand an
  annotated AST to codegen. `[project] edition` is documented
  (`docs/project-config.md:42`) but no file under `compiler_seen/src` reads it.
  Modules are already mapped to their owning manifest
  (`main_compiler.seen:8073-8101`).
- **Scale of legacy code.** `.free()` appears 280 times in `compiler_seen/src`
  and 559 times in `seen_std/src`. The stdlib linked list stores the same node
  in `prev` and `next` owner fields (`seen_std/src/collections/linked_list.seen:8-12`).

## 2. Evaluation of borrow models

| Model | Annotations | Accepts graphs / back-pointers | Runtime cost | Fit for Seen | Verdict |
|---|---|---|---|---|---|
| Rust lifetimes, full elision + inference | none written, but inferred lifetimes appear in errors and in public signatures | no: still rejects cycles and parent pointers | zero | needs region inference over a typed IR; Seen's semantic pass leaves locals `Unknown` (`lexical_semantic.seen:1259-1264`); signature inference from bodies breaks separate checking and the declaration-hash cache | rejected: most work, fails objective 2 |
| Mutable value semantics (Hylo, Swift structs) | none | no references at all; graphs become index tables | zero | Seen classes are heap handles with reference identity (`ir_class_constructor_gen.seen:28-46`); the 62K-line compiler depends on it | rejected as the whole model; its parameter conventions are adopted |
| Second-class borrows (Hylo, Swift `inout`, Mojo) | conventions only (`borrow`, `ref`, `own`), already parsed | trees only | zero | intraprocedural, signature-driven, no lifetime variables | **adopted for the owned/borrowed tiers** |
| Generational references + regions (Vale) | none | yes | one compare per dereference | runtime already has generations (`seen_region.c:412-505`); classes are already `i64` handles | **adopted for `Link<T>` only**, not for every reference |

Recommendation: second-class borrows as the default, with generational links
as an explicit opt-in type and regions as a zero-cost aliasing zone. Using
generations for every reference (pure Vale) fails objective 4; using only
second-class borrows fails objective 2. The hybrid pays the check only on the
edges that are genuinely non-tree.

## 3. The rules

Terminology. A **place** is a local, parameter, or a field/element path from
one (`a`, `a.b`, `a.b[i]`). An **owner** is a place whose type is not `Copy`
and which holds the value itself. `Copy` is the existing lifecycle property
(`semantic_registry.seen:104-111`): primitives, payload-free enums, SIMD
values, `ptr`, capture-free function values, `Link<T>`, and structs whose
fields are all `Copy`. Everything else, including class instances, `String`,
`Array<T>`, maps and capturing closures, is **owned**.

### 3.1 Ownership and moves (FEL-3117)

- **O1.** Every owned value has exactly one owner at a time.
- **O2. What moves.** Using an owner local or an `own` parameter where
  ownership is required moves it: `let`/`var` initialisation from that name,
  assignment, passing to an `own` parameter, `return`, storing into a field,
  element or literal, and capture by an escaping closure. After a move the name
  is unusable until reassigned (`E_OWNERSHIP_USE_AFTER_MOVE`); if only some
  paths moved it, `E_OWNERSHIP_POSSIBLY_MOVED`. These are the existing codes
  and states, now applied to every owned type.
- **O3. What copies.** `Copy` values copy. Strings copy implicitly using their
  reference counts. Other owned values require an explicit `.clone()`.
- **O4. Parameter conventions.** `borrow` (shared, read-only), `ref`
  (exclusive, mutable), `own` (callee takes ownership). Parameter and receiver
  conventions are inferred from actual use and propagated across calls.
  A method that mutates infers a mutable receiver; one that consumes infers an
  owning receiver. Code does not need convention annotations to pass.
- **O5. Binding a place borrows it.** `let x = a.b[i]` binds a shared borrow
  (3.3); it does not move. `ref x = a.b[i]` binds an exclusive borrow.
  `var x = a.b[i]` asks for an independent owner and is `E_OWNERSHIP_MOVE_FROM_PLACE`
  for owned types, with the fix-its `.clone()`, `ref x =`, or a take operation.
- **O6. Field and element moves.** An owned value can leave a field or element
  only through an operation that leaves the container valid: `take()` on a
  nullable field, `replace(ref slot, own new)`, `swap(ref a, ref b)`,
  `arr.pop()`, `arr.remove(i)`, `arr.swapRemove(i)`.
- **O7. Partial moves.** Moving a field out of an owner (a local, an owned
  parameter or an owned receiver) moves only that field: the other fields
  stay usable, the moved field cannot be used again
  (`E_OWNERSHIP_USE_AFTER_MOVE`, or `E_OWNERSHIP_POSSIBLY_MOVED` when it was
  moved on some paths), and the owner can then only be freed or left to drop,
  never used whole. Freeing or dropping it releases just the fields that are
  left: the moved field's slot is already empty, so nothing is freed twice.
  Field state covers nested paths: after `this.a.b.free()` the other fields
  of `this.a` stay usable, `this.a.free()` releases the rest of `a` once, and
  handing `this.a` on whole is an error. A class with its own `drop` cannot
  have fields moved out of it anywhere but in that `drop`.
- **O7a. Take and restore.** A field path moved out by one expression
  statement and assigned by the very next statement of the same block
  (`this.stack.push(this.cur)` then `this.cur = next`) is
  `replace(ref this.cur, next)` written as two statements: the field may be
  moved out of a borrowed (`ref`) owner, an owner local is not consumed, and
  convention inference asks only `ref` of the owner. The taking statement
  names the path exactly once and nothing overlapping it (not the owner
  whole, not a path inside it); neither statement contains a call without a
  receiver, a closure, `?`, `await`, a conditional or a block
  (`ownershipTakeRestoredPlace`, shared with codegen, which empties the
  field's slot at the move). A live borrow of the field is still a conflict.
- **O8. Control flow.** Loop bodies are checked to a fixed point (two passes
  suffice for a three-state lattice), `break`/`continue`/`return`/`?` edges
  carry state to their targets, and `when` arms merge like `if` branches.
- **O9. Unresolved types.** In a strict module a binding whose type the checker
  cannot resolve is `E_OWNERSHIP_TYPE_UNRESOLVED` ("add a type annotation").
  The checker never guesses `Copy`.

Owned nullable extraction uses `.intoSome()`: it consumes the owning wrapper,
transfers the payload and releases only wrapper storage. Calling it on None
traps. Ordinary `.unwrap()` remains a read-only query. A lookup result that
borrows its payload cannot be consumed this way; move through the original
owner, such as `ownershipTake(holder.value).intoSome()`. Owning wrapper headers
remain non-Copy even for scalar or String payloads. A raw nullable `Link<T>`
uses its direct generational word and retains its Copy behavior.

### 3.2 Automatic drop (FEL-3118)

- **D1. Drop points.** An initialised owner is dropped (a) at the end of its
  lexical scope, (b) when overwritten by assignment, after the right-hand side
  is evaluated, (c) at the end of the statement for an unbound temporary,
  (d) when its container is dropped. Every scope exit edge runs the drops:
  fallthrough, `break`, `continue`, `return`, `?` propagation and `throw`.
  `defer`/`errdefer` blocks run before the drops of the same scope.
- **D2. Drop order.** Locals in reverse declaration order; fields in
  declaration order after the user `drop` body; array elements by ascending
  index; temporaries in reverse creation order.
- **D3. Drop flags are the slot itself.** Owner slots hold an `i64` handle. A
  move stores 0 into the source slot; a drop is `if slot != 0 { glue(slot) }`.
  This is the mechanism `@c_resource` already uses
  (`ir_autofree_state.seen:31-39`). No separate flag is allocated. Because
  slots are non-escaping allocas, LLVM folds the test whenever the move is
  unconditional, leaving a real test only for conditionally moved bindings.
  Inline owned structs (the rare non-handle case) get an `i1` flag alloca.
- **D4. Drop glue.** One `T.__drop(i64)` per owned type, emitted in the
  defining module: user `drop` method if declared, then owned fields, then
  release of the storage. Generic instantiations are `linkonce_odr`. A field
  that owns the same class recursively (`next: Node?`) is released iteratively
  so long chains cannot overflow the stack. A scoped continuation vector keeps
  the parent alive until the recursive field and then its remaining fields
  finish in D2 order. It uses constant call-stack space and O(chain depth)
  temporary metadata, charged to the memory budget after a fixed inline buffer.
  This metadata always lives outside user regions and is released when cleanup
  completes; object pointers are never reversed to encode a continuation.
- **D5. Manual `.free()`.** On an owner local, `.free()` (alias `drop(x)`) is
  an explicit early drop: it moves the binding, so there is no second drop.
  On anything that is not an owner (a borrow, a field path, a `Link`) it is
  `E_DROP_NOT_OWNER`. In legacy modules `.free()` keeps today's meaning.
- **D6. Borrows and links never drop.** Whether a binding is an owner or a
  borrow is decided by a syntactic rule shared by checker and codegen (3.9).
- **D7. Panics.** Bounds, stale-link and allocation-failure aborts terminate
  the process without running drops, as today.

### 3.3 Borrows (FEL-3119)

- **B1. Sources.** A borrow is created by passing a place to a `borrow`/`ref`
  parameter, by `let x = place` or `ref x = place`, by a `for` loop over a
  collection, or by calling a function that returns a borrow (B4).
- **B2. Second-class.** A borrow cannot be stored in a field, element, global
  or literal, cannot be captured by an escaping closure or task, and cannot be
  returned except under B4 (`E_BORROW_ESCAPES`). A borrow therefore never
  outlives the block that created it, and the owner it came from is in an
  enclosing scope or a caller. That is the entire lifetime argument.
- **B3. Liveness.** A borrow binding is live from its creation to its last
  use in its block (to the end of the enclosing loop if created outside and
  used inside it). Seen has only structured control flow, so this is one
  backward walk per function.
- **B4. Returning a borrow.** A function may declare `r: borrow T` or
  `r: ref T`. The callee may only return a place rooted in its receiver, or,
  if it has no receiver, in one of its `borrow`/`ref` parameters
  (`E_BORROW_RETURN_ROOT`). At the call site the result borrows from the
  receiver (or from every `borrow`/`ref` argument), with the result's
  exclusivity. This is Rust's elision rule made the only rule; where Rust
  would need two named lifetimes Seen conservatively ties the result to all
  inputs.
- **B5. Two-phase receivers and arguments.** Arguments are evaluated before
  the receiver's `ref` borrow starts, so `v.push(v.length())` is accepted.
  A `ref` argument's borrow is likewise only reserved (a shared loan) while
  a later argument that yields an independent value is evaluated: a Copy
  value, or a `String` passed to an `own` parameter, built only from reads
  and calls whose arguments are such values. So `report(c, c.line)` is
  accepted, while `report(c, c.bump())`, `take(c, c.items)` and
  `report(c, consume(c.items))` stay `E_BORROW_CONFLICT`.
- **B6. Owners outlive their borrows.** A `var` borrow can be pointed
  elsewhere (`e = local[0]`), so B2 alone does not keep its owner in an
  enclosing scope: the new owner may be declared in a block nested inside
  the borrow's. When that block ends, a `break`/`continue` leaves it, or an
  `if let` that bound the owner ends, every loan on the dropped owner held
  by a binding declared further out must be dead (`E_BORROW_ESCAPES`, Rust's
  E0597). Liveness here treats `e = value` that does not read `e` as the end
  of the old value, so pointing the borrow elsewhere before its next use, on
  every path, is accepted. Hidden owners (a `getOrDefault` default, a `?:`
  fallback) count as owners of their block.

### 3.4 Aliasing: shared XOR exclusive

The checker keeps, per function, the set of live **loans**: `(root, path,
shared|exclusive)`. Two paths overlap when one is a prefix of the other.

- **A1.** Writing, moving, dropping or exclusively borrowing a place while an
  overlapping loan is live is `E_BORROW_CONFLICT`. Reading or sharing while an
  overlapping exclusive loan is live is `E_BORROW_CONFLICT`.
- **A2.** `ref` arguments of one call must not overlap any other argument of
  that call (`E_BORROW_EXCLUSIVE_OVERLAP`).
- **A3.** A write through a shared borrow, a `let` projection or a `borrow`
  receiver is `E_BORROW_IMMUTABLE`.
- **A4. Disjoint elements.** `a[i]` and `a[j]` are different paths when the
  indices are distinct literals or `i` and `i +/- constant`. Otherwise two
  overlapping exclusive element loans compile to a single `i != j` runtime
  check (panic `borrow.overlap`) instead of an error. While any element loan
  is live the array's structure is frozen: `push`, `pop`, `remove`, `clear`
  and reassignment are `E_BORROW_CONFLICT`.
- **A5. No annotations needed** because every loan's extent is a statement
  range inside the current function (B2, B3) and callee effects are fully
  described by the conventions in its signature (O4).

### 3.5 Iterator invalidation

`for x in c` holds a shared loan on `c` for the whole loop; `for ref x in c`
holds an exclusive loan on the elements and freezes the structure. Any
structural mutation of `c` in the body is `E_BORROW_CONFLICT`, reported as
"collection modified while iterated". Index loops hold no loan between
statements and stay legal; each access is bounds-checked
(`codegen/ir_index_access_gen.seen:50-69`). User collections expose iteration
as an internal iterator taking a non-escaping closure, or as an index cursor
(`fun next(borrow this, ref cursor: Int) r: borrow T?`), both of which the
loan rules already cover.

### 3.6 Links: checked, copyable, storable references

- **L1.** A class opts in with `@linkable`. `link(x)` on an owner or borrow of
  a linkable object yields a `Link<T>`, a `Copy` 64-bit value: 48 bits of
  address and a 16-bit generation. `Link<T>?` uses 0 for `null`.
- **L2. Storage.** Linkable objects come from a type-stable link allocator
  whose slots are never returned to the OS and carry an 8-byte header before
  the object: generation (16), shared pin count (15), exclusive bit (1), owner
  index (32). Dropping the object increments the generation; a slot whose
  generation reaches the maximum is retired, so a stale link can never match.
- **L3. Use.** Member access through a link auto-dereferences.
  - Reading or writing a `Copy` field: generation check only. `Copy` fields of
    linkable objects are therefore interior-mutable (like `Cell` fields).
  - Borrowing the object or an owned field for longer than one access (a
    method call, an argument, a `let`/`ref` binding, iteration): the header is
    pinned shared or marked exclusive for that extent and released on every
    exit edge. A conflicting use panics `link.borrowed`.
  - Dropping a pinned or exclusively held object panics `link.borrowed`.
  - A stale link panics `link.stale`. `l.isAlive()` and `if let n = l.get()`
    test without panicking.
- **L4.** Borrows of a linkable object taken through its owner path set the
  same header state when they span a call, so the static and dynamic views
  agree. `noalias` (`ir_function_param_meta.seen:87-88`) is never emitted for
  linkable parameters.
- **L5.** `Link<T>` and `@linkable` objects are neither `Send` nor `Share`
  (`E_LINK_SEND`).
- **L6.** `Pool<T>` in the stdlib is the standard owner for many linkable
  objects: `add(own T) r: Link<T>`, `remove(Link<T>) r: T?`, iteration, O(1)
  via the header's owner index.

### 3.7 Regions and escape analysis (FEL-3120)

- **R1. Routing.** Inside `region { }` every runtime allocation (class
  instances, array buffers, strings) is served from the innermost active
  region. The runtime consults the existing region stack
  (`seen_region.c:376-401`); release functions ignore pointers that lie in an
  active region. Linkable objects are exempt and stay on the link allocator.
- **R2. Region-bound values.** Every owned value created lexically inside the
  region, including results of calls made there, is region-bound. Region-bound
  values are not dropped individually and **may be aliased freely**: nothing
  is freed or relocated until the region ends, so shared mutable graphs inside
  a region are memory-safe without any check.
- **R3. Escape.** A region-bound value may not be assigned to an outer
  variable, field or element, returned, thrown, captured by an escaping
  closure, sent to a task, or passed to an `own` parameter other than a
  constructor/literal or a built-in container method on a region-bound
  receiver (`E_REGION_ESCAPE`). `Copy` values escape freely.
  `promote(v)` deep-clones `v` with allocation switched to the enclosing
  allocator and yields an ordinary owner.
- **R4. Outer state.** Inside a region, outer owned places are available as
  shared borrows only; outer `Copy` variables stay writable.
  `outside { ... }` suspends routing so outer collections can be mutated with
  promoted values (`E_REGION_OUTER_MUTATION` otherwise).
- **R5. Destructors in regions.** A type with a user `drop` may be created
  region-bound. Its destructor runs exactly once at region exit, in reverse
  creation order, and every region destructor runs before the region's memory
  is released, so a destructor may read other objects of the same region. A
  value moved out of the region is still an escape (R2-R4), so nothing is
  dropped twice. `@c_resource` types stay `E_REGION_DROP_TYPE`: an operating
  system resource needs a deterministic release point, so create it in
  `outside { }`. (Rust's bumpalo skips `Drop` and typed_arena holds one type.)

### 3.8 Closures and task captures

- **C1. Non-escaping closures** (passed to a `borrow` function-typed
  parameter, the default) capture by borrow: shared if the body only reads the
  variable, exclusive if it writes. The loans last for the call and take part
  in A1/A2, so two closures writing the same variable cannot be passed to one
  call.
- **C2. Escaping closures** (passed to `own`, stored, or returned) capture by
  move or copy only; capturing a borrow is `E_CLOSURE_ESCAPING_BORROW`.
  Long-lived callbacks reach shared mutable state through a captured `Link`.
- **C3. Tasks** are escaping closures whose captures must be `Send`.
  A function type is `Send`/`Share` only as a field of a declaration that
  requests that property (`@send`/`@share`); every closure stored into such
  a field is checked capture by capture (`E_CAPTURE_SEND`, `E_CAPTURE_SHARE`,
  `E_LINK_SEND`), and a function value whose captures are not visible there
  is rejected. Any other function value is not `Send`, so it cannot satisfy
  a `T: Send` bound.
  `parallel_for` bodies are non-escaping, with the existing `E_CAPTURE_MUTABLE`,
  `E_CAPTURE_SHARE` and `E_CAPTURE_FIELD` rules
  (`lexical_semantic.seen:1171-1207`).
- Lowering (FEL-3165): a non-escaping closure's environment record lives in
  the enclosing frame and holds each capture's address. An escaping closure
  owns a heap record `{ function, drop function, captures }`; captured owners
  move into it (their locals are moved), Copy values and Strings are copied,
  and function-value drop glue calls the record's drop function. A function
  type stays `Copy` for the registry, but function-typed bindings, parameters
  and places follow the owned rules, except a `let` bound to a capture-free
  function, which is a plain copyable code pointer. As a field, a function
  type makes its holder neither `Copy` nor `Value` and needs `Drop`, so an
  inline value holding a closure moves and drops it once. An escaping
  closure copies an immutable inline value (retaining its members) and moves
  an owned inline value. A function-typed global drops the closure it held
  when reassigned. A capturing closure created in a region owns a
  region-allocated record and is a region value (R2).

### 3.9 One syntactic rule shared by checker and codegen

Because checker results cannot reach codegen (section 1), whether a binding
owns is decided from the initialiser alone:

| Initialiser of `let`/`var` | Binding is |
|---|---|
| literal, constructor, call returning `T` | owner |
| name of an owner local or `own` parameter | owner (source moved, slot zeroed) |
| name of a borrow binding or `borrow`/`ref` parameter | borrow |
| field, element or safe-navigation path | borrow (`let`), error O5 (`var`) |
| call returning `borrow T`/`ref T` | borrow |
| `if`/`when` expression | all arms must agree, else `E_BORROW_MIXED_INIT` |

This table lives in one small module used by both sides (work item S).

### 3.10 What `unsafe` permits

Inside `unsafe { }` (already a statement kind, `real_parser.seen:4656-4658`)
and nowhere else in a strict module: dereferencing or doing arithmetic on
`ptr`; calling `extern` and `@unsafe` functions; casts between `ptr` and class
handles and `transmute`; `getUnchecked` on arrays and links; `alias(x)` to
duplicate an owner handle; `forget(x)`; `.free()` on a non-owner; reading or
writing a mutable global that is neither a synchronised `Share` type nor
`@thread_local` and `Copy`. `unsafe` does not disable any other rule. Outside
it these are `E_UNSAFE_REQUIRED`.

## 4. Graphs, parent pointers, linked lists, entity systems

### 4.1 Doubly linked list

```seen
@linkable
class Node<T> {
    var value: T
    var prev: Link<Node<T>>?
    var next: Link<Node<T>>?
}

class LinkedList<T> {
    var nodes: Pool<Node<T>>          // the single owner of every node
    var head: Link<Node<T>>?
    var tail: Link<Node<T>>?

    fun pushBack(ref this, own value: T) r: Link<Node<T>> {
        let n = this.nodes.add(Node<T>{ value: value, prev: this.tail, next: null })
        if let t = this.tail { t.next = n } else { this.head = n }
        this.tail = n
        return n
    }

    fun remove(ref this, n: Link<Node<T>>) r: T? {
        let before = n.prev               // Copy reads, generation-checked
        let after = n.next
        if let b = before { b.next = after } else { this.head = after }
        if let a = after { a.prev = before } else { this.tail = before }
        if let node = this.nodes.remove(n) { return node.value }   // O7
        return null
    }
}
```

A second `remove(n)` returns `null`; `n.value` after removal panics
`link.stale`. Neither can corrupt memory.

Rust, safe subset:

```rust
struct Node<T> { value: T, prev: Option<Weak<RefCell<Node<T>>>>, next: Option<Rc<RefCell<Node<T>>>> }
// every step: n.borrow_mut().next = ...; prev.upgrade().unwrap().borrow_mut()...
// refcount traffic on every clone, a borrow flag on every access, and removal
// of an interior node needs Rc::try_unwrap(...).ok().unwrap().into_inner().
```

`std::collections::LinkedList` avoids this only by using `unsafe` raw pointers.

### 4.2 Tree with parent pointers

```seen
@linkable
class Widget {
    var name: String
    var parent: Link<Widget>?
    var children: Array<Widget>       // owning edges form the tree

    fun addChild(ref this, own child: Widget) {
        child.parent = link(this)
        this.children.push(child)
    }
    fun depth(borrow this) r: Int {
        var d = 0
        var p = this.parent
        while p != null { d = d + 1; p = p.parent }
        return d
    }
}
```

Rust needs `Rc<RefCell<Widget>>` children plus `Weak<RefCell<Widget>>` parent,
or an index arena; a plain `&'a Widget` parent is rejected because the parent
is mutably reachable.

### 4.3 Graph

```seen
@linkable
class City { var name: String; var visited: Bool; var roads: Array<Link<City>> }

fun reach(start: Link<City>) r: Int {
    var count = 0
    var work = Array<Link<City>>()
    work.push(start)
    while work.length() > 0 {
        let c = work.pop()
        if not c.visited {
            c.visited = true          // Copy field: generation check only
            count = count + 1
            for next in c.roads { work.push(next) }   // shared pin on c for the loop
        }
    }
    return count
}
```

Cycles and self-loops need nothing special. `c.roads.push(...)` inside the
`for` would panic `link.borrowed` on the same city and is a compile error when
`c` is statically the iterated place.

A graph that lives for one phase needs no links at all:

```seen
region {
    let a = Room{ name: "a", exits: Array<Room>() }
    let b = Room{ name: "b", exits: Array<Room>() }
    a.exits.push(b); b.exits.push(a)     // cyclic, aliased, zero checks (R2)
    total = total + countReachable(a)    // Copy result escapes
}                                         // everything freed at once
```

Rust needs `typed_arena` plus `&'a Room<'a>` and `Cell`/`RefCell` fields.

### 4.4 Entity systems

```seen
class World {
    var positions: Array<Vec2>
    var velocities: Array<Vec2>
    var entities: Pool<Entity>          // Link<Entity> is the entity id
}

fun integrate(ref world: World, dt: Float) {
    ref pos = world.positions           // disjoint fields: static
    let vel = world.velocities
    var i = 0
    while i < pos.length() { pos[i] = pos[i] + vel[i] * dt; i = i + 1 }
}

fun collide(ref bodies: Array<Body>, i: Int, j: Int) {
    ref a = bodies[i]
    ref b = bodies[j]                   // one `i != j` check (A4)
    resolve(a, b)
}
```

`Link<Entity>` replaces the hand-written generational index every Rust ECS
implements. Rust rejects the two-element borrow (E0499) and requires
`split_at_mut` or `get_disjoint_mut`, which perform the same runtime check.

### 4.5 Callbacks over mutable state

```seen
var total = 0
items.each(|x| total = total + x.price)            // non-escaping: exclusive borrow of total

let state = link(appState)                          // AppState is @linkable
button.onClick(|| state.clicks = state.clicks + 1)       // escaping: captures a Copy link
```

The first is accepted by Rust too. The second needs `Rc<RefCell<AppState>>`
in Rust; in Seen the callback simply panics `link.stale` if it outlives the
state.

## 5. What this model rejects that Rust accepts, and the reverse

Rejected here, accepted by Rust:

| Rust feature | Seen status | Mitigation |
|---|---|---|
| Structs with borrowed fields (`struct Parser<'a> { src: &'a str }`), `Vec<&T>`, iterator structs holding references | rejected (B2) | `Link<T>`; indices or cursors; internal iteration; pass the borrow as a parameter to each method. Planned after first ship: `@view` types, structs that are themselves second-class and may hold borrows |
| Result tied to one of several inputs (`fn f<'a,'b>(x: &'a A, y: &'b B) -> &'a A`) | accepted but tied to all inputs (B4); some callers are rejected | make the source the receiver, or return a `Link`/index/clone |
| Returning a closure that captures borrows | rejected (C2) | capture owned values or links |
| Zero-check shared references in long-lived arenas (`&'a T` from `typed_arena`) | region form only inside a lexical `region {}` | `Link<T>` (one compare per use) when the arena must outlive a block |
| Sending a struct containing references to a scoped thread | only through `parallel_for` and scoped task APIs | restructure as captures of the scoped body |

Accepted here, rejected by safe Rust without extra machinery: every example
in section 4; `let x = arr[i]` on a non-`Copy` element (binds a borrow); two
exclusive element borrows with a dynamic disjointness check; mutation of
`Copy` fields of a linkable object while one of its collections is iterated;
any function signature, since none needs a lifetime.

Honest limits. Staleness and conflicting use of a `Link` are detected at run
time, not compile time. Programs that Rust would accept with references and
that Seen expresses with links pay one compare per use. Soundness holds for
programs none of whose modules is on the temporary unmigrated list
(section 8); `unsafe` blocks and the C runtime are the trusted base.

## 6. Soundness argument

| Bug class | Prevented by |
|---|---|
| **Use after free** | Owned: only the owner can drop (D1, D5), and it cannot drop while a borrow is live (A1). A moved-from name is unusable (O2, O8). Borrows cannot outlive the creating scope (B2), and the owner is in an enclosing scope or caller. Links: the generation is bumped on drop and slots are type-stable and never recycled past the maximum generation (L2), so a stale link always fails its check (L3). Regions: bound values cannot escape (R3) and nothing inside is freed early (R2). |
| **Double free** | One owner (O1); moves zero the source slot and drops test it (D3); `.free()` is a move (D5); borrows, links and region-bound values never drop (D6, R2). |
| **Dangling reference** | Same as use after free for heap objects. For interior pointers (inline elements, array buffers, nullable payloads): the container is loaned while the borrow is live, so it cannot be resized, reassigned or dropped (A1, A4); for linkable containers the header pin enforces the same thing dynamically (L3, L4). |
| **Aliased mutation** | Static tier: shared XOR exclusive over loans (A1-A4), with call effects fully described by conventions (O4). Linkable tier: exclusive bit and pin count (L3); `Copy`-field writes are exempt because a `Copy` store can neither free nor relocate anything, and no `noalias` is emitted (L4). Region tier: aliasing is permitted because the hazards (free, relocation) do not occur before region end (R2). |
| **Iterator invalidation** | The loop loan (3.5) statically; the shared pin on a linkable owner dynamically (L3). |
| **Data race** | Existing `Send`/`Share` proofs (`semantic_registry.seen:145-227`, `:1215-1260`) and capture checks (`lexical_semantic.seen:1154-1217`); tasks capture only `Send` values by move (C3); links and linkable objects are thread-confined (L5); an unsynchronised mutable global has one copy per thread (FEL-3116), and a `parallel_for` body that names one (`E_CAPTURE_MUTABLE`) or calls code that writes one outside `unsafe` (`E_TASK_GLOBAL_WRITE`, through the graph-wide global-effect summaries) is rejected (FEL-3122). |
| **Out-of-bounds, uninitialised read** | Existing bounds checks (`ir_index_access_gen.seen:50-69`); allocations are zero-filled (`ir_class_constructor_gen.seen:43-44`); O9 forbids guessing a type. |

Why no lifetime variables are needed: a borrow is created in a block and
cannot be stored (B2), so its extent is a statement range in the current
function; the only cross-function flow is B4, whose result is tied to the
call's own arguments, which the caller already tracks as loans.

## 7. Runtime cost

| Mechanism | When | Cost |
|---|---|---|
| Move/borrow/escape checking | compile time | none |
| Drop flag | owner moved on some paths only | one `store 0` at the move, one compare at the drop; folded away when the move is unconditional (D3) |
| Drop glue | scope exit | the frees a correct manual program performs, minus the ones it forgot |
| Element disjointness (A4) | two exclusive element borrows with non-constant indices | one integer compare |
| Link field access | each access through a `Link` | unpack (shift, mask), one 16-bit load from the header, one compare, one predictable branch; redundant checks between calls fold under GVN |
| Link scoped borrow | link-derived borrow spanning a call | one header load/compare/store to pin, one store to release |
| Link header | per `@linkable` object | 8 bytes; non-linkable classes pay nothing |
| Region routing | each runtime allocation | one thread-local depth test; allocation inside a region becomes a bump |
| Region release test | each runtime free while a region is active | range test against active regions; skipped when depth is 0 |

Comparison with Rust for objective 4: owned/borrowed code does the same work
as Rust. `Link` replaces `Rc<RefCell<T>>` (refcount write per clone, flag
write per borrow) or `slotmap` (bounds plus generation compare) with a read-only
compare for field access. Regions match `bumpalo`. Removing the per-`borrow`
parameter region call (section 1) is a net speed-up on current code. All of
this must be confirmed by the benchmark gate in work item T.

Compile-time cost (objective 5): one forward walk per function for moves and
loans, one backward walk for liveness, loan sets bounded by the number of
borrow bindings in scope. Nothing crosses function boundaries except
signatures, so per-module caching and forked per-module checking
(`main_compiler.seen:8296-8311`) keep working. Target: under 5% of frontend
time on the compiler's own sources, gated in T.

## 8. Migration

Owner decision (2026-11-11), replacing the earlier three-level proposal: Seen
0.23.0 has **one set of rules, applied to all code**: user programs, the
standard library and the compiler's own sources. There are no `legacy`,
`trusted` or `strict` levels, no `//! safety:` pragma, no `[project] safety`
manifest key, no `--safety=` flag, and no `W_SAFETY_LEGACY_IMPORT` or
`E_SAFETY_MIXED_DROP_MODE`. Code that must break a rule uses `unsafe` (3.10).
The owner is the only user and migrates their own projects, HeartOn included.

Wherever sections 0 to 7 and 9 say "strict module" read "module"; wherever they
say "legacy module" read "module on the temporary unmigrated list" below.

### 8.1 Temporary internal migration list

The rules cannot all land and all existing sources be rewritten in one commit,
and the compiler must keep building itself throughout. So during development
only, the compiler carries an internal list of modules that are not migrated
yet. It is not a user feature: it is not documented for users, not in
`--help`, and is deleted before release.

- The list is a table inside the compiler (`typechecker/safety_mode.seen`)
  naming the `compiler_seen` and `seen_std` modules not yet migrated.
- During the migration one internal test switch also treated every module
  of a compilation as unmigrated, for this repository's old-style test
  suites. It is deleted (FEL-3128): every test now compiles with all rules
  and automatic drop.
- A module on the list keeps today's
  behaviour exactly: none of the new checks, today's parameter-convention
  rule. Every other module gets all rules.
- Checks never change generated code, so migrating a module cannot break the
  bootstrap at run time.
- Interim soundness gap: an unannotated parameter is `borrow` for every
  callee, so a checked caller trusts an unmigrated, unchecked callee not to
  keep or free such an argument. The release gate (8.4) closes the gap by
  requiring an empty list.

Engineers reach this state only through `moduleOnUnmigratedList(module)`
(true while the module is on the list) and `dropModeEnabled()`
(`docs/design/safety-stub-interfaces.md`).

### 8.2 Auto-drop while the list is non-empty

Mixing auto-drop with code that still aliases freely is unsound in both call
directions. Until the list is empty, auto-drop is therefore on for a program
only when none of its modules is unmigrated; otherwise drop glue compiles to
nothing and the program leaks exactly as it does today, which is safe. When
the list is empty the rule disappears and auto-drop is simply always on.

### 8.3 Order of migration

- **Standard library** first (`core`, `collections`, `str`, `sync`, then the
  rest): signatures get `own`/`ref`/`borrow`, bodies are fixed or wrapped in
  `unsafe`. `linked_list.seen` and `pool.seen` are rewritten on `Link`/`Pool`
  (section 4.1). Programs get auto-drop once every stdlib module they reach is
  off the list.
- **Compiler.** New syntax is added to the compiler in the old style, then the
  frozen seed is refreshed (`docs/bootstrap.md`). Until the refresh a compiler
  module may only use syntax the seed parses. Modules leave the list in any
  order. When none is left, per-module compilation can run inside a `region`,
  which bounds the memory that today is retained until exit
  (`main_compiler.seen:8251-8258`).
- **This repository's old-style tests** run under the internal switch until
  they are rewritten; new memory-safety tests never set it.

### 8.4 Release gate for 0.23.0

`tests/misc_root_tests/seen_safety_migration_release_gate.sh` fails while the
unmigrated list is non-empty, while any runner still references the internal
switch, or if any of the removed user-facing knobs exists in the compiler. It
fails today by design and is not in the acceptance list; it must pass before
0.23.0 ships, at which point `safety_mode.seen` reduces to constants and is
removed.

## 9. Implementation plan

Existing behaviour stays where it is; new passes live in new files so parallel
work does not collide in `lexical_semantic.seen` (1857 lines) or
`main_compiler.seen` (19441 lines). Negative tests follow the existing pattern:
fixtures under `tests/fixtures/<id>/invalid/*.seen` with a `contract.json`,
driven by a script that greps the expected code
(`tests/misc_root_tests/seen_owned_resource_contract.sh`).

| Id | Work item | Files and functions | Tests | Codes |
|---|---|---|---|---|
| **E** | Temporary migration plumbing (section 8): the internal unmigrated-module table, the internal test switch, per-module list membership, program drop mode, cache key includes the drop mode and the test switch, the release gate. Confirm what the frozen seed parses. | new `typechecker/safety_mode.seen`; hook in `registerLexicalSemanticAggregateDomains` (`main_compiler.seen:8073`); gate in `checkLexicalSemanticModule` (`lexical_semantic.seen:1838`) | `tests/fixtures/safety-mode/`; `tests/misc_root_tests/seen_safety_migration_release_gate.sh` | none |
| **S** | Shared kernel: place paths, binding-kind table (3.9), effective parameter convention (default `borrow` for strict callees, today's rule for legacy, replacing the inline test at `lexical_semantic.seen:787-789`), `Copy`/owned query over the lifecycle properties. Pure functions, no state. | new `typechecker/ownership_rules.seen`; `registerSemanticFunction` records the callee's level-adjusted convention (`lexical_semantic.seen:470-481`) | unit-style Seen tests under `tests/memory/` | none |
| **T1** | Local type resolution for strict modules: record function and method return types (today the identity is `canonical#fn`, `lexical_semantic.seen:460-461`), field types (already stored, `semantic_registry.seen:298-301`), element types; resolve `let` without annotation, `for` variables and closure parameters (`:1259-1264`, `:1327`, `:939`). | new `typechecker/local_types.seen`; small registry additions for return types | `tests/fixtures/safety-types/` | `E_OWNERSHIP_TYPE_UNRESOLVED` |
| **O** | Ownership checker (FEL-3117): O1-O9 for all owned types, loop fixed point, `when` arms, `break`/`continue`/`?`, field/element moves, whole-local consumption. Runs only for strict modules; the legacy `@move` path in `lexical_semantic.seen:719-789` is untouched. | new `typechecker/ownership_checker.seen`, reusing `ScopedBindings` move states (`semantic_registry.seen:1488-1548`); one call from `checkLexicalSemanticModule` | `tests/fixtures/safety-own/{invalid,happy}` including the loop gap of section 1 | `E_OWNERSHIP_USE_AFTER_MOVE`, `E_OWNERSHIP_POSSIBLY_MOVED` (existing), `E_OWNERSHIP_MOVE_FROM_PLACE` |
| **B** | Reference check (FEL-3119): loans, liveness, A1-A5, B1-B6, loop loans (3.5), immutability, the disjointness-check request for A4. | new `typechecker/borrow_checker.seen`, `typechecker/liveness.seen`; one call from `checkLexicalSemanticModule`; the deferral at `semantic_registry.seen:1107-1111` becomes a rejection of borrow-typed fields | `tests/fixtures/safety-borrow/` (conflict, overlap, iteration, escape, return root, two-phase) | `E_BORROW_CONFLICT`, `E_BORROW_EXCLUSIVE_OVERLAP`, `E_BORROW_IMMUTABLE`, `E_BORROW_ESCAPES`, `E_BORROW_RETURN_ROOT`, `E_BORROW_MIXED_INIT` |
| **D** | Drop elaboration (FEL-3118): drop glue per type; scope-exit drops for all owner bindings by generalising the `@c_resource` paths; zero the source slot on move; drop-old on assignment; temporaries; `.free()` as early drop; no-op glue when drop mode is off; `nonnull` on allocator declarations. | new `codegen/ir_drop_glue.seen`; `ir_autofree_state.seen:11-87`; `ir_function_entry_exit.seen:53-99`; `ir_return_statement_driver.seen:171-222`; `ir_assignment_gen.seen`; `ir_method_call_plan.seen:243`; `ir_decl_runtime_memory.seen:8-16` | allocation-baseline tests with `memoryStats()` in `tests/memory/`, extending `tests/fixtures/class-destruction-accounting/`; ASan profile | `E_DROP_NOT_OWNER` |
| **R1** | Runtime: link allocator and header, check/pin/release entry points, region routing in `seen_pool_alloc`/`seen_checked_malloc`/array growth, region-aware release, delete the per-`borrow` handle call. | new `seen_runtime/seen_link.c`; `seen_runtime/seen_runtime.c:195-295`; `seen_runtime/seen_region.c:376-401`; remove `ir_function_param_meta.seen:180-190`, `:326-329` | C unit tests; ASan/UBSan; generation-retire test | panics `link.stale`, `link.borrowed`, `borrow.overlap` |
| **L** | Links in the compiler and stdlib: `Link<T>` builtin and `@linkable`, lifecycle properties, auto-deref lowering with instant and scoped checks, `Link<T>?` as a nullable `i64`, `noalias` suppression, `Pool<T>`. | new `codegen/ir_link_gen.seen`; `semanticIsBuiltinType` and builtin lifecycle tables (`semantic_registry.seen:68-85`, `:1053-1096`); `ir_function_param_meta.seen:84-91`; `seen_std/src/memory/link.seen` (new), `seen_std/src/collections/pool.seen`, `linked_list.seen` | `tests/memory/test_link_*.seen` (list, graph, parent, stale, borrowed) | `E_LINK_TARGET`, `E_LINK_SEND` |
| **G** | Regions (FEL-3120): replace the dead `RegionChecker` with R2-R5; lower `outside {}` and `promote`. | `typechecker/region_checker.seen` (rewrite); `codegen/ir_stmt_gen.seen:263-292`, `ir_stmt_driver.seen:154-163`; parser additions near `parseRegionStatement` (`real_parser.seen:4945`) | `tests/memory/test_region_*.seen`, `tests/test_region_lifetime_ok.seen`; `tests/fixtures/safety-region/` | `E_REGION_ESCAPE`, `E_REGION_OUTER_MUTATION`, `E_REGION_DROP_TYPE` |
| **U** | `unsafe` gating and the mutable-global rule (3.10). | new `typechecker/unsafe_checker.seen` | `tests/fixtures/safety-unsafe/` | `E_UNSAFE_REQUIRED` |
| **P** | Parser surface: `ref x = place`, `for ref x in`, receiver conventions without a type, `r: borrow T`. Written in legacy style so the seed can build it. | `parser/real_parser.seen` (`parseParameterListField` `:2819`, variable statements near `:4925`) | `tests/syntax/`, all six keyword languages | parse errors only |
| **M** | Stdlib migration off the unmigrated list (section 8). | `seen_std/src/{core,collections,str,sync}` | existing E2E suite plus drop-mode-on runs | none |
| **T** | Tooling and gates: `--safety-report`, fix-its for conventions and `.clone()`, `docs/errors.md`, compile-time and runtime benchmark gates. | `main_compiler.seen` CLI section; `docs/` | benchmark thresholds in CI | none |
| **C** | Closures and task captures (3.8), after capture environments exist. | follows the closure-environment work | later | `E_CLOSURE_ESCAPING_BORROW` |
| **X** | Compiler self-migration, after the seed refresh. | `compiler_seen/src/**` | bootstrap verify tier | none |

Dependency edges (everything else is independent):

- **E -> all checkers and D**, but only through `moduleOnUnmigratedList(module)` and
  `dropModeEnabled()`. Stub both on day one so nobody waits.
- **S -> O, B, D, L, G.** S is a few hundred lines of pure functions; do it
  first, in the first days.
- **T1 -> O, B** for strict acceptance of unannotated locals. O and B can be
  developed against annotated fixtures before T1 lands.
- **R1 -> L, G** (runtime ABI). Agree the C signatures first; then parallel.
- **P -> seed refresh -> X.** P is otherwise independent.
- **O + B + D -> M (strict bodies), C, X.**

Suggested parallel tracks after E-stub and S: (1) T1 then O; (2) B with
liveness; (3) D; (4) R1 then L; (5) G; (6) P, U, T. First shippable slice: E,
S, T1, O, B, D, U with the stdlib `trusted`, which gives compile-time
ownership and borrow safety plus auto-drop for all-strict programs. L and G
follow and are what deliver objective 2.

## 10. Open questions for the owner

Questions 1, 2 and 4, rule O3 for `String` and the last sentence of O4 are
superseded by `docs/design/safety-ergonomics.md` (inferred conventions,
value-type strings, inferred linkability).

1. **Is `String` owned or implicitly copyable?** Recommendation: owned, with
   explicit `.clone()`, from the first release so its meaning never changes.
   Its drop glue stays a no-op until the runtime can tell literals from heap
   strings (`seen_string_release_owned` at `seen_runtime.c:5078-5084` would
   free a literal today); add that discriminator in R1.
2. **Receiver mutability: declared (`ref this`) or inferred from the body?**
   Recommendation: declared. Inference makes a signature depend on a body,
   which breaks separate checking and the declaration-hash cache. A fix-it
   writes the annotation.
3. **Default parameter convention in strict modules.** Recommendation:
   `borrow`, reversing today's consume-by-default for move-only types
   (`lexical_semantic.seen:787-789`). Functions that keep an argument say
   `own`.
4. **`@linkable` opt-in, or every class linkable?** Recommendation: opt-in.
   All-linkable costs 8 bytes per object and forces every class onto
   type-stable storage.
5. **Dropping an object that is still borrowed through a link: panic or
   deferred destruction?** Recommendation: panic (`link.borrowed`). Deferred
   destruction hides ordering bugs and makes drop timing non-deterministic.
6. **48-bit address plus 16-bit generation in one `i64`.** Valid on the three
   release platforms. Recommendation: accept, with a fat 128-bit link as a
   compile-time fallback for any future target with wider user addresses.
7. **`let b = a` for an owner local: always a move, or a borrow when `a` is
   used later (Hylo)?** Recommendation: always a move in the first release
   because codegen can decide it syntactically (3.9). The relaxation only adds
   accepted programs and can follow once a checker-to-codegen channel exists.
8. **Auto-drop per program (8.2).** Decided: on only when no module of the
   program is on the temporary unmigrated list; always on once it is empty.
9. **Pragma as a comment.** Decided: no pragma, manifest key or flag exists
   (section 8).
10. **`@view` types (second-class structs holding borrows).** Recommendation:
    schedule after L and G. They remove the largest "Rust accepts, Seen
    rejects" row in section 5 but are not needed for the first ship.
11. **Passing region-bound values to user `own` parameters (R3).**
    Recommendation: restrict to constructors and built-in containers first;
    later allow any callee whose `own` parameter provably flows only into its
    receiver or result.
12. **Default at 0.23.0.** Decided: one rule set for all code; no opt-out
    other than `unsafe` (section 8).
