# Memory safety without losing Kotlin-like conciseness

Status: design decisions for the ergonomics work item, branch
`safety/ergonomics` (based on `safety/design`, `memory-safety-model.md` at
b157f5ac). Nothing here is implemented yet. Statements about code on other
branches cite `branch:file` and a function name, read on 2026-11-11. The
conciseness numbers in section 6 are produced by
`tests/safety_corpus/conciseness.py` and are reproducible; the Kotlin
programs were compiled and run (all ten print the expected checksum); the
Seen ports were **not** compiled, because no compiler yet contains all of
links, borrows and inference.

Owner requirement (2026-11-11): "Make sure you aren't also sacrificing the
Kotlin-like usability and conciseness." The decision rule used throughout:
choose what makes Seen beat Rust **and** stay Kotlin-concise, judged on a fair
comparison.

This document supersedes, in `memory-safety-model.md`: rule O3 for `String`
and immutable value types; the last sentence of O4 ("Conventions are part of
the signature and never inferred across functions"); L1's opt-in `@linkable`;
and open questions 1, 2 and 4. Everything else in that document stands.

## 0. Decisions at a glance

| # | Decision | Annotation removed | Beats Rust because |
|---|---|---|---|
| E1 | Parameter, receiver and result conventions are **inferred from the body** when no word is written; least fixed point over the whole compilation | `ref this`, `own x`, `ref x`, `r: borrow T` | Rust makes you write `&`, `&mut`, `self`/`&self`/`&mut self` on every signature |
| E2 | Local `let`/`for` bindings become exclusive (`ref`) when the body mutates through them | `ref x = ...`, `for ref x in ...` | Rust needs `&mut`, `iter_mut()` |
| E3 | Inferred conventions are part of the module interface (fingerprint, package interface, `--explain-conventions`); explicit words freeze them | none (a tool replaces review) | Rust has no way to omit them at all |
| E4 | Function values and lambdas get their convention-carrying type from the function or the expected type; written function types keep "unannotated = borrow" | conventions on lambdas and on function values | Rust: `impl FnMut(&mut Stats, i64)` everywhere |
| E5 | Accessors returning a borrow of their receiver are **mode-polymorphic**: one accessor serves shared and exclusive callers | the `get`/`get_mut` pair | Rust needs both functions |
| E6 | `String`, `data struct` and all-`let` classes of value fields are **value types**: implicit copy = shared immutable buffer with a refcount | every `.clone()` on them | Rust needs `.clone()`/`to_string()`/`Rc<str>` |
| E7 | A class is **linkable** iff the compilation uses it as a link target; `link()` is implicit where the expected type is `Link<T>` | `@linkable`, most `link(...)` | Rust needs `Rc<RefCell<T>>` + `Weak` + `borrow_mut()` + `upgrade()` |
| E8 | Sugar: auto-deref and `?.` on links, inferred closure captures (link capture for escaping closures), inferred `for` element mode | captures lists, `Link` plumbing in callbacks | Rust: `Rc::clone` + `move` + `RefCell` in callbacks |
| E9 | Phase 2: receiver **footprints** (which fields a method touches) are inferred, so a method may call a sibling while iterating a disjoint field | the index-loop workaround | Rust rejects this (the "partial borrows" problem) |
| E10 | Diagnostics name both uses, say why each needs what it needs (including *which line made a convention `ref`/`own`*), and give the fix in plain words | — | Rust errors talk about lifetimes the user never wrote |

What stays explicit, honestly: `Link<T>` in field types (it is the one word
that says "this edge does not own"); conventions in **written** function types
when a callback mutates an argument it receives (`(ref Stats, Int) -> Int`);
conventions on `extern` functions and on public trait methods of library
packages; `ref` on a `Copy`-typed parameter that must be written back (an
`inout Int`). `unsafe` stays explicit.

## 1. Convention inference (E1-E5)

### 1.1 Lattice and local facts

Conventions form a chain `borrow < ref < own` (what the callee needs from the
caller: shared access, exclusive access, the value itself). A parameter or
receiver **without a word** gets the least convention its body demands. A
written word is never changed by inference; it is checked as today.

Demand of a parameter `p` is the join over every use of `p` **or of any local
derived from `p`** (a `let`/`var`/`ref` binding, `for` variable, `if let` or
`when` pattern bound from a place rooted at `p`; the derivation is the binding
kind table 3.9 in `ownership_rules.seen`, `placeRoot`):

| Use (through `p` or a binding derived from it) | Demand |
|---|---|
| read, compare, interpolate, pass to a `borrow` parameter, call a `borrow` method, read-only `for` | `borrow` |
| assign to a path rooted at it (`p.f = e`, `p[i] = e`, `p.f += e`, implicit-receiver `count += 1`) | `ref` |
| call a method whose receiver convention is `ref`; pass it (or a path rooted at it) to a `ref` parameter or a `ref` position of a function type; built-in mutators (`push`, `pop`, `remove`, `insert`, `clear`, `sort`, ... — the list in `safety/borrow:borrow_checker.seen` `bcBuiltinMethodMutates`) on a path rooted at it | `ref` (edge, see 1.2) |
| `return p` with an owned result; store `p` itself into a field, element, struct literal or collection (`arr.push(p)`, `bcBuiltinMethodStores`); pass it to an `own` parameter; capture it in an escaping closure; `.free()`/`drop(p)`; bind it to a local that is then moved | `own` |
| return a **projection** of it (`return p.items[0]`) | does not raise `p`; makes the *result* a borrow (1.6) |

Three exclusions keep inference from changing what a program computes:

- **Copy-typed parameters are never inferred `ref`.** Writing back into an
  `Int` the caller can see changes program meaning (by-value becomes inout),
  so it needs the written word. Assigning to a `Copy` parameter itself stays
  what it is today (needs a `var` parameter). Fields of a `Copy` struct
  parameter likewise need a written `ref`.
- **Value types (E6) are never inferred `own`.** A use that would need
  ownership copies implicitly instead, so `fun log(msg: String) {
  this.lines.push(msg) }` keeps `msg` as `borrow` and pushes a copy (one
  refcount increment).
- **Assigning to the parameter name itself** (`p = other`) is not a demand on
  the caller; it repoints the local (borrow parameters) or needs `var` as
  today.

`own` versus `borrow` changes *who drops* (callee at its exit instead of the
caller at its scope exit). For handle types `ref` and `borrow` lower
identically (`safety/parser:docs/design/safety-syntax-ast.md` section 1:
a `ref` binding lowers as an alias of the handle), so `ref` versus `borrow` has
no run-time effect at all.

### 1.2 Interprocedural solve

Inference needs callee conventions, which may themselves be inferred
(recursion, mutual recursion, calls across modules). It is computed in two
steps per compilation:

1. **Summary extraction, per module, in parallel.** After pass 1 has
   registered every declaration (`registerLexicalSemanticAggregateDomains`
   and `collectResolvedLexicalSemanticModule`, `safety/borrow:main_compiler.seen`),
   each module is parsed in full, its local types resolved
   (`local_types.seen` `resolveLocalTypes`, work item T1), and one walk per
   function emits a **summary**: for each unannotated slot (receiver, each
   non-Copy parameter, result) a local demand plus a list of edges
   `slot >= convention(callee, calleeSlot)`. An edge is emitted when the slot
   (or a binding derived from it) is passed to a callee slot that has no
   written word; a callee slot with a written word, a written function type,
   a trait method (1.5) or a built-in contributes a constant instead. A
   summary is a short text record keyed by canonical function name and is
   cached by `(module source SHA-256, registry hash)`.
2. **Solve, in the parent, before any checker worker forks.** Start every
   slot at `borrow`; repeat `slot = join(local, edges)` over a worklist in
   strongly connected component order until nothing changes. The functions
   are monotone on a chain of height 3, so each slot changes at most twice:
   the solve is `O(slots + edges)` and its result, the least fixed point, is
   unique (independent of visit order), so builds are deterministic.

The solved table is fixed in the parent exactly as the migration state is
fixed today (`setModuleSafetyLevel` in `registerLexicalSemanticAggregateDomains`,
whose comment notes that forked semantic and codegen workers inherit it).
Recursion needs nothing special: `fun walk(n: Node) { ... walk(n.next) }`
yields the edge `walk#0 >= walk#0`, which the least solution leaves at
`borrow` unless other evidence raises it. Mutual recursion is one SCC.

A call whose callee cannot be resolved contributes nothing; the checker
reports it (`E_OWNERSHIP_TYPE_UNRESOLVED`, rule O9), so no program is
accepted on a guess.

Bodies of modules on the temporary unmigrated list are summarised too. Their
inferred conventions are used by checked callers, which **narrows** the
interim trust gap of `memory-safety-model.md` 8.1: a callee that stores its
argument is now seen as `own` instead of being trusted as a borrower. The
store/mutate heuristics for unmigrated callees in
`safety/borrow:borrow_checker.seen` `bcCalleeFromRegistryUncached`
(`bcBuiltinMethodMutates`/`bcBuiltinMethodStores`) become unnecessary for
callees with bodies.

Compile-time cost, honestly: the solve is negligible, but summary extraction
is one extra full parse and local-type pass per module on a cold build,
because pass 1 today parses declarations only (`parseModuleDeclarations` ->
`runFrontendDeclarationsCompat`) and releases each AST (pass 1 comment,
`main_compiler.seen` "Each AST is released after registration to bound memory
usage"). Warm builds hit the summary cache. Gate (same as objective 5): under
5% of frontend time on the compiler's own sources; if a cold build exceeds it,
move extraction into the semantic-check worker and let it wait for the solved
table over its pipe instead of re-parsing.

### 1.3 Interface, caching and public API stability (E3)

Inference makes a signature depend on a body. That is acceptable only if
every consumer sees the change. Rules:

- **The interface includes inferred conventions.** `moduleDeclarationFingerprint`
  (`main_compiler.seen`, today `"decl-v3|" + identity + "|" +
  canonicalProgramDeclarations(...)`) becomes `decl-v4` and appends the
  module's solved conventions, its linkable classes (E7) and its value types
  (E6). The registry hash used in `sourceObjectCacheKey` covers the whole
  solved table. A body change that flips `borrow` to `own` therefore rebuilds
  every dependent, exactly like a signature edit. Prebuilt package artifacts
  record the table in `interface.index.tsv` (`docs/packaging.md`), since the
  objects were compiled under it.
- **`seen check --explain-conventions [file|symbol]`** prints every inferred
  word with the line that forced it:

  ```text
  shop.seen:12  fun Cart.add(item: Item)        receiver ref   (writes this.total, line 14)
                                                 item     own   (this.items.push(item), line 15)
  shop.seen:20  fun Cart.total()                receiver borrow
  ```

  `seen check --write-conventions` inserts the inferred words into the source
  (a fix-it), which is how a library author freezes an API.
- **Explicit words are always allowed** and always win; an explicit word that
  is weaker than the body needs is the ordinary error (`E_BORROW_IMMUTABLE`,
  `E_BORROW_ESCAPES`), with the help line "remove the word to let Seen infer
  `ref`, or ...".
- **Public API drift is a warning, then an error at publish.** Every
  successful `check`/`compile` writes `.seen/interface/<package>.conventions`
  (generated, ignored). When a later build infers a *stronger* convention for
  a `pub` or capitalized (public) function of a library package than that
  snapshot, it prints `W_CONVENTION_CHANGED` naming the function, old and new
  convention and the forcing line. `seen pkg publish` turns the same
  comparison against the previous published interface into an error unless
  the major version changes. Weakening (own -> borrow) is compatible and
  silent. Applications are never affected.

### 1.4 Function values, function types and lambdas (E4)

- **A named function used as a value** has the function type of its solved
  signature: `onItem` with an inferred `ref` first parameter has type
  `(ref Stats, Int) -> Int`. `let f = onItem` infers that type.
- **A lambda** takes its conventions from the expected type when there is one
  (argument position, typed `let`, return). Without an expected type it is
  inferred from its own body like a function (`let bump = |s: Stats| s.total
  += 1` has type `(ref Stats) -> Void`).
- **A written function type keeps "unannotated parameter = borrow"**
  (`safety/borrow:ownership_rules.seen` `functionTypeParameterConvention`).
  Inferring conventions of a function-typed *parameter* would have to come
  from what callers pass (caller-driven, non-modular) or from granting the
  maximum (which turns every comparator `(T, T) -> Bool` into a demand for two
  exclusive borrows and panics on `cmp(x, x)`). So a callback that mutates an
  object it **receives as an argument** writes `ref` in the type, as
  `safety/borrow` already implements. This is the main residual word in the
  corpus (2 of 2 remaining words). Callbacks that mutate state they
  **capture** need no word (E8, rule C1).
- Fit between a function value and an expected type stays
  `functionValueConventionFits` (a borrowing function may stand where the type
  says `ref`). The error when it does not fit names the line that made the
  function `ref` (section 5, example 2).

### 1.5 Traits, overrides, extern, generics

- **Implementations and overrides inherit.** An `impl` method or override
  takes the conventions of the trait/base method it implements; it is not
  inferred. Its body is checked against them; a body that needs more is
  `E_CONVENTION_OVERRIDE` ("`Logger.write` is declared to only read `this`;
  this implementation modifies `this.count` at line 31; add `ref this` to the
  trait method"). Dynamic dispatch therefore sees one convention per method.
- **Open-world traits declare.** An abstract method of a trait that code
  outside this compilation could implement (a public trait of a library
  package) uses its written words, default `borrow`. A method with a default
  body is inferred from that body.
- **Closed-world traits infer.** When no code outside the compilation can
  implement the trait (the trait is package-private, or the package is an
  application with a build entry), each abstract method's convention is the
  join over its default body and every implementation in the compilation,
  solved in the same fixed point. Rust cannot do this at all.
- **`extern` functions require words** on every parameter whose type is
  neither `Copy` nor a value type (E6): there is no body to infer from, and
  only the author knows whether C keeps the pointer.
  `E_CONVENTION_EXTERN_REQUIRED`: "say whether C keeps `buf` (`own`) or only
  reads it during the call (`borrow`)". `Int`, `ptr` and `String` parameters,
  which are almost all of today's externs, need nothing.
- **Generics.** A generic function is inferred once from its body, exactly as
  a concrete one; at an instantiation with a `Copy` type, `own` and `borrow`
  both pass a copy. A call through a trait bound (`item.display()` with `T:
  Printable`) is an edge to the trait method's convention.
- **`unsafe` bodies** are summarised like any other body; `alias(x)` inside
  `unsafe` contributes `borrow`. `unsafe` never lowers a convention.

### 1.6 Local bindings, loops and results (E2, E5)

- **`let x = place` becomes exclusive** when `x` is written through, passed to
  `ref`, or receives a `ref` method call; this is the local version of 1.1
  and needs no fixed point (callee conventions are already solved). Same for
  `for x in c`: the loop holds the exclusive element loan of `for ref` (3.5)
  when the body mutates `x`. `ref x = ...` and `for ref x in ...` remain
  accepted. Codegen is unaffected (a `ref` binding lowers like `let`).
- **Result conventions.** A function without a written result convention
  whose every return path returns a place rooted in its receiver (or, with no
  receiver, in its `borrow`/`ref` parameters) of an owned, non-value type is
  inferred `r: borrow T` (rule B4 roots). Mixed fresh/place returns are
  `E_BORROW_MIXED_RETURN` ("returns a new value at line 8 and a borrow of
  `this.items` at line 11; return a copy or a link on one of them"). Returning
  a place rooted in a local owner is still `E_BORROW_RETURN_ROOT`.
- **Mode-polymorphic accessors (E5).** A function whose result borrows from
  its receiver only, and whose body only reads the receiver, may be used in
  exclusive mode: when the caller writes through the result (or binds it to a
  binding E2 makes exclusive), the call counts as an exclusive borrow of the
  receiver for the result's live range. Sound because the callee is checked
  read-only and borrows are second-class (B2), so the result is the only alias
  it can leave behind; exclusive mode is equivalent to the caller writing the
  projection itself. One `fun first() r: Item { return this.items[0] }` serves
  `inv.first().qty` (read) and `inv.first().qty = 3` (write); Rust needs
  `first()` and `first_mut()`.

### 1.7 Phase 2: receiver footprints (E9)

Rule 3.5 rejects `for item in this.items { this.record(...) }` because `record`
takes `ref this`, although it only touches `this.total` and `this.log`.
Phase 2 extends each `ref`/`borrow` receiver summary with its **footprint**,
the set of field paths of `this` it reads and writes (transitively, in the
same fixed point; a call through a link or an unknown callee widens to the
whole receiver). A call then loans only its footprint, so the call above is
accepted and `method_during_iteration` compiles as written. Footprints are part
of the interface like conventions (1.3), so the same drift rules apply.
Rust's long-standing "partial borrows / view types" problem has no fix in
Rust; this is a strict acceptance gain. Not in the first slice: it is pure
addition, and the index-loop form works meanwhile.

### 1.8 Soundness

The checkers are not changed in what they verify; they read the solved
table wherever they read a written word today. Therefore every program the
checkers accept with inferred words is one they would accept with those words
written, and the soundness argument of `memory-safety-model.md` section 6
carries over unchanged. Four conditions make that true, and each is a rule
above:

1. **One table for everyone.** Checkers and codegen (the `own!` keys that make
   a call site move its argument and the callee drop it,
   `safety/drop:codegen/ir_decl_items.seen`
   `registerFunctionBorrowMetadataIntoStateImpl`) read the same table, fixed
   in the parent before workers fork (1.2).
2. **No stale table.** The table is in the module fingerprint, the registry
   hash and the package interface (1.3), so no object compiled under one
   table is linked with callers checked under another.
3. **Determinism.** The least fixed point is unique (1.2).
4. **Unchecked code only raises conventions.** Summaries of unmigrated or
   `unsafe` bodies can only add demands, which makes their callers more
   conservative.

Minimality matters only for usability, never for soundness: any
over-approximation is still checked.

### 1.9 Where the checkers consume conventions today, and the change

Inference slots in as one pass before them. Every consumer below switches
from "the written word" to three accessors added to
`typechecker/ownership_rules.seen` (they replace the `""` -> `"borrow"`
default of `effectiveParameterConvention`):

```seen
// Written word if present, else the solved convention, else "borrow".
fun conventionForParameter(canonical: String, index: Int, declared: String) r: String
fun conventionForReceiver(canonical: String, declared: String) r: String
fun conventionForResult(canonical: String, declared: String) r: String
```

| Branch:file | Function | Reads today | Change |
|---|---|---|---|
| `safety/foundation:typechecker/ownership_rules.seen` | `effectiveParameterConvention` | written word, `""` -> `borrow` | keep for the unmigrated `@move` path; new accessors above |
| `safety/borrow:typechecker/borrow_checker.seen` | `bcCalleeFromFunction` | `parameterConvention(parameter)`, `functionReceiverConvention(function)`, `functionReturnConvention(function)` from the AST | wrap each in the accessor (3 lines) |
| same | `bcCalleeFromRegistryUncached` | `registry.callParameterOwnership`, `receiver_convention`/`return_convention` decorators; mutate/store heuristics for unmigrated callees | accessor for each; heuristics only for callees without a body |
| same | `bcCheckFunction` | receiver and parameter kinds from the AST words, `""` -> `borrow` | accessor (2 lines) |
| same | `bcEnterForLoop`, `bcBindInner` | `statementIsRefLoop`, `statementIsRefBinding` | E2: also exclusive when the body mutates through the binding (local pre-scan) |
| same | `bcCheckFunctionValue`, `bcEvalArgumentWithExpectation` | function type of a named function from its written words | use the solved signature (E4) |
| `safety/borrow:typechecker/ownership_checker.seen` | `ownFunction` | `ownParameterConvention(typeName prefix)`, `receiver_convention` decorator | accessor (2 lines) |
| same | `ownArgumentsTyped` -> `local_types.seen` `localArgumentTransfers` | `effectiveParameterConvention(declared, level)` | accessor |
| `safety/borrow:typechecker/lexical_semantic.seen` | `registerSemanticFunction` | records the written word per parameter | unchanged (records what was written; the table is separate) |
| `safety/drop:codegen/ir_decl_items.seen` | `registerFunctionBorrowMetadataIntoStateImpl` | `declaredParameterConventionImpl(rawTypeName)` | accessor keyed by module identity and local function name |
| `safety/links:codegen/ir_decl_registration_driver.seen`, `ir_link_gen.seen` | `registerLinkableClass` on `@linkable` | decorator | also every class in the solved linkable set (E7) |
| `safety/links:typechecker/lexical_semantic.seen` | link-target checks (L1) | `registry.hasDecorator(identity, "linkable")` | solved linkable set |

### 1.10 Examples

Mutating method and a parameter that is kept:

```seen
class Cart {
    var items: Array<Item>
    var total: Int

    fun add(item: Item) {                 // inferred: ref this, own item
        this.total += item.price
        this.items.push(item)
    }
    fun count() r: Int { return this.items.length() }   // inferred: borrow this
}
```

```kotlin
class Cart(val items: MutableList<Item> = mutableListOf(), var total: Int = 0) {
    fun add(item: Item) { total += item.price; items.add(item) }
    fun count() = items.size
}
```

```rust
struct Cart { items: Vec<Item>, total: i64 }
impl Cart {
    fn add(&mut self, item: Item) { self.total += item.price; self.items.push(item); }
    fn count(&self) -> usize { self.items.len() }
}
```

Two elements of one array (corpus `two_mut_elements`): Seen writes
`fun transfer(from: Account, to: Account, amount: Int) r: Bool` and calls
`transfer(accounts[a], accounts[b], x)`; both parameters are inferred `ref`
and the call gets one `a != b` check (A4). Kotlin is the same text. Rust needs
`&mut` twice plus a `split_at_mut` helper (`workaround.rs`: 11 reference
sigils, 43 lines against Seen's 33 and Kotlin's 27).

## 2. Strings and small immutable values (E6)

### 2.1 Decision

`String` is a **value type**: using it where ownership is needed and using it
again later is an implicit copy, never `E_OWNERSHIP_USE_AFTER_MOVE`. The copy
is O(1): strings are immutable (there is no in-place mutation API; mutable
text is `StringBuilder`), so copies share one buffer with a reference count.
`.clone()` stays legal and means the same copy.

The same applies to two user-defined kinds, with no annotation:

- `data struct P(name: String, age: Int)` (inline, immutable): copy is a
  memberwise copy plus one increment per value field.
- a `class` whose fields are all `let` and all `Copy` or value types, with no
  user `drop`, not `@c_resource`, not a link target: it is an **immutable
  value class**. Copy increments a refcount in an 8-byte header on the object.
  This is Kotlin's `data class` feel: share freely, never clone. Immutability
  rules out aliased mutation, and an immutable graph built only from existing
  values cannot form a cycle, so refcounting cannot leak. `@share` on such a
  class stays legal and is now implied.

For the checkers a value type behaves like `Copy` (no moves, no loans for
bindings of it; `ownershipTypeIsCopy` answers 1 for checkers through a new
lifecycle property `Value`). The difference is only in codegen: a copy is a
retain and a drop is a release.

### 2.2 Representation and cost

`SeenString` stays `{ int64_t len; char* data; }` (`seen_runtime/seen_runtime.h`),
so the C ABI of every runtime function and extern is unchanged. The word at
`data - 8` is a header:

| Header value | Meaning |
|---|---|
| `INT64_MIN` | static (string literal or rodata): never freed, copy is free |
| `INT64_MIN + 1` | region-owned: freed with its region (R2), copy is free, escape is `E_REGION_ESCAPE` as today |
| `>= 1` | heap, reference count |

| Operation | Cost | Rust equivalent |
|---|---|---|
| move (source dead afterwards) | 16-byte copy, no refcount traffic | same |
| implicit copy | one relaxed atomic increment (skipped for static/region) | `.clone()`: allocate + `memcpy` |
| drop | load header; if 1, free without an atomic; if static/region, nothing; else one atomic decrement | `free` |
| literal | no allocation (header emitted in rodata) | `&'static str`, or allocate for `String` |
| memory | 8 bytes per heap string | 0 (capacity word instead) |

The drop fast path is sound because a count of 1 means this is the only copy,
so no other thread can be incrementing it concurrently. Whether a "move" or a
"copy" is emitted is decided by codegen with the same pure liveness function
the reference check uses (`safety/borrow:typechecker/liveness.seen`
`computeFunctionLiveness`): a use of a binding that is its last use on every
path moves; otherwise it retains. This keeps the "checker and codegen decide
alike" rule of 3.9 without a checker-to-codegen channel.

Runtime changes: every function that allocates string data
(`seen_runtime_alloc_pool_chars`, the `seen_pool_alloc(len + 1)` sites,
`seen_str_concat_ss`, substring, interpolation, conversions) allocates
`len + 1 + 8` and sets the header to 1; functions that return an input
unchanged (`seen_str_concat_ss` with an empty side) retain it; text arriving
from C (`char*`) is copied into a headered buffer; a C function that returns a
`SeenString` must build it with `seen_string_from_bytes`.
`seen_string_release_owned` (`seen_runtime.c`) becomes the release above,
which also settles open question 1's "it would free a literal today".

### 2.3 Comparison

```seen
fun label(user: User) r: String { return user.name }   // copy = one increment
let names = Array<String>()
names.push(user.name)          // stores a copy; user.name still usable
println(user.name)
```

```kotlin
fun label(user: User) = user.name
names.add(user.name); println(user.name)
```

```rust
fn label(user: &User) -> String { user.name.clone() }   // or -> &str with a lifetime tie
names.push(user.name.clone()); println!("{}", user.name);
```

`Array<T>` and mutable classes stay owned and move, as in Rust; borrow-by-default
parameters mean passing them to a function never moves them, which is where
Rust programs write most of their `&`.

## 3. Inferred annotations (E7)

### 3.1 `@linkable`

A class is linkable iff, anywhere in the compilation, it is the target of
`Link<C>` or `Link<C>?` (field, local, parameter, result or generic argument
type), the argument of `link(x)`, or the argument of a generic parameter
bounded `Linkable` (`Pool<T: Linkable>`, `safety/links:seen_std/src/collections/pool.seen`).
The set is computed in the parent with the convention table (1.2), recorded in
the defining module's fingerprint and in package interfaces (1.3), and fed to
the existing registration (`registerLinkableClass`). Only linkable classes pay
the 8-byte header and the link allocator, exactly as with the opt-in.
Restrictions, each a coded error with a plain fix: a `@repr(C)`/extern class,
an immutable value class (2.1) or a class from a prebuilt artifact that was not
linkable when built cannot become a link target (`E_LINK_TARGET`). `@linkable`
remains accepted, for libraries that want the layout fixed regardless of use.

Soundness: linkability is a per-class layout and allocator property; it is
decided for the whole program before any module is lowered, and stale objects
cannot exist because every object of the class comes from the link allocator.

### 3.2 Implicit `link()`

Where the expected type is `Link<T>` or `Link<T>?` (assignment to a field or
variable of that type, argument, struct-literal field, return, `push` into
`Array<Link<T>>`) and the expression is a **place** of type `T` (owner,
borrow, field or element), `link(place)` is inserted. A fresh temporary is
rejected (`E_LINK_TEMPORARY`: "nothing owns this object, so a link to it
would be stale at once; store it first, for example in a Pool"). This is
exactly L1's `link(x)`, which is permitted on owners and borrows, so it adds
no rule. `nodes[i].parent = nodes[(i - 1) / 2]` reads as in Kotlin.

### 3.3 Others reviewed

| Annotation | Decision |
|---|---|
| `ref x = place`, `for ref x in` | inferred (E2) |
| `r: borrow T` | inferred (1.6) |
| `@share` on immutable classes | implied (2.1); still required where a class must be `Share` without being immutable-value (it carries synchronized fields) |
| `own` on a constructor-style parameter | inferred (stored) |
| `unsafe` | never inferred |
| `@move` | obsolete for strict code: every non-`Copy`, non-value type moves |
| `Pool<T>.new()` | out of scope here; `Pool<T>()` would match `Array<T>()` |

## 4. Sugar that keeps graphs and callbacks Kotlin-like (E8)

- **Auto-deref of links** (L3, planned): `p.parent.sum += 1`.
- **`?.` and smart casts on `Link<T>?`**: `p?.parent` tests null, then does
  the usual generation check; `while p != null { p = p.parent }` smart-casts
  the local exactly like a nullable class. `?.` never hides a stale link: it
  panics `link.stale` like `.` (use `l.isAlive()` or `if let n = l.get()` to
  test). Assigning through `?.` (`node.prev?.next = x`) is allowed and is a
  no-op on null, as in Kotlin.
- **Closure captures are inferred** (C1, already in the model): a
  non-escaping lambda captures read variables shared and written ones
  exclusively, with no capture list. `items.each(|x| total += x.price)`.
- **Escaping closures capture links implicitly.** When an escaping closure
  captures an owned place of a class type that is used again after the
  closure is created, it captures `link(place)` (making the class linkable by
  3.1); if the place is not used again, it is moved in. Decided by the shared
  liveness function, so checker and codegen agree. `button.onClick(||
  state.clicks += 1)` compiles as written; a callback that outlives `state`
  panics `link.stale` naming the capture line. Rust needs
  `Rc<RefCell<State>>`, `Rc::clone` and `move`.
- **`for` element mode inferred** (E2): `for e in entities { e.hp -= 1 }`.
- **Auto-drop** (D1) removes every `.free()`: the corpus legacy programs
  contain 29 manual frees, the new ports none.

## 5. Error messages (E10)

### 5.1 Style guide

1. First line: what cannot happen, in the user's words, naming the variable:
   "cannot use `order` here: it was moved". No rule letters, no "loan".
2. Then **both uses**, each with line:column and the source text, and *why*
   each use needs what it needs. When a convention was inferred, say which
   line made it so ("`save` keeps its argument: line 14 stores it in
   `this.pending`").
3. Last line `help:` with one concrete edit, phrased as an instruction, and at
   most one alternative. Prefer the fix that keeps the program's meaning
   (copy, link, index) over adding words.
4. Never mention lifetimes. Mention a convention word only when writing it is
   the fix.
5. Use the same nouns everywhere: *owner*, *borrow* (read-only), *exclusive
   borrow* (`ref`), *link*, *copy*.

### 5.2 Before and after

1. Use after a move into an inferred `own` parameter (`E_OWNERSHIP_USE_AFTER_MOVE`).
   Before (`ownership_checker.seen` today): `'order' is used after it was
   moved at 9:5; used at 10:13`. After:

   ```text
   error[E_OWNERSHIP_USE_AFTER_MOVE]: cannot use `order` here: it was moved
     9:5   queue.save(order)      `save` keeps its argument (line 14 stores it in this.pending)
     10:13 println(order.id)      reads `order` after it moved
   help: read what you need before line 9 (`let id = order.id`), or keep a link:
         store `Link<Order>` in `pending` instead of `Order`
   ```

2. A mutating function passed where the callback type only reads
   (`E_BORROW_IMMUTABLE`). Before: `function value 'onItem' does not fit
   '(Stats, Int) -> Int'`. After:

   ```text
   error[E_BORROW_IMMUTABLE]: `onItem` changes its `Stats` argument, but `drive` only lets callbacks read it
     21:40 item: (Stats, Int) -> Int   the type gives read-only access
     9:5   stats.total += x            this line in `onItem` changes the argument
   help: write `item: (ref Stats, Int) -> Int` in `drive`, or capture the stats in a lambda instead of passing them
   ```

3. Changing a collection while looping over it (`E_BORROW_CONFLICT`). The
   current text is already close; after:

   ```text
   error[E_BORROW_CONFLICT]: cannot add to `work` while the loop at 12:5 walks it
     12:5  for c in work          the loop reads `work` until line 18
     15:13 work.push(next)        adding may move every element
   help: collect into a second array and append it after the loop, or loop by index (`for i in 0..work.length()`)
   ```

4. Keeping an element that belongs to an array (`E_OWNERSHIP_MOVE_FROM_PLACE`).
   Before: `cannot move out of 'bank.accounts[0]' (passed to 'remember', which
   takes ownership): it is ...`. After:

   ```text
   error[E_OWNERSHIP_MOVE_FROM_PLACE]: `remember` keeps its argument, but `bank.accounts[0]` belongs to `bank.accounts`
     30:14 remember(log, bank.accounts[0])
     24:5  log.push(account)      this line in `remember` keeps it
   help: keep a link instead: make `log` an `Array<Link<Account>>`;
         or take it out with `bank.accounts.remove(0)`
   ```

5. An override that needs more than its trait (`E_CONVENTION_OVERRIDE`).
   Before: none (today a body write through a borrow receiver reports
   `E_BORROW_IMMUTABLE ... declare the method with ref this`, pointing at the
   impl). After:

   ```text
   error[E_CONVENTION_OVERRIDE]: `FileLog.write` changes `this`, but the trait method `Log.write` only reads it
     31:9  this.count += 1        changes the receiver
     4:5   fun write(line: String)   declared in trait `Log`, which other packages may implement
   help: write `fun write(ref this, line: String)` in trait `Log`
   ```

Runtime panics follow the same shape: `link.stale: the Observer that
`subject.observers[1]` linked to was destroyed at 41:9; read here at 22:13`.

## 6. Conciseness metric and baseline

### 6.1 Metric

`tests/safety_corpus/conciseness.py` counts, per program: non-blank,
non-comment lines (`loc`); convention words (`conv`; Rust: `&`/`&mut` sigils);
lifetime annotations; explicit copies; `unsafe`; annotations; manual frees;
and indirection tokens that exist only to share or check references (`indir`:
Seen `Link<`/`link(`/`Pool<`, Rust `Rc`/`RefCell`/`Weak`/`Cell`/`.borrow()`/
`.borrow_mut()`/`.upgrade()`/`.unwrap()`/`.get()`/`.set(`, Kotlin
`lateinit`/`!!`). Versions:

- `seen-legacy`: `safe/<p>/main.seen` on `safety/corpus`, today's aliasing
  style with manual `.free()` (rejected by the new rules).
- `seen-explicit`: `tests/safety_corpus/seen_explicit/`, the same programs
  for the new rules as designed before this document (every convention word,
  `@linkable`, `link()`), written idiomatically (ranges, `+=`, void `main`).
- `seen-inferred`: the same with E1-E8. These sources are now the measured
  corpus, `tests/safety_corpus/safe/<p>/main.seen`; the former
  `seen_inferred/` copies were byte-identical and have been removed.
- `kotlin`: `tests/safety_corpus/kotlin/`, idiomatic Kotlin, compiled with
  Kotlin 2.4.10 and checked by `kotlin/run_kotlin.sh` (10/10 print the
  expected checksum).
- `rust`: `safe/<p>/workaround.rs` on `safety/corpus` (compiles, 10/10 pass
  per `results.md`).

No version written for the rules on `safety/ownership`, `safety/borrow` or
`safety/links` exists for the corpus programs (those branches have their own
tests, e.g. `safety/links:tests/memory/test_link_observer.seen`, which already
omit receiver words), so `seen-explicit` was written here. Neither Seen port
has been compiled.

Run: `python3 tests/safety_corpus/conciseness.py --corpus <dir with safe/>`.

### 6.2 Baseline (2026-11-11)

| version | loc | conv | life | clone | unsafe | annot | free | indir |
|---|---|---|---|---|---|---|---|---|
| seen-legacy | 521 | 0 | 0 | 0 | 0 | 0 | 29 | 0 |
| seen-explicit | 421 | 18 | 0 | 0 | 0 | 7 | 0 | 30 |
| seen-inferred | 413 | 2 | 0 | 0 | 0 | 0 | 0 | 21 |
| kotlin | 359 | 0 | 0 | 0 | 0 | 0 | 0 | 1 |
| rust | 481 | 57 | 0 | 16 | 0 | 0 | 0 | 120 |

Lines relative to Kotlin: seen-inferred **+15%**, seen-explicit +17%,
rust +34%, seen-legacy +45%. Seen-inferred is 14% below Rust.

| program | seen-legacy | seen-explicit | seen-inferred | kotlin | rust |
|---|---|---|---|---|---|
| cache_ref_while_insert | 43 | 37 | 36 | 31 | 43 |
| callback_mutating_state | 48 | 43 | 43 | 39 | 41 |
| doubly_linked_list | 75 | 57 | 56 | 50 | 74 |
| entities_cross_refs | 45 | 37 | 36 | 28 | 37 |
| graph_cycles | 52 | 41 | 40 | 35 | 42 |
| method_during_iteration | 49 | 39 | 39 | 35 | 41 |
| observer | 52 | 44 | 42 | 37 | 50 |
| self_referential | 58 | 46 | 45 | 38 | 55 |
| tree_parent_pointers | 57 | 44 | 43 | 39 | 55 |
| two_mut_elements | 42 | 33 | 33 | 27 | 43 |

### 6.3 Reading the numbers honestly

- **Target "within ~10% of Kotlin" is not met** (+15%). Attribution of the
  54-line gap, by inspection of each pair:

  | Cause | Lines | Safety-related? |
  |---|---|---|
  | class declarations: Seen writes one field per line in a body, Kotlin uses a primary constructor (`class Blob(val key: Int, var size: Int, var hits: Int)`) | ~36 | no |
  | building a list from an index: Kotlin `List(n) { ... }`, Seen a 3-line loop | ~12 | no |
  | ownership itself: a `Pool` field and `destroy` call (doubly linked list), `let handle = link(blob)`, `if let` on a nullable link where Kotlin uses `lateinit`, the index loop of `method_during_iteration` | ~8 | yes |
  | Kotlin one-liners elsewhere | ~-2 | — |

  So the safety model costs about 8 lines over 359 (2%) once E1-E8 are in;
  the rest is general syntax. Two non-safety items would bring Seen to about
  +2%: primary-constructor class headers (Seen already has the form for
  `data struct Color(r: Int, g: Int, b: Int)`) and an `Array(n) { i -> ... }`
  builder. They belong to the language roadmap, not to this work item; they
  are listed for the coordinator.
- **Convention words**: 18 -> 2 in the corpus. The two left are the
  `(ref Stats, Int) -> Int` callback types (1.4). Rust needs 57 reference
  sigils on the same programs.
- **Zero lifetimes, zero `unsafe`, zero `.clone()`** in every Seen version.
  The corpus never copies a string after storing it, so E6's effect does not
  show here; it shows in the ownership fixtures (`use_after_move_string.seen`
  becomes valid) and in string-heavy code such as the compiler itself.
- **Indirection**: Seen-inferred keeps 21 tokens (`Link<` in field and
  collection types, `Pool<`, two `link(` without an expected type); Rust needs
  120 (`Rc`, `RefCell`, `Weak`, `borrow_mut`, `upgrade`, `unwrap`, `Cell`).
- `seen-explicit` is already shorter than `seen-legacy` mostly because of
  auto-drop (29 `.free()` lines and their loops) and idiomatic ranges; the
  legacy files predate both choices, so that comparison flatters the new rules.

### 6.4 After the concise syntax (branch `safety/concise`)

The two non-safety causes of 6.3 are implemented (language guide, "Class
headers" and "Sized array builder"): primary-constructor class headers with
field defaults, positional construction (which already existed), the sized
builder `Array<T>(n) { i -> ... }`, and `= expr` bodies. The
`seen_inferred/` programs were rewritten with them, keeping every safety
word and the Kotlin programs' structure (a builder only where Kotlin uses
`List(n) { }`, header lines up to 120 columns, otherwise body fields with
defaults as in Kotlin):

| version | loc | vs Kotlin |
|---|---|---|
| seen-inferred (before) | 413 | +15% |
| seen-inferred (concise) | 354 | -1% |
| kotlin | 359 | 0 |
| rust | 481 | +34% |

Per program, Seen is shorter than Kotlin on 4 programs, equal on 5, and two
lines longer on `doubly_linked_list` (the `Pool` field and `destroy` call of
6.3). The remaining safety cost is the same ~8 lines; it is now paid for by
Seen's one-line `if let ... else` and headers whose defaults replace Kotlin's
body initializers.

Compiled with the `safety/concise` compiler (no links, so `Link<T>` was
replaced by `T` and `link(x)` by `x` in a scratch copy): `two_mut_elements`,
`method_during_iteration`, `callback_mutating_state` (callback types without
`ref`), `cache_ref_while_insert`, `graph_cycles` and `observer` print the
expected checksum. `doubly_linked_list` and `entities_cross_refs` need `Pool`
and `if let`; `tree_parent_pointers` crashes on `p != null` for a null class
field and `self_referential` hits an array-literal element codegen bug; both
also fail with the pre-change compiler and are not caused by the new forms.

## 7. Implementation plan

Parallel work items, each small enough to start now. "Stub" means the
two-phase new-module bootstrap of `docs/bootstrap.md`, done through the
foundation item's stub interface (`docs/design/safety-stub-interfaces.md`,
tag `safety-stubs`), as was done for `liveness.seen` and `local_types.seen`.

| Id | Item | Files | Tests | Depends on |
|---|---|---|---|---|
| **I0** | Stub module `typechecker/convention_inference.seen` with the interface below; accessors in `ownership_rules.seen` returning the written word or `"borrow"` | foundation-owned stub; `ownership_rules.seen` | `compiler_seen/tests/safety_stub_interfaces.seen` additions | none (first) |
| **I1** | Summary extraction: one walk per function over the full AST using `placePathOf`/`placeRoot`, the binding kind table and `LocalTypeTable`; emits the text summary of 1.2; the summary cache | `typechecker/convention_inference.seen` | `tests/memory/test_convention_summary.seen` (golden summaries for recursion, mutual recursion, derived bindings, built-in mutators, stores, returns, closures) | I0, T1 (`local_types.seen`, safety/ownership) |
| **I2** | Solver and table: SCC worklist, least fixed point, global table set in the parent; closed-world trait join; linkable set (E7) | `convention_inference.seen`; call sites after `registerLexicalSemanticAggregateDomains` in compile, check, isolated-graph and JIT paths of `main_compiler.seen` | unit test of the pure solver; `tests/fixtures/safety-infer/happy/*.seen` (each corpus `seen_inferred` program checks clean) | I0 (I1 for real input) |
| **I3** | Consumers: switch every row of the 1.9 table to the accessors | `borrow_checker.seen`, `ownership_checker.seen`, `local_types.seen`, `ir_decl_items.seen`, `ir_decl_registration_driver.seen`, links `lexical_semantic.seen` | existing contracts stay green; `tests/fixtures/safety-infer/invalid/` (explicit weaker word, override conformance, extern without words, mixed result) | I0 (one-line changes per site; mergeable before I2 because the stub returns today's answer) |
| **I4** | Interface and tooling: `decl-v4` fingerprint, registry hash, `interface.index.tsv` column, `--explain-conventions`, `--write-conventions`, `W_CONVENTION_CHANGED` snapshot | `main_compiler.seen` (`moduleDeclarationFingerprint`, CLI), package client interface writer | `tests/misc_root_tests/seen_convention_interface_contract.sh`: editing a body flips `borrow` to `own` and rebuilds the caller; explain output golden | I2 |
| **I5** | Local mode inference E2 and mode-polymorphic accessors E5; result inference | `borrow_checker.seen` (`bcBindInner`, `bcEnterForLoop`, `bcEvalCall`, `bcCheckReturn`) | `tests/fixtures/safety-borrow/happy/inferred_ref_loop.seen`, `accessor_both_modes.seen`; invalid mixed return | I3 |
| **I6** | String value semantics: header, retain/release, literal headers in rodata, `Value` lifecycle property, move-or-retain by liveness, drop glue | `seen_runtime/seen_runtime.c`/`.h` (byte-exact edits), `codegen/ir_string_emit.seen`, `ir_string_collect*.seen`, `ir_string_concat_emit.seen`, `ir_string_interp_gen.seen`, `safety/drop:codegen/ir_drop_glue.seen`, `semantic_registry.seen` `semanticBuiltinLifecycleProperty` | C contract test for headers and the count-1 fast path; `tests/memory/test_string_value.seen` with `memoryStats()` (no leak, no double free, literals never freed); ASan run; benchmark gate vs today | independent; drop glue part after safety/drop |
| **I7** | Immutable value classes and `data struct` copies | `semantic_registry.seen` lifecycle derivation; `ir_class_constructor_gen.seen` header; drop glue | `tests/memory/test_value_class.seen` | I6 |
| **I8** | Linkable inference and implicit `link()` coercion | links `ir_link_gen.seen`, `ir_decl_registration_driver.seen`, `lexical_semantic.seen` (L1 checks), coercion in `local_types.seen` expected-type resolution and links `ir_expr_driver.seen` | `tests/memory/test_link_*` without `@linkable`; invalid `E_LINK_TEMPORARY`, `E_LINK_TARGET` (repr C, prebuilt) | I2 for the set; coercion independent |
| **I9** | Diagnostics pass: section 5 texts; the inferred-convention "because line N" note needs I2's reason records | `ownership_checker.seen` (`ownReport*`), `borrow_checker.seen` (`bcReport*`, `bcImmutableHelp`, `bcConflictHelp`), `docs/errors.md` | `EXPECT-TEXT` lines in the five fixtures of 5.2 | independent for wording; I2 for reasons |
| **I10** | Phase 2 footprints (E9) | `convention_inference.seen`, `borrow_checker.seen` call loans | `method_during_iteration` original form accepted; conflict when footprints overlap | I2, I3 |

Interface of I0 (all pure except the setter, which runs once in the parent):

```seen
fun conventionSummaryOfModule(program: ProgramNode, moduleName: String, registry: SemanticDeclarationRegistry, localTypes: LocalTypeTable) r: String
fun solveConventions(summaries: Array<String>) r: Void          // fills the table
fun inferredConvention(canonical: String, slot: Int) r: String   // slot -1 receiver, -2 result; "" when none
fun inferredConventionReason(canonical: String, slot: Int) r: String
fun classIsInferredLinkable(canonical: String) r: Bool
fun inferredInterfaceText(moduleName: String) r: String          // for decl-v4 and interface.index.tsv
```

Suggested tracks: (1) I0 -> I3 now (cheap, unblocks everyone); (2) I1 -> I2
-> I4; (3) I6 -> I7; (4) I8; (5) I9; then I5 and I10.

## 8. Conflicts with work in progress on other branches

These fixtures and rules assert behaviour that the decisions above change.
They should be rewritten (keep the negative test by writing the explicit
word), not deleted:

| Branch: file | Today | After these decisions | Redirect |
|---|---|---|---|
| `safety/borrow:tests/fixtures/safety-borrow/invalid/immutable_borrow_receiver.seen` | `bump()` writing `this.count` without `ref this` is `E_BORROW_IMMUTABLE` | valid (inferred `ref this`) | write `fun bump(borrow this)` to keep the error |
| `.../invalid/immutable_borrow_param.seen` | write through unannotated `account` is an error | valid (inferred `ref`) | write `borrow account` |
| `.../invalid/immutable_loop_variable.seen` | `for account in ... { account.balance = 0 }` is an error | valid (inferred `for ref`, E2) | iterate a `borrow` parameter's collection instead |
| `.../invalid/escapes_collection_push.seen` | `E_BORROW_ESCAPES` | `account` inferred `own`; the call then fails with `E_OWNERSHIP_MOVE_FROM_PLACE` | expect the new code, or write `borrow account` to keep `E_BORROW_ESCAPES` |
| `.../happy/mutating_callback.seen` and the help texts in `bcImmutableHelp` ("declare the method with `ref this`") | explicit `ref` on `add`, `drive` | still valid; words become optional; help must not ask for words inference would supply | I9 |
| `safety/ownership:tests/fixtures/safety-own/invalid/use_after_move_string.seen` | `String` moves: `E_OWNERSHIP_USE_AFTER_MOVE` | valid (value type, E6) | use a class instead of `String` |
| `safety/ownership:tests/fixtures/safety-own/invalid/store_borrowed_parameter.seen` | storing an unannotated (borrow) parameter is `E_OWNERSHIP_MOVE_FROM_PLACE` | `item` inferred `own`; `keep(items, item)` with a local owner is valid | write `borrow item` |
| `safety/foundation` shared-kernel decision "unannotated parameter is `borrow` for ALL callees" (`effectiveParameterConvention`) | `""` -> `borrow` | `""` -> inferred, falling back to `borrow` only when there is no body | keep the function for the old `@move` path; add the accessors (I0) |
| `memory-safety-model.md` O4 last sentence, open questions 1, 2, 4 | conventions never inferred; String owned; `ref this` declared; `@linkable` opt-in | superseded here | coordinator to accept or reject this document |
| `safety/links` codegen `registerLinkableClass` only on the decorator; L1 errors "declare it with @linkable" | opt-in | inferred set; the L1 message must not tell users to add `@linkable` | I8 |
| `safety/borrow:borrow_checker.seen` `bcBuiltinMethodMutates`/`bcBuiltinMethodStores` heuristics for unmigrated callees | name-based guesses | needed only for callees without a body | I3 |
| `safety/drop` `ir_decl_items.seen` decides `own` from the written prefix | written word only | accessor | I3; until then inferred-`own` parameters would not be moved at call sites, so drop mode must not be enabled for a program that relies on inferred `own` before I3 lands |

Nothing here asks a branch to weaken a check. Every change either accepts a
program whose conventions are now inferred and checked, or moves a negative
test to the explicit word that still produces the same error.

## 9. Rejected alternatives

- **Infer nothing, generate words with a fix-it** (open question 2's
  recommendation): keeps 18 words in the corpus and every Rust-like
  annotation in real code; fails the owner requirement.
- **Infer conventions only within a module**: cross-module calls are the
  common case in a 50-module program; a module-local rule would force words
  exactly at module boundaries, where readers look first.
- **Deep-copy strings on implicit copy**: never slower than Rust's `.clone()`,
  but getters returning a field would allocate on every call, where Kotlin and
  Rust's `&str` do not.
- **Non-atomic string refcounts**: unsound once two copies are sent to two
  tasks; the count-1 fast path recovers most of the cost.
- **Every class linkable**: 8 bytes and type-stable storage for every object;
  inference gives the same convenience at the opt-in's cost.

## 10. Addendum: stdlib migration findings F6, F7, F10, F11

Source: `safety/stdlib:docs/design/safety-migration-findings.md` (read
2026-11-12). Same decision rule: beat Rust on a fair comparison, stay
Kotlin-concise, no legacy mode. Line references are to `safety/stdlib` unless
another branch is named.

### 10.1 F6: lookups that return a stored value

**Decision: a lookup returns a borrowed nullable, `V?`, not `Option<V>`.**
Kotlin's `map[key]` is `V?`; the same shape works under second-class borrows
because a borrowed `V?` is a borrow *or* null, never a container holding a
borrow. Nothing is materialised, so B2 is untouched.

```seen
fun get(key: K) r: V? {                       // inferred r: borrow V?
    let i = this.findIndex(key)
    if i < 0 { return null }
    return this.entries[i].value
}

if let user = users.get(id) { println(user.name) }     // shared borrow of users in the block
let age = ages.get(name) ?? 0                           // Int: a copy, no loan
users.get(id)?.visits += 1                              // exclusive mode (E5), no get_mut
```

```kotlin
users[id]?.let { println(it.name) };  val age = ages[name] ?: 0;  users[id]?.visits += 1
```

```rust
if let Some(user) = users.get(&id) { println!("{}", user.name); }
let age = *ages.get(&name).unwrap_or(&0);
if let Some(u) = users.get_mut(&id) { u.visits += 1; }
```

Rules (checker):

1. **Result inference covers null.** E1's result rule (1.6) treats `return
   null` as compatible with places: every non-null return is a place rooted in
   the receiver or a borrow/ref parameter, so the result is `r: borrow V?`.
   Written spelling `r: borrow V?` stays legal.
2. **Binding kinds.** In the 3.9 table, a call returning `borrow T?` is a borrow
   (shape 1 with `callReturnsBorrow`, as for `borrow T`). `if let v = call()`,
   `when` patterns and `?.` chains bind or use that borrow; its liveness is the
   block or the expression. `x ?? y` merges its arms with `bindingKindMerge`:
   for `Copy` and value types both arms are copies (no loan, so `?? 0` and
   `?? ""` just work); for owned types a borrowed left arm with a fresh right
   arm is `E_BORROW_MIXED_INIT`, with help "use `getOrInsert(key) { ... }` to
   store the default, or copy the found value".
3. **Results tied to several roots (the `getOrDefault` half of F6).** B4 is
   widened: a function with a receiver may return a place rooted in its
   receiver **or** in any of its `borrow`/`ref` parameters; the call then loans
   every such root, exactly as B4 already does for receiver-less functions.
   `fun getOrDefault(key: K, default: V) r: V { ... return default }` is
   accepted with no annotation. Rust needs one named lifetime on both inputs;
   Seen needs none. Sound for the same reason as B4: the caller holds loans on
   all possible roots for the result's live range.
4. **Copy and value types** (`V` = `Int`, `String`, `data struct`, value
   classes): a borrowed result is read as a copy at the call site, so `let n =
   counts.get("a") ?? 0` creates no loan. This is decided per instantiation,
   since `V` is generic.
5. **F8 is fixed on the way:** built-in `Array.get(i)` classifies like `a[i]`
   (a borrow of the element), never as a fresh owner
   (`local_types.seen`/`ownership_checker.seen` builtin result table).

Library shape: `HashMap`, `Map`, `StringHashMap`, `BTreeMap`, `HashSet`
lookups and `list_utils.getOrDefault` return `V?`; `remove` returns an owned
`V?` (moved out, nullable). To keep call sites unchanged, the stdlib adds
extension shims on nullable values in `core/prelude.seen`
(`isSome`, `isNone`, `unwrap`, `expect`, `unwrapOr`); on a borrowed `V?` they
return borrows. `Option<T>` stays for owned optional values but must stop
filling the empty case with `__default<T>()` (`core/option.seen` `New`),
which manufactures a fake owner that drop would free: its `value` becomes
`T?`.

Not chosen: a callback form `map.with(key) { v -> ... }` (needs capturing
closures, more nesting, and adds nothing that `if let` lacks); a borrowed
`Option<V>`/`Result<V, E>` (a library enum holding a borrow is a `@view` type,
open question 10; F15's `SecretBytes.reveal` needs exactly that, or a
non-escaping `reveal { bytes -> }` once capturing closures lower, and until
then returns a borrowed `Bytes?` with the error reported by a separate
`revealError()`).

### 10.2 F7: containers built on "logical length plus aliasing"

The pattern: `Vec` keeps dead elements past `length` and reuses them,
copies elements to grow (`vec.seen` `tryReserve`, `pop`, `clear`); `BTreeMap`
shifts with `set(i, get(i - 1))` (`btree_map.seen` `insertEntryAt`,
`removeEntryAt`) and edits by `get`/modify/`set`; `HashMap` copies its
vectors into `var` locals and writes them back (`hash_map.seen` `tryInsert`);
`Option`/`Vec` fill slots with `__default<T>()`. Every one duplicates an owned
element, which is a double free under auto-drop.

**Decision: containers keep the invariant "every live slot holds exactly one
owned element and nothing else does", and move elements only through
primitives that relocate without duplicating.** The C runtime array is the
trusted base (as Rust's `RawVec` and `ptr::copy` are inside its standard
library); every Seen-level container is safe code on top.

Primitives (built-in methods of `Array<T>`, lowered to the runtime; the
three intrinsics are F1's):

| Primitive | Meaning |
|---|---|
| `a.push(v)`, `a.pop()`, `a.remove(i)` | exist |
| `a.insert(i, v)` | shift right by `memmove`, store `v` (relocation, not copy) |
| `a.swap(i, j)` | exchange two slots |
| `a.truncate(n)`, `a.clear()` | drop the elements past `n` / all of them |
| `a.reserve(n)`, `a.tryReserve(n) r: Result<Unit, AllocError>` | grow capacity; the runtime relocates the buffer bitwise, nothing is dropped twice |
| `for x in a.drain()` | consuming iteration: each element is moved out, the array ends empty |
| `take(ref slot)`, `replace(ref slot, new)`, `swap(ref a, ref b)` | F1 intrinsics, safe code |

Safe structures:

- **`Vec<T>`** is a thin wrapper over `Array<T>` with `data.length() ==
  length` always (or `Vec<T>` becomes an alias of `Array<T>`, which removes
  the duplicate type entirely; recommended). `push` = `data.push`, `pop` =
  `data.pop()`, `clear` = `data.clear()`, `get(i)` = `return this.data[i]`
  (inferred `r: borrow T`, mode-polymorphic, so no `getMut`), `set(i, v)` =
  `this.data[i] = v` (drops the old element), growth = `data.tryReserve(n)`,
  `toArray()` exists only where `T` is `Copy` or a value type; owned elements
  use the consuming `intoArray()` (`own this`, inferred).
- **`BTreeMap`**: `insertEntryAt` = `this.entries.insert(index, entry)`,
  `removeEntryAt` = `return this.entries.remove(index)`, updating an existing
  key = `this.entries[i].value = value`. Same O(n) shifting as today, one
  `memmove` instead of n get/set pairs.
- **`HashMap`**: write through the field place
  (`this.fallbackValues[i] = value`); E2 makes `let values =
  this.fallbackValues` an exclusive borrow when it is written, so the
  copy-out/write-back pairs disappear without new words. Resize moves the
  old table out and reinserts by consuming iteration:
  `let old = replace(this.buckets, Array<Bucket<K, V>?>(capacity * 2))` then
  `for bucket in old.drain() { if let b = bucket { this.place(b) } }`. Empty
  buckets are `null`, not `__default<T>()`.
- **`__default<T>()`** is legal only for `Copy` `T` in safe code; for any
  other `T` it needs `unsafe` (it creates a value nobody constructed).

Compared with Rust: identical algorithms and costs, no `unsafe` in the
container code (Rust's `Vec`, `VecDeque` and `HashMap` internals are mostly
`unsafe`), and no `get`/`get_mut` duplication.

### 10.3 F10: generic extension functions

Existing generics put type parameters after the declared name (`fun
max<T>(a: T, b: T)`, `class Stack<T>`). For extension functions:

**Decision: the receiver's type parameters are declared implicitly.** In
`fun Option<T>.expect(message: String) r: T`, a type argument of the receiver
type that is a bare name and does not resolve to a type in scope declares a
type parameter of the function, exactly as the methods inside `class
Option<T>` see `T`. A name that resolves to a type is that type (`fun
Array<Int>.sum()` is concrete). Further type parameters of the function go
after its name, as everywhere else: `fun Option<T>.map<U>(f: (T) -> U) r:
Option<U>`. Bounds go on the receiver argument: `fun Array<T: Ord>.max() r:
T`. This is more concise than both Kotlin (`fun <T> Option<T>.expect`) and
Rust (`impl<T> Option<T> { fn expect }`).

Typo guard: the implicit parameter must be used consistently, and a
receiver argument name that is neither a type in scope nor used elsewhere in
the signature or body gets `W_EXTENSION_TYPE_PARAMETER` ("`Usr` is not a type
here, so it is a type parameter; did you mean `User`?").

`fun <T> List<T>.isEmpty()` (Kotlin order, used by
`collections/list_utils.seen` and `core/prelude.seen`) stays accepted as a
synonym once the frozen seed parses it (10.4) and is rewritten to the
implicit form by the formatter; until then those two files are the only
users, and neither is imported by the compiler.

The implicit form needs no seed refresh: the seed already parses `fun
Option<T>.expect` (it is how `core/prelude.seen` was written before). Only the
checker changes: the function's generic names are collected at
`lexical_semantic.seen` `semanticDecoratorGenericNames` (called where
`functionGenericNames` is built, around line 1621) and must also include the
implicit receiver parameters; `local_types.seen` extension-receiver
resolution (safety/ownership 6be1c28c) must bind them the same way.

### 10.4 F11: refreshing the frozen seed

**Inference makes the refresh non-urgent.** With E1-E2 and the result rule,
the compiler's own sources need no `ref this`, `r: borrow T` or `for ref` at
all; the only spellings ordinary migrated compiler code could still need are
words on `extern` parameters of non-Copy types (parameter conventions, which
the seed already parses, `real_parser.seen:2827-2840`, to be confirmed by
probe), conventions inside written function types, and `ref this` on
open-world trait methods (the compiler has no such traits). So the order is:
land inference (I0-I3) first and migrate compiler modules without words;
refresh the seed once, at a stable point, to make the full syntax available
and to retire the frozen-IR adapters.

**Interim rule until the refresh.** In modules the seed compiles, an
unavoidable word is written as the internal decorator the parser already
produces (`@receiver_convention(ref)`, `@return_convention(borrow)`;
F11 probe `p4.seen` shows the seed and the current compiler accept them and
the checkers read them). The release gate
(`tests/misc_root_tests/seen_safety_migration_release_gate.sh`) gains a check
that no `compiler_seen/` or `seen_std/` source contains either decorator, so
they cannot survive the refresh.

**What must be in the seed's source commit** (all on main, built by the
current seed through the normal tiers):

1. The complete parser surface (`safety/parser`, contract
   `docs/design/safety-syntax-ast.md`): receiver conventions without a type,
   `r: borrow T`/`r: ref T`, `ref x =`, `for ref x in`, conventions in
   function types, `Link<T>`/`Link<T>?`, `outside { }`, `promote(x)`, and the
   `fun <T> R.name` synonym of 10.3, in all six keyword languages.
2. Every new compiler module as at least its stub (the two-phase rule in
   CLAUDE.md): `liveness`, `local_types`, `ownership_checker`,
   `borrow_checker`, `safety_mode`, `ownership_rules`, `unsafe_checker`,
   `convention_inference` (I0), `ir_drop_glue`, `ir_link_gen`, and any other
   module the safety branches add. After the refresh, new modules need only
   one phase again until the next refresh.
3. The F12 codegen fix for `own:`/`ref:` parameters (safety/drop 3c37d28d),
   so the seed itself does not miscompile conventions it now parses.
4. The checkers may be present (stubbed or real); they are gated by the
   migration list, which the seed does not need to agree with: the seed only
   builds Stage 2, and Stage 2 applies the current rules.

**Procedure** (extends `bootstrap/README.md` "Updating the Frozen Compiler"
and `docs/bootstrap.md`; one engineer, one build at a time through
`serial_quick_build.sh`, all with the documented memory caps):

1. Freeze the grammar: no syntax change merges between choosing the source
   commit `S` and committing the seed.
2. `safe_rebuild.sh --tier full` on `S` with the current seed: Stage 1 (old
   seed) -> Stage 2 -> Stage 3, fixed point. Candidate seed `C` = the verified
   output.
3. **Cold-compile check** (the known risk: compilers built from refactored
   sources have hung on 12 modules without an IR cache, CLAUDE.md "Bootstrap
   System"): in a scratch worktree at `S`, install `C` as
   `bootstrap/stage1_frozen` and run the full tier with `--clean-cache`
   inside the hard scope. `C` must finish every module cold within the
   timeout and reach the Stage 2 = Stage 3 fixed point. If it hangs, the
   refresh stops there; the hang is a compiler bug to fix first.
4. **Two-builder agreement**: the Stage 3 produced from the old seed and the
   Stage 3 produced from `C` must be identical
   (`scripts/certify_two_builder_bootstrap.py`,
   `scripts/check_bootstrap_reproducibility.py`).
5. **Syntax probe**: `C` compiles and runs `tests/syntax/safety/*.seen` (all
   six languages) and the `safety-syntax` contract, and builds a scratch
   copy of one compiler module rewritten with `ref this` and `r: borrow T`.
6. **Adapters**: run the prebuild gates with `C`; record which
   `scripts/fix_ir.py` / opt-wrapper byteAt patches still fire. Remove only
   the ones that no longer fire, in a separate commit after the seed lands.
7. **Acceptance**: Stage 2 from `C` passes `scripts/seen_stage1_acceptance.sh`,
   the E2E suite in six languages and the safety contracts.
8. **macOS arm64**: repeat 2-5 on the Mac with the recorded weaker caps
   (ulimit plus hard timeout) to produce `stage1_frozen_macos_arm64` from the
   same `S`; refresh `stage1_frozen_v3` from the same `S` on Linux.
9. Commit in one change: `stage1_frozen`, `stage1_frozen_v3`,
   `stage1_frozen_macos_arm64`, their `.sha256` files, `source_commit.txt` =
   `S`, the `seen-pkg` source snapshot and its hash (the client is
   version-coupled), and the compatibility manifest and hash. The owner
   approves; nothing is pushed by an agent.
10. After the commit: delete the interim decorators from sources, enable the
    release-gate check, and allow the new syntax in compiler modules.

### 10.5 Work items

| Id | Area | Item | Files | Tests | Depends on |
|---|---|---|---|---|---|
| **F6a** | reference check | borrowed nullable results: binding kind, `if let`/`?.`/`??` handling, multi-root B4 results, copy-at-call for Copy/value instantiations | `borrow_checker.seen` (`bcCheckReturn`, `bcReturnRootAllowed`, `bcEvalCall`, `bcInitializerKind`); `ownership_rules.seen` (`bindingKindForInitializer`, `bindingKindMerge` for `??`) | `tests/fixtures/safety-borrow/happy/{nullable_lookup,get_or_default_two_roots,lookup_copy_value}.seen`; invalid `nullable_lookup_mixed_default.seen`, `nullable_lookup_store.seen` (`E_BORROW_ESCAPES`) | none |
| **F6b** | inference | result inference treats `return null` with places as `borrow T?`; exclusive mode on nullable results | `convention_inference.seen` (I1/I2); `borrow_checker.seen` E5 path | `tests/fixtures/safety-infer/happy/map_get_inferred.seen` | I1, F6a |
| **F6c** | ownership checker | F8: `Array.get(i)` is a borrow; borrowed `T?` results are never owners | `ownership_checker.seen` builtin result classification; `local_types.seen` builtin result table | `tests/fixtures/safety-own/invalid/array_get_then_move.seen` | none |
| **F6d** | stdlib | maps and `list_utils` return `V?`; nullable shims in `core/prelude.seen`; `Option.value` becomes `T?` | `seen_std/src/collections/{hash_map,btree_map,map,string_hash_map,hash_set,list_utils}.seen`, `core/option.seen`, `core/prelude.seen` | existing collection tests plus one per map for `?.` and `??` | F6a (F6b to drop the written `r: borrow V?`) |
| **F7a** | ownership checker | F1 intrinsics `take`/`replace`/`swap`; `drain()` consuming iteration; `__default<T>()` requires `Copy` outside `unsafe` | `ownership_checker.seen`, `borrow_checker.seen` (loans of intrinsic arguments), `local_types.seen` result types; codegen `ir_method_call_plan.seen` | `tests/fixtures/safety-own/happy/take_replace_swap.seen`, `drain_moves.seen`; invalid `default_owned.seen` | none |
| **F7b** | codegen/runtime | `Array.insert`, `swap`, `truncate`, `reserve`, `tryReserve`, `drain` lowering; `truncate`/`clear` run element drop glue | `seen_runtime/seen_runtime.c` (byte-exact), `codegen/ir_method_call_plan.seen`, `safety/drop:ir_drop_glue.seen` | `tests/memory/test_array_relocation.seen` with `memoryStats()` (no leak, no double drop) | drop glue for `truncate`/`clear` |
| **F7c** | stdlib | `Vec` as `Array` alias or thin wrapper, `BTreeMap` insert/remove via `insert`/`remove`, `HashMap` field-place writes and `drain` resize | `seen_std/src/collections/{vec,vecdeque,btree_map,hash_map}.seen` | existing suites; drop-mode leak test per container | F7a, F7b, F6d |
| **F10a** | parser / types | implicit receiver type parameters; `W_EXTENSION_TYPE_PARAMETER` | `lexical_semantic.seen` (`semanticDecoratorGenericNames` call site, `resolveSemanticTypeRef`), `local_types.seen` extension receivers | `tests/fixtures/safety-types/extension_generic_implicit.seen`, `extension_concrete_receiver.seen`, warning fixture | none |
| **F10b** | parser | `fun <T> R.name` accepted as a synonym (lands before the refresh, usable after it) | `parser/real_parser.seen` `parseFunctionDeclarationItemInto` | `tests/syntax/` in six languages | none |
| **F11a** | parser / bootstrap | release-gate check against interim decorators; seed-parse probe of parameter conventions | `tests/misc_root_tests/seen_safety_migration_release_gate.sh` | the gate itself | none |
| **F11b** | bootstrap | seed refresh procedure 10.4 steps 1-10 | `bootstrap/*` | steps 3-8 are the verification | safety/parser merged, all stubs (incl. I0), F12 fix, F10b |

Suggested assignment: reference-check owner F6a then F6b's checker half;
ownership-checker owner F6c then F7a; inference owner F6b with I1/I2; parser
owner F10a, F10b, F11a; stdlib owner F6d and F7c; drop/runtime owner F7b;
the seed refresh F11b goes to one engineer once its dependencies are merged.

### 10.6 Effect on the earlier sections

- 1.6 (results) now includes `borrow T?` and multi-root results (10.1).
- Section 8 gains: the `safety/stdlib` migration should stop adding `move` on
  `String` parameters (E6 makes them unnecessary) and should not use the
  interim decorators except where 10.4 allows; `Option.New` and the maps'
  `__default<T>()` fill must change (10.2) before drop mode is enabled for any
  program that uses them.
