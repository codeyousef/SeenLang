# Memory-safety stub interfaces (tag `safety-stubs`)

Internal engineering note for FEL-3125. It lists the modules and entry points
every memory-safety work item codes against, who fills each one in, and what
the bootstrap requires when you touch them. The specification is
`docs/design/memory-safety-model.md`.

## Owner decision: one rule set, no legacy mode

Seen 0.23.0 has exactly one set of memory-safety rules, applied to all code:
user programs, the standard library and the compiler's own sources. There are
no `legacy`/`trusted`/`strict` levels, no `//! safety:` pragma, no
`[project] safety` manifest key, no `--safety=` flag, no
`W_SAFETY_LEGACY_IMPORT` and no `E_SAFETY_MIXED_DROP_MODE`. Code that must
break a rule uses `unsafe`. Do not add any of these knobs.

What remains is an internal, temporary development mechanism (design
section 8), deleted before release:

- `moduleOnUnmigratedList(module)` answers "is this module on the temporary
  not-yet-migrated list?": `true` = on the list (today's behaviour, none of
  your checks), `false` = all rules. There are no safety levels; the level
  API of the first brief (`moduleSafetyLevel`, `safetyLevelLegacy`,
  `safetyLevelStrict` and friends) is deleted and the release gate rejects
  it.
- The list is a table inside `typechecker/safety_mode.seen` naming the
  `compiler_seen` and `seen_std` modules not yet migrated, plus one internal
  switch, `SEEN_INTERNAL_UNMIGRATED_TESTS=1`, set centrally by this
  repository's old-style test runners. Everything else gets all rules.
- `dropModeEnabled()` is true for a program when none of its modules is on
  the list.
- `tests/misc_root_tests/seen_safety_migration_release_gate.sh` is the 0.23.0
  release gate: it fails while the list is non-empty, a runner still
  references the switch, or a removed knob exists. It is expected to fail
  during development and is not in the acceptance list.

State at the `safety-stubs` tag: every module was treated as unmigrated and `dropModeEnabled()` returns `false`, so no checker runs and the
compiler behaves exactly as before.

State on `safety/foundation` after the tag (work items E and S, merge the
branch to get them): the table and the switch are real. A module that is not
off the list gets all rules, so your checker runs on it as soon as it returns
diagnostics. The compiler and the standard library are entirely on the list,
so the self-build is unaffected.

### Working with the migration list

- The list is the block between `// BEGIN UNMIGRATED MODULE LIST` and
  `// END UNMIGRATED MODULE LIST` in `typechecker/safety_mode.seen`, one
  `unmigrated.push("<identity>")` line per module. Identities are
  `seen_compiler.src.<dotted path>` and `seen_std.src.<dotted path>`.
- Migrating a module means making it pass all rules and deleting its line.
- A new compiler or standard-library module written in the old style needs a
  line, or every rule applies to it at once.
- Old-style tests: the runners export `SEEN_INTERNAL_UNMIGRATED_TESTS=1`
  (default, overridable) in `scripts/seen_stage1_acceptance.sh`,
  `scripts/run_capped_regression.sh`, `scripts/ci_required.sh`,
  `scripts/run_ci_acceptance_group.sh` and
  `tests/e2e_multilang/run_all_e2e.sh`; `scripts/run_attested_seen.sh` passes
  it through its clean environment. No test source was edited.
- New memory-safety tests must run with all rules: set
  `SEEN_INTERNAL_UNMIGRATED_TESTS=0` on each compiler invocation, as
  `tests/misc_root_tests/seen_safety_mode_contract.sh` does. Under the capped
  runner the variable is otherwise `1`.
- Invoking a compiler by hand without the variable gives all rules.
- The switch and the drop mode are part of the object cache signature.

### What changed for existing code when E and S landed

One rule is already live for callers that are not on the list: an
unannotated parameter is `borrow`, for every callee, migrated or not
(coordinator decision). `own` and `move` consume everywhere.
`effectiveParameterConvention(declared)` returns that answer. Codegen's
argument preparation uses `callerViewParameterConvention(declared,
callerUnmigrated)`, which keeps the older consume-by-default reading only
when the *caller* is on the list or the switch is set. The `@move`
use-after-move check and codegen's `@move` source-slot clearing do not: they
follow the effective convention (written, else inferred, else `borrow`) for
every caller, so a `@move` value passed to an inferred `borrow` or `ref`
parameter stays with the caller. New checkers must use
`effectiveParameterConvention`.

### Known interim soundness gap

A callee in a module on the unmigrated list is not checked. A checked caller
therefore only *trusts* that such a callee treats its unannotated parameters
as borrows and does not keep or free the argument. Without this trust every
checked program that passes an owned value to the standard library and uses
it again would be rejected until the whole library is migrated. This is the
one known interim soundness gap. It closes when the list is empty, which the
0.23.0 release gate requires.

The reference check narrows the gap for collections (accepted interim
choice, kept until the standard-library collections are migrated): a method
of a type from an unmigrated module whose receiver is unannotated and whose
name says it mutates (`push`, `pop`, `insert`, `remove`, `clear`, `set`,
`sort`, ...; `bcBuiltinMethodMutates`) is treated as `ref this`, and one
whose name says it stores (`push`, `insert`, `set`, `put`, `add`, ...;
`bcBuiltinMethodStores`) takes its borrowing parameters as `own`. So a
library collection cannot be grown while borrowed or iterated, or made to
hold a borrow, before it is migrated. This is stricter than the kernel and
never weaker. Delete it with the list.

### Syntax the frozen seed accepts

Compiler sources are compiled by the frozen seed (`bootstrap/stage1_frozen`,
reports 0.10.1) in the full tier, so they may only use syntax it accepts.
Checked with `check` on both the seed and the current 0.23.0 compiler:

| Syntax | Seed | Current |
|---|---|---|
| `fun f(borrow x: T)`, `ref x: T`, `own x: T`, `move x: T` | accepted | accepted |
| `fun m(ref this: T)` (typed receiver) | accepted | accepted |
| `fun m(ref this)` (receiver without a type) | rejected, `E_TYPE_UNKNOWN` | rejected |
| `fun f(inout x: T)` | rejected | rejected |
| `fun f(x: borrow T)` (convention after the colon) | rejected, unknown type `borrow` | rejected |
| `r: borrow T`, `r: ref T` result | rejected | rejected |
| `ref x = place` | rejected, `E_BINDING_UNKNOWN` | rejected |
| `//` comments | accepted | accepted |
| `unsafe { }` | parsed, then **silently dropped**: no code is emitted for the block (seed IR for `fun f(x: Int) r: Int { var v = x; unsafe { v = v + 40 }; return v }` returns `x`; a body that is one block returns `0`) | accepted |
| `unsafe fun f()` | rejected | accepted |
| `@unsafe fun f()`, `@safe extern fun f()` (decorators) | accepted and lowered normally, decorator ignored (verified: seed IR keeps the body) | accepted |

The convention is a prefix of the parameter name. The design text writes some
examples as `x: borrow T`; that spelling does not exist. Receiver conventions
without a type, borrowed results and `ref x =` are new syntax (work item P)
and cannot appear in compiler sources before the seed refresh. "Accepted"
here means parsed and checked; the seed attaches no meaning to a typed `this`
parameter beyond an ordinary parameter.

Consequence for `unsafe`: until the seed is refreshed, a module the seed
compiles (every compiler source and the standard-library modules the compiler
imports) must not contain an `unsafe { }` block or `unsafe fun`. It may use
`@safe` on pointer-free foreign declarations and `@unsafe` on functions,
which the seed ignores.

## Call sites

`checkLexicalSemanticModule` (`typechecker/lexical_semantic.seen`) runs, after
the existing checks and only when
`not moduleOnUnmigratedList(moduleName)`:

1. `resolveLocalTypes(program, moduleName, file, registry)`; its
   `diagnostics` are reported.
2. `checkOwnershipModule(program, moduleName, file, registry, localTypes)`
3. `checkBorrowsModule(program, moduleName, file, registry, localTypes)`
4. `checkUnsafeModule(program, moduleName, file, registry)`

Each returned `Array<SemanticDiagnostic>` is merged by
`semanticAppendSafetyDiagnostics`, which fails the module. There are no
warnings and no warn-only mode. Build diagnostics
with `SemanticDiagnostic.new(code, message, file, line, column)`.

Arguments: `program` is the module's `ProgramNode`; `moduleName` is its
semantic identity (`semanticNormalizeModuleIdentity` form, the same string
used throughout `SemanticDeclarationRegistry`); `file` is the source path for
diagnostics; `registry` is the complete cross-module declaration registry.

The check may run in a forked worker (`validateLexicalSemanticModulePaths` in
`main_compiler.seen`). Checkers must therefore not rely on mutating the
registry, the AST or any global to pass results to codegen. Codegen decides
ownership questions again through `typechecker/ownership_rules.seen`.

The codegen modules have no call sites yet; their owners add them.

## Modules and entry points

All paths are under `compiler_seen/src/`.

### `typechecker/safety_mode.seen` (work item E, foundation; implemented)

| Function | Meaning |
|---|---|
| `moduleOnUnmigratedList(moduleName: String) r: Bool` | the module is on the temporary list: none of the new checks run |
| `dropModeEnabled() r: Bool` | program frees owned values automatically |
| `safetyUnmigratedTestSwitchOn() r: Bool` | the internal switch is set |
| `safetyUnmigratedModuleCount() r: Int` | lines left on the list |
| `classifyModuleUnmigrated(moduleName: String, path: String) r: Bool` | driver only |
| `setModuleUnmigrated(moduleName: String, unmigrated: Bool) r: Void` | driver only |
| `setDropModeEnabled(enabled: Bool) r: Void` | driver only |
| `safetyCacheSignature() r: String` | drop mode and switch, for cache keys |

Other work items call only `moduleOnUnmigratedList` and `dropModeEnabled`.
The driver classifies every module in `registerLexicalSemanticAggregateDomains`
(`main_compiler.seen`), before the first semantic check and in the parent
process. A module the driver never saw is looked up in the list by identity.

### `typechecker/ownership_rules.seen` (work item S, foundation; implemented)

Pure functions shared by checkers and codegen. Place paths are strings: a
root name then `.field` or `[]` projections (`a`, `a.b`, `a.b[]`); `""` is
"not a place". A path is syntactic: confirm that its root names a binding,
because `Type.member` has the same shape as `local.field`. Binding kinds:
0 unknown, 1 owner, 2 borrow, 3 error "var from a place" (O5), 4 error "arms
disagree" (`E_BORROW_MIXED_INIT`). Initialiser shapes: 0 other, 1 fresh
value, 2 plain name, 3 projection, 4 `if`/`when`.

| Function | Meaning |
|---|---|
| `bindingKindUnknown/Owner/Borrow/MoveFromPlace/Mixed() r: Int` | the kind constants |
| `placePathOf(expression: ParserExpressionNode) r: String` | place path or `""` |
| `placeRoot(path: String) r: String` | root name |
| `placeIsRoot(path: String) r: Bool` | bare local or parameter |
| `placeIsPrefix(prefix: String, path: String) r: Bool` | `path` is `prefix` or projects from it |
| `placesOverlap(left: String, right: String) r: Bool` | one is a prefix of the other |
| `initializerShape(expression: ParserExpressionNode) r: Int` | shape of a `let`/`var` initialiser |
| `initializerArmCount(expression: ParserExpressionNode) r: Int` | value arms of a shape-4 initialiser |
| `initializerArmAt(expression: ParserExpressionNode, index: Int) r: ParserExpressionNode` | one arm's value |
| `initializerArmDiverges(arm: ParserExpressionNode) r: Bool` | arm returns; skip it when merging |
| `bindingKindForInitializer(shape: Int, declaredWithVar: Bool, sourceKind: Int, callReturnsBorrow: Bool) r: Int` | design table 3.9 |
| `bindingKindMerge(left: Int, right: Int) r: Int` | combine `if`/`when` arms |
| `bindingKindForParameter(convention: String) r: Int` | owner for `own`/`move`, borrow for `borrow`/`ref` |
| `effectiveParameterConvention(declared: String) r: String` | `""` is `borrow` for every callee |
| `callerViewParameterConvention(declared: String, callerUnmigrated: Bool) r: String` | only for codegen argument preparation (not `@move` source clearing): the declared word for a caller on the unmigrated list, else the effective convention |
| `callerViewConventionFor(canonical: String, index: Int, declared: String, callerUnmigrated: Bool) r: String` | as above through the convention accessor (written, else inferred, else borrow) |
| `conventionTransfersOwnership(convention: String) r: Bool` | argument is moved into the callee |
| `ownershipTypeIsCopy(registry: SemanticDeclarationRegistry, ownerCanonical: String, typeIdentity: String) r: Int` | 1 Copy, 0 owned, -1 unresolved; `ownerCanonical` is the function or class whose generic parameters are in scope, or `""` |

Limits to know: every element is one path `[]` (rule A4's index
disjointness is the reference check's refinement); `Cast`, `?:` and `??`
initialisers are shape 0 and therefore kind unknown; a projection of a call
result (`f().x`) is shape 3 with path `""`.

### `typechecker/local_types.seen` (work item T1)

| Item | Meaning |
|---|---|
| `class LocalTypeTable` | parallel arrays `owners`, `names`, `lines`, `columns`, `typeIdentities`, plus `diagnostics` |
| `LocalTypeTable.new() r: LocalTypeTable` | empty table |
| `record(ownerCanonical: String, name: String, line: Int, column: Int, typeIdentity: String) r: Void` | implemented |
| `lookup(ownerCanonical: String, name: String, line: Int, column: Int) r: String` | implemented; `""` when absent |
| `resolveLocalTypes(program: ProgramNode, moduleName: String, file: String, registry: SemanticDeclarationRegistry) r: LocalTypeTable` | stub: empty table |

A binding is keyed by the canonical name of its function, its name, and the
line and column of its declaration. T1 fills the table and reports
`E_OWNERSHIP_TYPE_UNRESOLVED` in `diagnostics`. Registry additions for return
types belong to T1 and go in the existing `semantic_registry.seen`.

### `typechecker/ownership_checker.seen` (work item O)

`checkOwnershipModule(program: ProgramNode, moduleName: String, file: String, registry: SemanticDeclarationRegistry, localTypes: LocalTypeTable) r: Array<SemanticDiagnostic>`

### `typechecker/borrow_checker.seen`, `typechecker/liveness.seen` (work item B)

`checkBorrowsModule(program: ProgramNode, moduleName: String, file: String, registry: SemanticDeclarationRegistry, localTypes: LocalTypeTable) r: Array<SemanticDiagnostic>`

`class FunctionLiveness` (`names`, `declarationLines`, `declarationColumns`,
`lastUseLines`, `lastUseColumns`) and
`computeFunctionLiveness(function: FunctionNode) r: FunctionLiveness`.
Only the reference check uses liveness; B may reshape that module freely.

Rule A4 at run time: checker and code generation decide with one pure
kernel function, `disjointnessCheckNeeded(left, right)`
(ownership_rules.seen). For a direct call to a module-local function whose
two parameters are written `ref`, two element arguments of one array with
simple indexes that cannot be proved different are accepted, and
`emitBorrowDisjointnessChecksState` (codegen/ir_call_args_driver.seen)
emits `icmp eq` + `call @seen_borrow_panic_overlap(i, j)` before the call.
Provably different indexes emit nothing. The runtime symbol is a weak
definition in seen_runtime.c with the same message as
`seen_link.c` on safety/runtime, which overrides it. Two live `ref`
bindings, method calls and calls into other modules are still rejected.
`collectBorrowDisjointnessRequests(...)` lists the accepted pairs.
Function-type conventions are read with `functionTypeParameterConvention`.

### `typechecker/unsafe_checker.seen` (work item U)

`checkUnsafeModule(program: ProgramNode, moduleName: String, file: String, registry: SemanticDeclarationRegistry, localTypes: LocalTypeTable) r: Array<SemanticDiagnostic>`

Implemented (FEL-3116). This module gates indexing and arithmetic on any
expression whose local type is a raw pointer. Dereference, address-of, the
low-level intrinsics, extern and `unsafe fun` calls, function values of
those, global initializers and the mutable-global rule are checked in
`lexical_semantic.seen` (`semanticCheckUnsafeOperation`), which owns the
scoped bindings and declaration details they need. Both run only for modules
off the unmigrated list.

Planned relaxation, not to be forgotten: `&x` needs `unsafe` today because it
produces an untracked raw address. Once the reference checker (work item B)
gives `&x` a checked reference type, `&x` producing that reference must
become safe, as in Rust; only a cast of it to a raw pointer stays unsafe.

### `typechecker/convention_inference.seen` and the accessors (FEL-3127, ergonomics I0-I5, E9)

Conventions are inferred from bodies when no word is written
(`docs/design/safety-ergonomics.md` E1-E5). **Every checker and code
generation must read parameter, receiver and result conventions only
through the accessors in `ownership_rules.seen`**, never from the written
word alone:

| Function | Meaning |
|---|---|
| `conventionForParameter(canonical, index, declared) r: String` | written word, else inferred, else `"borrow"` |
| `conventionForReceiver(canonical, declared) r: String` | same for the receiver |
| `conventionForResult(canonical, declared) r: String` | written, else inferred `"borrow"`, else `""` (owned) |
| `footprintOfMethod(canonical) r: String` | E9: `""` unknown, `"*"` any field, else `"r=a,b;w=c"` |
| `conventionTableWord(canonical, slot)` | raw table: slot -1 receiver, -2 result, -3 footprint, 0.. parameter |

`canonical` is the registry canonical name (`module::fn`,
`module::Class.method`); `index` is the position in the declared parameter
list. The table is solved in the parent (`inferConventionsForGraph` in
`main_compiler.seen`) before any worker forks. Code generation marks a
parameter consuming (`"|!name:i|"`) when it is written `own`/`move` or
inferred `own` (`ir_decl_items.seen`). Drop and links work must use the
same accessors (inferred `own` decides who drops) and
`classIsInferredLinkable(canonical)` for the inferred linkable set (E7).

### `typechecker/region_checker.seen` (work item G)

Rewritten for rules R2-R5. It was outside the compiler's module graph before,
so it now has a bridge import and a curated-list entry in `main_compiler.seen`
like the stub modules.

| Item | Meaning |
|---|---|
| `checkRegionsModule(program: ProgramNode, moduleName: String, file: String, registry: SemanticDeclarationRegistry) r: Array<SemanticDiagnostic>` | fifth call in `checkLexicalSemanticModule`; reports `E_REGION_ESCAPE`, `E_REGION_OUTER_MUTATION`, `E_REGION_DROP_TYPE` |
| `resolveRegionBindings(program, moduleName, file, registry) r: RegionBindingTable` | which bindings of the module hold region-allocated values |
| `RegionBindingTable.isRegionBound(ownerCanonical: String, name: String, line: Int, column: Int) r: Bool` | "is this binding region-allocated?" |
| `RegionBindingTable.regionLevel(ownerCanonical, name, line, column) r: Int` | nesting level of the region that owns the value; `0` for the heap |

The key is the one `LocalTypeTable` uses: the canonical name of the function
(`module::name`, or `module::Class.method`), the binding name, and the line
and column of the declaring statement (`let`, `var`, `if let`, `for`). A
parameter is never region-bound. The ownership checker and the reference check call
`resolveRegionBindings` once per module and skip move, drop and loan rules
for a binding it reports: region-bound values are not dropped one by one and
may alias freely (R2). The checker does not use `LocalTypeTable`; it resolves
the types it needs (declared types, literals, constructors, fields, and
return types of functions of the same module) itself and treats a value of
unknown type as owned.

Codegen (`codegen/ir_stmt_gen.seen`): a `region { }` block of a module that is
not on the unmigrated list lowers to `seen_region_scope_enter`/`_exit`, with
the exit on every edge out of the block; `outside { }` and `promote(v)` lower
to `seen_region_outside_begin`/`_end`. A module on the list keeps the
unrouted `__seen_region_create`/`push`/`pop`/`destroy` region.
`regionRoutingActiveForCurrentModuleImpl()` answers which of the two applies
and `regionFrameActiveCountImpl()` whether a region is open at the point
being lowered; drop elaboration can use both to skip drops of region-bound
bindings.

### `codegen/ir_drop_glue.seen` (work item D)

| Function | Meaning |
|---|---|
| `dropGlueActive() r: Bool` | `dropModeEnabled()`; every emitter is a no-op when false |
| `dropGlueSymbol(typeName: String) r: String` | glue symbol or `""` |
| `emitDropGlueDefinition(output: StringBuilder, typeName: String) r: Void` | glue body in the defining module |
| `emitDropSlot(output: StringBuilder, typeName: String, slotReg: String) r: Void` | "if slot != 0, call glue" |
| `emitScopeExitDrops(output: StringBuilder, varNames: Array<String>, varTypes: Array<String>, varRegs: Array<String>, skipVar: String) r: Void` | reverse-order scope exit drops |
| `emitMoveOutOfSlot(output: StringBuilder, slotReg: String) r: Void` | store 0 after a move |

### `codegen/ir_link_gen.seen` (work item L)

| Function | Meaning |
|---|---|
| `isLinkTypeName(typeName: String) r: Bool` | `Link<T>` or `Link<T>?` |
| `linkTargetTypeName(typeName: String) r: String` | `T` or `""` |
| `emitLinkCheckedHandle(output: StringBuilder, linkReg: String) r: String` | generation check, returns the handle register |
| `emitLinkPin(output: StringBuilder, linkReg: String, exclusive: Bool) r: Void` | scoped pin |
| `emitLinkRelease(output: StringBuilder, linkReg: String, exclusive: Bool) r: Void` | matching release |

D and L own the emitter signatures in their modules and may extend them; no
other work item calls them.

## Bootstrap rules for these modules

Verified against `docs/bootstrap.md`, `scripts/safe_rebuild.sh` and
`collectModulePaths` in `main_compiler.seen`.

How the compiler finds its own modules: when it compiles `main_compiler.seen`
it does not walk imports recursively. It takes the direct imports of
`main_compiler.seen` and then appends a curated list
(`modules.push("...")` in `collectModulePaths`). The compiler that performs
the build (the quick-tier builder, or the frozen seed in the full tier) uses
the curated list compiled into itself, which does not know modules added
since it was built.

Consequences:

- **You may freely edit the nine stub files** and any existing module. They
  are already in the graph for every builder. Add functions, classes and
  imports of existing modules without ceremony. Keep the public signatures
  above, or agree a change with the callers.
- **Adding a further new compiler module needs both of these, in one commit;
  no second bootstrap phase and no seed refresh is needed:**
  1. a direct bridge import in `main_compiler.seen`, next to the block marked
     "Memory-safety modules (FEL-3125)", of the form
     `import typechecker.new_module.{someFunction as _seedSomeFunction}`;
  2. a `modules.push("typechecker.new_module")` line in the curated list in
     `collectModulePaths`.
  Without (1) an older builder produces valid module IR and then fails at
  the final link with undefined references. Without (2) a compiler built from
  this source cannot build the next one once the bridge import is dropped.
  Prefer not to add modules: two branches adding lines at the same two places
  conflict on merge. If you need one, tell the foundation owner.
- **No import cycles.** `lexical_semantic.seen` imports the checkers, so a
  checker must not import `lexical_semantic`. Shared helpers go in
  `ownership_rules.seen` or `semantic_registry.seen`. `safety_mode.seen`
  imports nothing.
- **Seed-compatible source.** These files are compiled by an older compiler.
  Use `//` comments (not `///` blocks) in new code, no `"{identifier"` in
  string literals, no `(x as T).toString()`, `Array<Int>` rather than
  `Array<Bool>`, and only syntax already used in neighbouring files. New
  syntax from work item P may not be used in compiler sources until the seed
  is refreshed.
- **Cheap pre-flight before queueing a build:**
  `<compiler> check compiler_seen/src/main_compiler.seen` (about 90 seconds
  under the capped wrapper) type-checks the whole compiler, and
  `compiler_seen/tests/safety_stub_interfaces.seen` compiles and runs against
  the stub surface in seconds.
