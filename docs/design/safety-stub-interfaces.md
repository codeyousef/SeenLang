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

- `moduleSafetyLevel(module)` now means "is this module on the temporary
  not-yet-migrated list?": `0` = on the list (today's behaviour, none of your
  checks), `2` = all rules. The names `safetyLevelLegacy()` and
  `safetyLevelStrict()` are kept only so code written against the first brief
  keeps compiling. There is no level 1.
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

State at the `safety-stubs` tag: `moduleSafetyLevel` returns `0` for every
module and `dropModeEnabled()` returns `false`, so no checker runs and the
compiler behaves exactly as before. The real table and switch land on
`safety/foundation` after the tag (work item E); merge that branch to get
them. To exercise your checker before then, flip the stub locally in your own
worktree and do not commit the flip.

## Call sites

`checkLexicalSemanticModule` (`typechecker/lexical_semantic.seen`) runs, after
the existing checks and only when
`moduleSafetyLevel(moduleName) == safetyLevelStrict()`:

1. `resolveLocalTypes(program, moduleName, file, registry)`; its
   `diagnostics` are reported.
2. `checkOwnershipModule(program, moduleName, file, registry, localTypes)`
3. `checkBorrowsModule(program, moduleName, file, registry, localTypes)`
4. `checkUnsafeModule(program, moduleName, file, registry)`

Each returned `Array<SemanticDiagnostic>` is merged by
`semanticAppendSafetyDiagnostics`, which fails the module. Build diagnostics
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

### `typechecker/safety_mode.seen` (work item E, foundation)

| Function | Meaning |
|---|---|
| `safetyLevelLegacy() r: Int` | `0`, module is on the unmigrated list |
| `safetyLevelStrict() r: Int` | `2`, all rules apply |
| `safetyLevelName(level: Int) r: String` | `"legacy"` or `"strict"`, for internal messages and cache keys |
| `moduleSafetyLevel(moduleName: String) r: Int` | level of one module |
| `moduleSafetyIsStrict(moduleName: String) r: Bool` | `moduleSafetyLevel(...) == 2` |
| `dropModeEnabled() r: Bool` | program frees owned values automatically |
| `setModuleSafetyLevel(moduleName: String, level: Int) r: Void` | driver only |
| `setDropModeEnabled(enabled: Bool) r: Void` | driver only |

Other work items call only `moduleSafetyLevel`, `moduleSafetyIsStrict` and
`dropModeEnabled`.

### `typechecker/ownership_rules.seen` (work item S, foundation)

Pure functions shared by checkers and codegen. Place paths are strings: a
root name then `.field` or `[]` projections (`a`, `a.b`, `a.b[]`); `""` is
"not a place". Binding kinds: 0 unknown, 1 owner, 2 borrow, 3 error "var from
a place" (O5), 4 error "arms disagree" (`E_BORROW_MIXED_INIT`). Initialiser
shapes: 0 other, 1 fresh value, 2 plain name, 3 projection, 4 `if`/`when`.

| Function | Meaning |
|---|---|
| `bindingKindUnknown/Owner/Borrow/MoveFromPlace/Mixed() r: Int` | the kind constants |
| `placePathOf(expression: ParserExpressionNode) r: String` | place path or `""` |
| `placeRoot(path: String) r: String` | root name |
| `placeIsRoot(path: String) r: Bool` | bare local or parameter |
| `placesOverlap(left: String, right: String) r: Bool` | one is a prefix of the other |
| `initializerShape(expression: ParserExpressionNode) r: Int` | shape of a `let`/`var` initialiser |
| `bindingKindForInitializer(shape: Int, declaredWithVar: Bool, sourceKind: Int, callReturnsBorrow: Bool) r: Int` | design table 3.9 |
| `bindingKindMerge(left: Int, right: Int) r: Int` | combine `if`/`when` arms |
| `effectiveParameterConvention(declared: String, calleeLevel: Int) r: String` | default convention is `borrow`; unmigrated callees keep today's rule |
| `conventionTransfersOwnership(convention: String) r: Bool` | argument is moved into the callee |
| `ownershipTypeIsCopy(registry: SemanticDeclarationRegistry, ownerCanonical: String, typeIdentity: String) r: Int` | 1 Copy, 0 owned, -1 unresolved; `ownerCanonical` is the function or class whose generic parameters are in scope, or `""` |

All are stubs at the tag except `conventionTransfersOwnership`.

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
Only the borrow checker uses liveness; B may reshape that module freely.

### `typechecker/unsafe_checker.seen` (work item U)

`checkUnsafeModule(program: ProgramNode, moduleName: String, file: String, registry: SemanticDeclarationRegistry) r: Array<SemanticDiagnostic>`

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
parameter is never region-bound. The ownership and borrow checkers call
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
