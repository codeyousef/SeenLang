# Changelog

All notable changes to the Seen compiler will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.24.0] - 2026-12-21

### Added

- `--target wasm32` (`wasm32-unknown-unknown`) freestanding WebAssembly codegen
  with `seen_runtime/seen_runtime_wasm.c`, Node.js/browser host runtime
  (`seen_runtime/seen_wasm_runtime.js`), and `packages/seen_platform_web`.
- `packages/seen_platform_darwin` for macOS using direct `objc_msgSend`, Metal,
  CoreAudio, and GameController FFI with zero Objective-C shim.
- Extracted `packages/seen_mem`, `packages/seen_voxel`, `packages/seen_vk`
  (pure-Seen readback with zero C shim), `packages/seen_render`, and
  `packages/seen_facade` for graphics and UI workloads.
- `Seen.settings.toml` with `include-builds`: a composite build, as in Gradle.
  A dependency whose package is an included build uses that local source in
  place of the registry release. It replaces path + version dependencies.
- Debug info for Seen source (`-g`): line table, parameters and locals, and
  `scripts/seen-gdb` with printers for strings, arrays, classes and their
  fields, nullables, enums and function values.
- `E_VALUE_TYPE`: a returned, bound, assigned or field value whose type is
  unrelated to the declared one is rejected. The checker accepted it and the
  program then read one class with the layout of another.
- `E_MISSING_RETURN`: a function with a result type must return on every path.
- `super.m()` calls the superclass's method, and `override` is required on a
  method that replaces one (`E_OVERRIDE`).
- `dyn T?`, a trait object that may be null.
- `E_TYPE_BOUND`: a type argument must implement the traits its parameter
  names (`<X: T>`), and a bound must name a trait that exists.
- `Option.take()` moves the payload out and leaves `None`; `Result.takeOk()`
  moves the `Ok` value out of a result held in a field.
- A trailing closure's parameter may have a type: `{ x: Int -> x + 1 }`.
- `xs!![0] = v` and `o.f!!.g = v` write through a checked nullable.
- `x ?: return abort("...")` and an `abort` arm of `if` or `when` need no value.
- A construction takes its type arguments from its values: `Pair{a: 1, b: "x"}`
  is a `Pair<Int, String>`.
- `Array<T>.withCapacity(n)`, an empty array with room for `n` elements.
- `E_RESERVED_TYPE_NAME`: a type cannot be named `Int`, `String` or another
  scalar. A class may be named `List` or `Array`.
- `seen/*` packages for the compute, CUDA, Vulkan compute, inference,
  safetensors, vdom, uww, hot reload, enclave, audio, gamepad, Lua, OpenAL,
  SDL3, Steam, window and platform modules, split out of `seen_std`.
- `seen/platform-linux` opens Wayland windows directly on `libwayland-client`.

### Changed

- `C?` of a concrete class is the object's handle, 0 for null, with no Option
  box. `T??`, generic parameters and every other payload keep the box.
- `HashMap.withCapacity(n)` holds `n` entries without growing. It counted
  buckets before, so a map filled to its capacity still rehashed.
- Empty pool slabs and parked region chunks give their pages back to the OS.
- Loops that add into an array element run the reduction outside when a test
  proves it safe, and nests of counting loops get one range test up front.
  Results keep every bit and a failing index still stops at its own line.
- Arrays of a `data struct` write and read their elements in place: filling
  and reading 10 million 24-byte records takes a quarter of the time.
- Texts of 1 to 14 bytes are held in the `String` value and allocate nothing.
  `extern` functions still receive length and address; C code that reads a
  `String` from an array, a struct or a callback uses `seen_str_len` and
  `seen_str_ptr` (docs/ffi.md).
- Objects of an immutable class of plain numbers live in the `region` they are
  made in when none of them can leave it, and are not reference-counted.
- Inside a class, `name(args)` means the class's own method also when a
  function of that name exists. It called the function before, even a private
  one of a file that was never imported.
- Type arguments and enums are compared when values are checked: an
  `Array<Int>` is not an `Array<String>`, an enum is not an `Int`.
- Optimized x86-64 Linux builds with `--fast-math` use glibc's vector math.
- A value that may be null is rejected (`E_NULLABLE_UNCHECKED`) wherever a
  plain one is needed, for every type. `Int?`, `Float?`, `Bool?`, `String?`
  and nullable data structs were accepted and gave an address. The arms of a
  `when` expression are checked too.
- Two numbers of different types take the wider type: `Int + Int8` is an
  `Int`. It was an `Int8` before, so `1000 + b` lost its upper bits. A literal
  still takes the type of the number beside it.
- A call through a superclass runs the object's own method. It ran the
  superclass's before, whatever the object was.
- A trait is not a type of its own: write `dyn T` or `<X: T>`
  (`E_TRAIT_VALUE`).
- Mistakes that used to compile, stop in the linker or print an internal error
  are located errors: an undefined function, duplicate or missing
  declarations, a wrong `impl`, an integer literal out of range, `break`
  outside a loop, the result of a function that returns nothing, a cast
  between unrelated types, and code the parser used to skip.
- Casting an integer to a class handle needs `unsafe`.
- `?` is allowed only where the function returns a `Result` with that error
  type (`E_TRY_OPERATOR`). Elsewhere it returned an unrelated value.
- `return` inside a `defer` block is an error (`E_DEFER_RETURN`).
- `clone()` is accepted only on a type that has one or is a plain value
  (`E_CLONE_UNSUPPORTED`).
- A module is found only through an import: naming one that nothing imports is
  `E009`, and importing a name a module lacks is `E_IMPORT_UNKNOWN`.
- The types of a function value are checked where it is assigned, passed or
  returned.
- A misspelled decorator, `const` inside a class, `x++`, an unused visibility
  word on a class member and a wrong `extern` signature (`E_EXTERN_SIGNATURE`)
  are errors. `const` members are written `static let`.
- An `extern` function whose name starts with `__` needs `unsafe` to call.

### Fixed

- An object in a `region`, closure, selection or temporary is dropped once on
  every path. 0.23 leaked or freed twice in several hundred combinations of
  nullable, selected and chained values.
- Evaluating a call moves its receiver and arguments left to right; a value
  moved by one argument cannot be read by a later one.
- A function value stored in a field, an array, an `Option` or a generic class
  keeps its captured values and can be called from there.
- Standard-library functions no longer export plain C names (`log`, `abs`,
  `sqrt`), so a shared library built with Seen does not replace libm's.
- The runtime no longer defines `SDL_Quit`.
- A C function at an odd address is no longer called as a closure.
- The loop variable of `for i in a..b` inside `unsafe`, or named like a later
  `let`, has the right value.
- `.get()` on a nested array literal, and a comparison cast to `Float`, no
  longer produce wrong values.
- `@derive` covers every field type, and a comparison of two records compares
  text by content.
- `"{f("x")}"`: text inside an interpolated expression may hold quotes.
- Array literals of generic objects (`[Box<String>{...}]`) read back the right
  element.
- `sizeof` gives the size of the type's storage for every type.
- A class object becomes a `dyn T` in every position: branches of `if` and
  `when`, array elements, index stores, fields, map values and `x as dyn T`.
  Most of these crashed or produced invalid IR.
- A number used where another number type is expected is converted in every
  position. `Int32 + Float` did not build, and an `Int32` passed to a `Float`
  parameter arrived as another number. `as` converts `UInt` and `Char` to and
  from every number type.
- Arrays of enum values, `Char`s or maps, and the text of an enum inside a
  generic function, no longer produce invalid IR.
- Adding a subclass in one module rebuilds the modules that use its parent.
- `/` and `%` of a negative `Int` by a literal power of two rounded down
  (`-3 / 2` was `-2`, `-3 % 8` was `5`); they now truncate as for every other
  divisor. `x / x` and `x % x` stop the program when `x` is zero.
- An operator after a cast applies to the cast value: in `x as Int < limit`
  the `<` was read as the start of type arguments, which dropped the
  comparison and the code after it, and in `x as Int | 4` the `|` as a type.
- After a null test, a nullable value or field reads as its plain value in
  every position: assignment, field, array literal, argument, fallback. The
  arms of an `if` expression follow their own test, also one with `and`.
- `if` and `when` expressions may mix nullable, plain and `null` arms, `?:`
  works on nullable data structs, and `x as T?` makes a nullable.
- A type whose name starts like a built-in one (`OptionRow`, `ResultTable`) is
  no longer taken for it.
- `for x in` over an array of data structs, `Bool`, `UInt8` or another narrow
  element read eight bytes per element: wrong values or a crash.
- `for x in` over a class with `iter()` works for every item type, not only
  `Int`, and drops each item.
- `for x in` over an array that only the loop holds (`[1, 2, n]`, `split()`,
  a call) frees it when the loop ends.
- A program function named like one of the C library or the runtime (`write`,
  `malloc`, `time`, `trim`, `split`, `print`) no longer replaces it for the
  whole program, and its calls reach it and not the builtin.
- `String.trim()` removes the same characters as `str.string`'s `isWhitespace`.
- Two loops in one function may reuse a variable name for different types.
- `Array<T>(0)`, an empty filled array, and negative or huge sizes corrupted
  the heap when pushed to. Empty arrays grow; impossible sizes stop.
- Unknown members and fields of an `@unsafe class` are reported on array
  elements, loop variables and values bound from them.
- `let x = named ?: make()` owns its object whichever side it takes.
- `Bitfield64` reads and writes fields that include the top bit correctly.
- A range test before a loop no longer divides by zero when the loop would
  not have run.
- Fresh objects that 0.23 leaked are dropped when their statement ends: the
  receiver and default of `unwrapOr`, an object literal used in place
  (`Box{..}.value`), and either side of `?:`, also on arrays and after `?.`.
- `let x = find(k) ?: make(k)` owns and drops its object.
- A package-level `extern "C" fun free` no longer breaks `Option`.
- `static fun new(..) r: Result<C, E>` keeps its declared result type.
- Adjacent `///` blocks no longer make later ones lex as code.

## [0.23.0] - Unreleased

This release contains milestone **00 — Gate 0 Toolchain and Accelerator
Foundations** and the memory-safety model (FEL-3114). It is held until the
memory-safety work is complete.

### Added

- A `parallel_for` body that calls a function writing a mutable global of an
  ordinary type, directly or through further calls in any module, is
  `E_TASK_GLOBAL_WRITE` (FEL-3122). Each thread has its own copy of such a
  global, so the worker's write was silently lost; naming the global in the
  body was already `E_CAPTURE_MUTABLE`. Deliberate per-thread state is
  written inside `unsafe { }` or an `unsafe fun`, in any write form and
  including a function whose whole body is one `unsafe` block; synchronised
  globals (`AtomicInt`, `Mutex`) stay allowed.
  The rule is sound for calls the checker cannot follow: a call through a
  function value, or into code whose effects are opaque, is rejected when
  any code in the program writes such a global outside `unsafe` (a
  graph-wide census that includes closure bodies); programs without one are
  unaffected. Closures stored in `@send`/`@share` classes, which executor
  tasks run on worker threads, are checked the same way, including their own
  writes, as are named functions stored there.
- `seen compile --checked`: the checked build. Integer overflow traps (as
  `--panic-on-overflow`) and `debug_assert` runs; default and `--release`
  builds keep wrapping arithmetic and their speed.
- `wrappingAdd`, `wrappingSub`, `wrappingMul` and `wrappingNeg` (`math.math`)
  wrap in every build, including `--checked`: they are runtime-backed
  primitives the compiler lowers inline to plain `add`/`sub`/`mul`. The
  stdlib hashes (`hashInt`, `hashString`, `combineHashes`, `io.file.hash`),
  the `LCG`/`PCG` generators and the `saturating*`/`checked*` helpers use
  them, so they no longer trap under `--checked` and print the same values
  as the default build. `LCG.withParams` and `PCG.withStreams` are now static
  (they shifted their arguments into the wrong fields), and
  `saturatingSub(0, Int.min())` saturates instead of returning `Int.min()`.
- `when` takes Kotlin's forms: no subject (`when { cond -> ... }`), several
  values per arm (`1, 2 ->`), any expression compared with the subject's
  equality, `in`/`!in` ranges, `is`/`!is` with smart casts, `null` arms,
  guards, and a subject binding (`when (let x = e)`). A `when` used as a value
  needs `else` unless its arms are exhaustive (`E_WHEN_NOT_EXHAUSTIVE`); arm
  conditions must be Bool (`E_WHEN_CONDITION_NOT_BOOL`). A bare lowercase name
  in an arm is now compared as a value, as in Kotlin.
- Safe calls and chains: `x?.m(args)`, `a?.b.c`, `a?.f()?.g()`. A `?.` chain
  yields a real `T?` (a present zero is not null), skips the rest of the chain
  when a receiver is null, and evaluates each receiver once. `x!!` asserts a
  value is present; on a non-nullable value it is
  `E_UNNECESSARY_NON_NULL_ASSERTION`.
- Operators declared in a class body (`fun operator==(other: T)`,
  `operator+`, unary `operator-()`, `operator[]`) are called for `a == b`,
  `a + b` and so on; `x == null` stays a null test. A `data struct` without
  `operator==` compares field by field.
- `distinct` types are enforced wherever a value meets a declared type
  (`E_DISTINCT_TYPE`); convert explicitly with `as`. Literals still fit any
  distinct type of their kind.
- An `extern` forward declaration takes its Seen definition's ownership
  convention; a written convention that disagrees is
  `E_OWNERSHIP_EXTERN_CONVENTION`. A trait implementation must match its
  method's result convention (`E_DYN_RESULT_CONVENTION`).
- Trailing lambdas, as in Kotlin: a block after a call's closing paren is a
  lambda passed as the call's last argument (`apply(3) { v -> v + 1 }`), and
  so is a block after a name (`run { ... }`, `items.forEach { ... }`). The
  lambda names its parameters before `->`; a block without a header takes
  `it` when its body names it. It is passed as the callee's last parameter,
  which must take a function (`E_CALL_ARITY` otherwise), also after named
  arguments and over defaulted parameters of a module's own functions. It
  works for functions, methods, extensions and constructors. The `{` after
  the head of `if`, `while`, `for` and `match` still opens the body (inside
  parentheses a block after a call is a lambda again), `Name { field: v }`
  stays a struct literal, and facade component bodies keep slot blocks. A
  block after a call had been parsed and silently dropped, so
  `apply(3) { v -> v + 1 }` ran with a null function. A lambda passed to a
  generic function no longer binds its type arguments as `() -> Unknown`
  (`E_TYPE_BOUND`); its parameters take the types the other arguments bind.
- Generic higher-order functions: a generic function, a generic method of a
  plain class, or a generic class whose parameters, result or fields have a
  function type over its type parameters (`fun mapAll<T, R>(items: Array<T>,
  f: (T) -> R) r: Array<R>`, `class Box<T> { fun update(f: (T) -> T) }`) is
  lowered once per instantiation, with `(T) -> R` becoming `(String) -> Int`
  in the copy for those arguments. It takes function items, capture-free and
  capturing closures and trailing lambdas with the same function-value ABI as
  a non-generic function parameter, and forwarding the function to another
  generic function instantiates that one too. The template is never lowered:
  code generation had stopped with `E_FUNCTION_VALUE_ABI` on any such
  function, even one never called. A lambda whose value is its whole body
  binds the type arguments only its result determines, so
  `mapAll(words) { w -> w.length() }` is an `Array<Int>`; a call whose type
  arguments cannot be inferred is `E_GENERIC_AGGREGATE` ("cannot infer
  concrete generic call") instead of a call of the template. A generic method
  of a generic class whose signature has a function type over the method's
  own type parameters is `E_GENERIC_METHOD_SPECIALIZATION`, as other
  generic-class methods that need concrete bodies are.
- `JsonValue.getMut(key)` and `JsonValue.getAtMut(index)` give exclusive
  (`ref`) access to a child of a JSON tree, so a nested node of a parsed
  document can be changed in place. `get` and `getAt` stay shared borrows. A
  missing member stops the program like an out-of-range index.
- `intoRawOwner(x)` gives up an owner and returns its address without dropping
  it; `adoptRawOwner<T>(address)`, allowed only inside `unsafe`, turns that
  address back into an owner. This is the audited round trip for handing an
  owned value to native code and back (like Rust's `Box::into_raw` and
  `Box::from_raw`). Adopting the same address twice is a contract violation.
- Filipino (`fil`) language pack: all 17 keyword and standard-library tables,
  with the multilingual E2E suite translated to Filipino. Language support is
  now discovered from the installed packs: `seen translate`, the LSP and the
  CLI accept any complete `languages/<code>/` pack whose code is 2 to 8
  lowercase ASCII letters, so adding a language needs no compiler change.
- **Memory safety without a garbage collector or lifetimes** (FEL-3117 to
  FEL-3120, FEL-3126, FEL-3127). The development compiler applies the rules
  to user code and migrated modules. The [memory model](docs/memory-model.md)
  describes the current migration exemptions, runtime checks and cleanup
  obligations when a dependency disables automatic drop.
  - Ownership: every class instance, array and container has one owner and
    moves on assignment, return, storage or an `own` argument. Using a moved
    value is `E_OWNERSHIP_USE_AFTER_MOVE` or `E_OWNERSHIP_POSSIBLY_MOVED`;
    moving out of a field or element is `E_OWNERSHIP_MOVE_FROM_PLACE` (use
    `take`, `replace`, `swap`, `pop` or `remove`). An unresolvable binding
    type is `E_OWNERSHIP_TYPE_UNRESOLVED`.
  - Automatic drop: owners are freed at scope exit, on overwrite and with
    their container, on every exit path; classes may declare `fun drop()`.
    `.free()` is an early drop and `E_DROP_NOT_OWNER` on a non-owner. Until
    the standard-library migration is finished, automatic drop is on only
    for programs whose modules are all migrated.
  - Inferred parameter, receiver and result conventions (`borrow`, `ref`,
    `own`): written words are optional and always win.
    `seen check --explain-conventions` shows each inferred word and the line
    that forced it; `--write-conventions` inserts them. A stronger inferred
    convention on a public function prints `W_CONVENTION_CHANGED`. New
    syntax: `ref x = place`, `for ref x in c`, receiver conventions
    (`fun f(ref this)`) and result conventions (`r: borrow T`).
  - The reference check: borrows cannot be stored or outlive their owner
    (`E_BORROW_ESCAPES`, `E_BORROW_RETURN_ROOT`), and a value cannot be
    changed while something reads it (`E_BORROW_CONFLICT`,
    `E_BORROW_EXCLUSIVE_OVERLAP`, `E_BORROW_IMMUTABLE`), including
    collections modified while iterated. Two exclusive borrows of elements
    with unknown indices cost one runtime check (`borrow.overlap`). Methods
    that touch disjoint fields may be called while another field is iterated.
  - `Link<T>`: checked, copyable, storable references to `@linkable`
    objects, with a generation check on each use (`link.stale`,
    `link.borrowed`, `isAlive()`), and `collections.pool.Pool<T>` as their
    O(1) owner. `E_LINK_TARGET`, `E_LINK_SEND`.
  - Regions: allocations inside `region { }` come from the region and are
    freed with it; region values may alias freely but may not escape
    (`E_REGION_ESCAPE`, `E_REGION_OUTER_MUTATION`, `E_REGION_DROP_TYPE`).
    `promote(v)` copies a value out and `outside { }` suspends the region.
  - `String` is a value type: reusing a string after passing or storing it
    copies it implicitly, sharing one immutable buffer. `StringBuilder.view()`
    returns the builder's text as a `String`.

- Class headers (primary constructors), as in Kotlin:
  `class Point(let x: Float, var y: Float)` declares the fields in one line,
  and the class body is optional. `struct` and `data struct` take the same
  header. Fields in the header or the body can have default values of any
  expression: `class Config(let name: String, let retries: Int = 3)`,
  `var hits: Int = 0`. A default is evaluated in the declaring module, each
  time an object is built without that field. Construction stays
  `Point{x: 1.0, y: 2.0}`; positional `Point(1.0, 2.0)` fills fields in order
  and leaves trailing fields to their defaults (`Config("svc")`), and named
  arguments may follow (`Rect(4, area: 1)`, `Rect(h: 6, w: 2)`). A default
  may read earlier fields (`class Rect(let w: Int, let h: Int = w)`; a later
  field is `E_DEFAULT_FIELD_ORDER`). Inherited fields are constructed and
  checked too, with the parent's defaults.
  Leaving out a field that has no default and is not nullable is
  `E_MISSING_FIELD`; unknown, repeated or misplaced constructor arguments are
  `E_UNKNOWN_FIELD`, `E_DUPLICATE_ARGUMENT` and `E_CONSTRUCTOR_ARGUMENT`.
  Declaring a field in both header and body is `E_DUPLICATE_FIELD`.
- Sized array builder `Array<T>(n) { i -> element }`, like Kotlin's
  `List(n) { ... }`: allocates the array once with capacity `n` and fills it in
  a loop, evaluating `n` once. The block may hold statements before the
  element value, and builders nest. It is accepted as a `let`/`var`
  initializer (the element type may come from the binding's type), a
  `return` value, an assignment's right side, a field default and a
  single-expression body; elsewhere it is `E_ARRAY_BUILDER_POSITION`. Other
  mistakes report `E_ARRAY_BUILDER_TYPE`, `E_ARRAY_BUILDER_SIZE`,
  `E_ARRAY_BUILDER_INDEX` or `E_ARRAY_BUILDER_VALUE` with the fix.
- Block lambda bodies: `|x| { let y = x * x; y + 1 }`; the last expression is
  the value. A lambda whose body is a compound assignment evaluates its
  target once like a statement.
- Single-expression functions with `=`: `fun area() r: Int = this.w * this.h`.
  `=` and the existing `=>` now also work for methods and static methods.
- Required CI now executes the Windows IOCP backend on a native `windows-2025`
  runner. `native-windows-inputs` cross-builds the native and contract fixtures
  for both profiles with the exact candidate, and `native-windows` runs them
  inside a read-back-verified kernel job object. Finalization rejects any report
  that is not verified, ran different bytes or exceeded the job caps.
- Add owner-approved scoped GPU driver leak attribution for RTX 4090 Gate D
  address rows (FEL-1111). `run_asan_in_hard_memory_scope.sh
  --driver-leak-profile cuda|vulkan --driver-leak-control EXE` runs an ASan-built
  SDK-only control (`cuInit`; Vulkan instance plus device) and the fixture in the
  same scope. LSan reports without aborting, so driver destructors still run.
  `gpu_driver_leak_attribution.py` accepts a leak only when its allocator caller
  is an approved driver/loader module (libcuda; Vulkan loader, dbus or the
  unloaded ICD). The fixture's totals must also be no larger than the control's.
  Any other leak still exits 23, and ASan errors still abort. Native LSan
  suppressions cannot express this, because the NVIDIA ICD is unloaded before
  the leak report.
- Add explicit finite-address TSan SDK provisioning for core and async CI:
  authenticate pinned LLVM sources, build serially under the existing hard
  resource limits, require real clean/race/insufficient-limit controls, and bind
  a separately published manifest digest. Clang consumes sealed runtime bytes
  in a private read-only namespace rather than trusting a mutable cache path.
  Pin configure probes and native-control links to a hash-bound, single-worker
  LLVM linker, and stream bounded failure tails before scratch cleanup.
  Require eight fresh Seen worker clean/race pairs with distinct native-thread
  evidence and allocation-free coordination. Use LLVM's invisible test barriers
  and order conflicting Seen stores without a happens-before edge, avoiding
  nested helping, polling trace churn, simultaneous shadow-update blind spots,
  and accidental allocator or handle-registry synchronization. Missing race
  reports fail immediately; no retries or sanitizer exclusions are introduced.
  Preserve the explicit SDK manifest/digest across deterministic compiler
  execution so SDK-bound tool wrappers keep enforcing the same selection.
  Reduce repeated directory normalization and small-file buffer allocations
  without caching validation or dropping any fresh source, helper, tool,
  resource or control-proof identity checks. Guard followed-directory identities
  around hashing and reject file growth beyond its initially observed size.
  Keep integrated Seen execution and production certification dependent on the
  actual required acceptance results.
- Preserve bounded CORE-004E native-signal witnesses with exact invocation,
  source/compiler/program identities, and either a complete ELF or an explicit
  omission. Validate metadata without duplicate-key ambiguity, publish upload
  files only after complete writes, and recognize guarded standalone and private
  rebuild paths. This diagnostic retention does not claim a repair of the
  previously observed ThinLTO SIGILL.
- Account for hosted CI setup before starting the bounded workload, reserve
  time for scope drain and bounded failure diagnostics, and reject invalid job
  clocks or exhausted budgets before work starts. Keep the existing job and
  critical-path limits unchanged, retain success-only publication, and run
  release-toolchain preparation inside finalization's hard scope and deadline.
- Run the complete fifteen-child runtime gate and complete ten-gate async suite
  as separate members of the five-group required acceptance matrix. Require all
  five same-source/candidate receipts and the native ARM qualification bundle
  before installation and release certification, preserving every existing
  profile, case and configured deadline.
  Keep the full foundation/emitter aggregates in the emitter group and run
  frontend/reflection, input-ownership, rejection and fixture-harness checks
  before the full runtime aggregate in the runtime group. Balance the existing
  jobs without dropping coverage or changing default full-run order or limits.
  Remove an obsolete source-layout assertion for legacy GLSL while preserving
  the real CLI diagnostic, failure-status and no-output-artifact checks.
- Add non-publishing, same-source Linux ARM64 input transport and required native
  qualification on an ARM runner. Cross-build the full compiler and matching
  package client, then run the unchanged SIMD-C profiles, capability fuzz,
  cross-object checks and paired performance gate. Require fresh pinned native
  ASan clean/fault/insufficient-address controls with actual shadow/kernel
  mapping evidence under the existing finite limits. Retain and independently
  verify native compiler, source, scope, control, log and benchmark identities
  before finalization. Keep the 145+50-minute native branch within the existing
  345-minute critical path; cross-built inputs alone are never qualification.
  Read the input transport version from the actual workspace `[project]` table,
  reject missing or malformed project versions, and cover root-level version
  ambiguity rather than validating only a synthetic manifest shape.
  Route both cross-building and native qualification through focused admission
  without an explicit rebuild tier; retain the canonical guard against mixing
  focused regressions with rebuild-tier, cache-cleanup or preflight options.
  Expose a bounded native setup-log tail on failure without masking its status.
  Retain native setup, suite and version diagnostics from their actual artifact
  scope under the existing shared discovery/file/byte budgets, without following
  links or traversing transported binaries and nested build output.
  Read live native cgroup membership through the executing process's numeric
  proc path, preserving no-follow filesystem traversal instead of weakening it
  to accept Linux's `self` symlink.
  Separate plain native release's default full optimization from the Linux-x86-64
  explicit PGO/LTO selection policy. Keep that explicit policy and full-LTO
  eligibility checks unchanged, preserve Linux-x86-64 ThinLTO fixture coverage,
  and use default release for other native hosts instead of requesting an
  unsupported explicit mode. Add actual default-release native/ARM-IR regression
  coverage alongside the unchanged explicit ARM ThinLTO rejection.
  Replace incidental progress/cache-message assertions with semantic execution,
  verified target IR and observable native-output checks.
  Admit Linux ARM64 address/undefined sanitizers through the existing target-aware
  module, runtime and shim instrumentation paths. Preserve platform errors for
  coverage, thread/memory sanitizers and debug-only ARM builds. Exercise actual
  ARM sanitizer IR generation and unsupported-mode rejection, plus public-policy
  allow/deny combinations; retain every native profile and finite ASan control.
  Retain native ASan admission observations and direct control command/status/
  stdout/stderr diagnostics under the existing shared bounds. Prioritize failure
  metadata and stderr, publish bounded escaped failure tails without replacing
  the original rejection, and distinguish C-control precondition failures.
  Distinguish verbose leak-check progress from actual LSan errors: require a
  complete zero-exit clean control with exact limits/mapping, while still
  rejecting sanitizer findings, fatal diagnostics and summaries. Validate the
  real retained native control output rather than weakening its finite allowance.
  Read native compiler identity from `--version` stdout only. Containment
  read-back diagnostics now go to a retained `native-version.err`, so they can no
  longer replace the first line. The report records exactly `Seen <version>`
  rather than every stdout line, which `publish` already required.
- Align the v4 containment manifest with the existing 60%-of-total,
  live-available-minus-10%-reserve memory derivation and its existing fallback.
  Correct stale declarative metadata without increasing any execution limit.
- Round newly admitted rebuild and CI memory ceilings down to the host kernel's
  page size and clamp allocation budgets to the admitted compiler limit. Keep
  receipt validation strict so page-quantized kernel limits agree with the
  declared budgets after a complete native acceptance corpus.
- Require explicit `[native.dependencies] vulkan = {}` for native Vulkan loader
  calls instead of inferring SDK discovery and link flags from unused foreign
  declarations or imported module paths. Keep CPU-only imports outside native
  fixture projects and use ordinary manifest opt-in for native acceptance.
- Add canonical accelerator foundation gates for CPU SDK isolation, the complete
  emitter/scalar corpus, runtime lifecycle/trace aggregation and actual paired
  CUDA/Vulkan RTX 4090 execution. Bind real statuses and raw evidence to source,
  compiler and cgroup identities; keep software-reference, unsupported and
  physical-device results distinct. Retain bounded evidence independently of
  disposable build output and include it in required CI artifacts.
  Preserve raw-producer file limits while writing larger bounded archives,
  without raising host hard limits, and retain copied native baseline witnesses
  after their build scratch is removed.
  The CUDA canary owns a private context, checks loaded-kernel parameter layout
  and scalar outputs, records raw timings/process RSS, and rejects malformed
  reflection before unsafe numeric conversion or borrowed-string release.
  Native sanitizer failures remain nonzero; none of these development reports
  claims production or merged-main certification.
- Add the missing Metal-C integrity and official-toolchain entrypoint. Keep its
  four-profile CPU byte/ownership proof separate from explicitly unsupported
  Apple SDK execution; bind official inputs to validated source/reflection
  hashes and retain native witnesses after scratch cleanup. Bound SDK process
  lifetime and temporary files without hiding termination or driver failures.
- Provision Gate B's two repeated native emitter programs once per four-profile
  matrix: eight real uncached frozen builds, then 40 explicit same-run fixture
  deliveries across the original ten leaves. Keep all 18 child entrypoints,
  runtime processes, arguments, sanitizer profiles, goldens and SDK checks.
  Seal bounded compiler/source/toolchain/environment/scope identity, reject
  stale or damaged pools without recompiling, retain truthful reuse origins
  and independently mutable logs, and run real sealed-pool adverse admission
  checks before children. Standalone leaves still compile fresh; neither reuse
  nor native admission supplies hardware certification or a measured speedup.
- Add an explicit persistent mixed CPU/I/O/GPU stress scenario with a manual
  24-hour RTX 4090 entrypoint, separate from the two-second software-reference
  discovery smoke. Retain real exactly-once/cancellation, direct-I/O ownership,
  independent GPU-output and readiness-callback checks across persistent workers.
  Bound the file, logs, metrics, deadlines and process-group cleanup; preserve
  actual OS observations and raw samples without claiming TSan, performance,
  production certification or an unobserved 24-hour result.
- Resolve qualified enum member constants and their inferred types against the
  owning enum, not the first same-spelled variant in the module graph. Async
  `TaskBackend.Vulkan` no longer turns `GpuBackend.Vulkan` into the CPU-only
  ordinal when both APIs are imported. Cover typed calls and repeated CUDA,
  Vulkan and Metal spellings with real four-profile native regression checks.
- Provision the runtime-loadable official SPIR-V validator from the existing
  pinned Ubuntu package's verified static archive. Link it serially in a
  read-back-verified hard-memory scope, require real valid/malformed C ABI
  outcomes before atomic publication, and install through the normal CI loader
  cache without adding GPU SDK searches to CPU-only startup. Missing or damaged
  vendor inputs still fail closed; no validator or runtime ABI is substituted.
- Canonicalize signed-64 aliases in numeric cast lowering, so floating casts to
  `Int64` and signed-64 casts to floating types emit real conversions instead of
  reusing an SSA value of the wrong LLVM type.
- Expose reusable staging foundation acceptance as `seen_gpu_runtime_c.sh`,
  updating all callers without an obsolete alias, and preserve sticky
  `gpu.device_lost` for output reads after native staging-loss retirement.
- Remove the separate bulk failed-frontend CI upload, which could retain
  gigabytes of compiler executables and generated LLVM IR. Preserve bounded
  verification-log tails and independently bounded accelerator/I/O evidence;
  release-toolchain uploads still require successful verification.
- Enable the existing build trace during clean-checkout certification and retain
  its bounded tail after interrupted acceptance. Correlate compiler phases with
  fixture compile/run begin events and actual completion statuses, without
  recording arguments or changing compiler profiles, coverage or deadlines.
- Use native assertions and process statuses, not human-readable PASS wording,
  as the runtime-A metadata, IOCP completion and ARM dispatch functional oracles.
  Preserve all profiles, fuzz runs, structured platform classifications,
  coverage thresholds and benchmark sample contracts.
- Split hosted complete acceptance into four isolated groups using the same
  source- and hash-bound fresh Stage3 candidate. Keep candidate artifacts
  unverified and non-release-eligible until every group and final installed
  compiler checks pass. Preserve all cases and profiles, fresh per-job kernel
  containment and serial workers, with the configured critical path still
  bounded to 20,700 seconds. Reject damaged, substituted or incomplete inputs
  before installation and retain bounded group-specific failure diagnostics.
- Select the existing reviewed CUDA-compatible ASan shadow mapping for the
  physical CUDA foundation canary, rather than its default inaccessible gap.
  Keep heap/UAF/stack/global/poison/leak diagnostics and the existing finite
  address, aggregate memory and task limits; native-library leaks still fail.
- Run hosted LLVM dialect, instrumentation-link and ARM object probes, plus the
  conditional frozen SDL3 loader-bridge build, only inside a verified native
  platform scope. Keep the 2 GiB ceiling, zero swap, serial workers and task
  limits; use ignored project-local scratch and preserve SDK/import rejection.
- Invoke the bounded instrumentation soak through Bash instead of requiring an
  executable bit on the capped-regression helper, so actual compiler/emitter
  instrumentation acceptance reaches its native soak checks.
- Route `seen test --profile sanitizer-thread` through attested compilation and
  reviewed generated-executable admission with a finite hard virtual-address
  limit. Propagate admission/startup failures instead of allowing a sanitizer
  runtime to lift an inherited soft limit and appear to pass.
- Validate formatter TextEdit JSON by parsed UTF-16 range and replacement
  values instead of pinning decimal number spellings. Keep equivalent JSON
  number encodings valid and verify the real LSP JSON-RPC consumer.

- Lower source generic classes with String/Array arguments through concrete field
  types and method ABIs, retaining String aggregates and native Array references
  rather than mismatched erased slots. Preserve runtime-owned container ABIs and
  ordinary word/class instantiations; reject unsupported aggregate-by-value,
  open, trait and native method specializations. Cover constructor, getter/setter,
  overwrite, adjacent fields, aliases, nested demands and function boundaries
  without introducing aggregate boxes.
- Apply generic ABI/body checks to inferred descriptor calls as well as explicit
  type arguments, preserving move/borrow cleanup metadata. Honor lexical
  intrinsic-name shadowing, emit typed zero defaults and retain null-accepting
  Array runtime and ordinary source function/method parameter contracts instead
  of asserting invalid nonnull inputs.
  Preserve the existing boxed Result-constructor ABI only for its verified
  standard-library declarations, not same-spelled user functions.
  Reuse local frontend-node construction and explicit driver String types in
  frozen-bootstrap-sensitive compiler paths.
  Substitute generic type operands of `is` without rewriting same-named value
  bindings, and restrict enum-tag checks to known enum variants.
- Recognize the verified standard hash-map `__default` declaration through the
  existing canonical-module, real-source-path and signature checks, retaining
  typed zeros without granting user or hosted lookalikes intrinsic behavior.
- Extract async task-group barrier arrays through concrete return signatures
  instead of unsupported bare generic return slots; preserve job, array, result
  container and error ownership without weakening the generic ABI guards.
  Use the same concrete Array boundary in executor Result-inference fixtures,
  retaining generic scalar/class bit-preservation and repeated cleanup coverage;
  reject unsupported bare-generic Array erasure before producing a native file.
  Cover worker-local shutdown rejection and idempotent owner shutdown after
  close, including preserved completion state and resource baselines.
- Decode package-map rows into one caller-owned record reused for the complete
  scan, resetting every field on valid and invalid input and releasing the owner
  after use. Keep the frozen bootstrap boundary on its reference ABI instead of
  returning an unsupported cross-module aggregate or allocating state per row.
- Pass every type-parser argument explicitly in bootstrap-sensitive builtin
  return-type and generic aggregate analysis, avoiding omitted default String
  slots in the frozen seed's calls.
- Correct sanitizer guidance: LLVM 20 ThreadSanitizer requires unlimited virtual
  address space; a finite shadow allowance is not certified TSan execution and
  does not authorize changing the host policy.
- Bind reactor, stream/process/DNS, task-context and async-stress acceptance to
  the candidate compiler and invoke their Bash entrypoints independently of
  checkout executable bits. Keep native assertions, rejection cases, sanitizer
  runs and coverage gates authoritative instead of matching fixture PASS text.
  Apply the same executable-result authority to quantized SIMD and I/O overlap
  fixtures while retaining their numeric, code-generation and evidence checks.
- Add creator-confined native Vulkan streams and retained timeline events with
  bounded submission slots, nonblocking cross-stream dependencies, retryable OOM
  admission and ownership-preserving uncertain submission/device-loss handling.
  Shutdown rejects outstanding work, events and prepared-command borrowers.
- Decode a quantized store's single active tail lane once while preserving its
  requested 128/256/512-bit mask and output bounds. Retain all raw paired timing
  samples across the complete 21-case quantized benchmark matrix, independently
  validate medians against the unchanged five-percent ceiling, and record
  allocator peak, actual benchmark-child RSS, source/compiler identity and
  read-back limits. Drain known benchmark owners before returning a hard
  performance failure; do not silently drop later measurement cases.
- Add experimental bounded Vulkan command graphs with explicit dependency/hazard
  validation, graph-owned intermediate leases, retained pipelines and persistent
  descriptor/command resources. Record a reusable multi-kernel batch once and
  preserve checked faults, uncertain-admission progress and partial-owner drain.
  Add native two-query timestamp profiling with exact unsigned clock wrapping,
  nonblocking availability and fixed result scratch; unavailable profiling data
  no longer prevents reuse or shutdown after native work has retired.
- Add explicit bounded host-mediated transport between distinct native Vulkan
  devices, with byte-prefix progress, chunked cancellation/deadline checks and
  independent source/destination shutdown. This route is never chosen implicitly
  and does not claim peer DMA or physical multi-GPU certification.
- Add experimental CUDA peer capability/access owners and retained cross-ring
  device transfers. Native peer transfers require explicit enabled access and
  caller-declared CUDA runtime linking; same-device copies are not advertised as
  peer support, and unsupported peer routes never silently fall back to the CPU.
  Reject malformed native catalog counts and non-Boolean or same-device peer
  replies while preserving original SDK failure codes.
  Keep confirmed peer activation separate from uncertain cleanup ownership and
  revalidate the active route before copy admission.
- Track Vulkan loss per native context while retaining lifetime-valid cleanup
  identities. Deny new resource, stream, mapping, graph and pipeline work without
  dropping pending owners; require real native retirement even after sibling
  loss or failed observations. Preserve checked shader faults and independent
  contexts, classify pool/fragmentation exhaustion as OOM and object ceilings as
  limits, and permit explicit retry after confirmed recoverable OOM rejection.
- Add a bounded native Vulkan persistent-loop qualification harness with actual
  cache restore, five warmups, 30 raw timing samples, a 1,024-cycle soak and
  independent numeric readback. Observe SDK-boundary acquisitions, reject hot
  resource/cache/descriptor creation and fence/global-idle calls, and require
  designated negative-guard exits. Retain owner-drain, native memory requests,
  RSS, transfer/fallback counters and explicit software-reference qualification;
  do not equate requested memory with measured physical VRAM.
- Add bounded explicit caller-policy CPU fallback for retired OOM/device-loss
  operations, preserving original GPU diagnostics and actual CPU failures.
  Counters distinguish admission, successful/failed outcomes and abandonment;
  disabled, pending or ineligible work never silently executes on the CPU.
  Reject aliased borrowed diagnostics without consuming the retained owner.
- Add experimental reflected Vulkan pipeline and prepared-dispatch owners with
  entry-specific descriptor validation, official SPIRV-Tools conformance checks,
  physical shared-storage accounting and explicit application/device API limits.
  Retain completed shader-fault bits and timeline progress; reject reuse rather
  than erasing a checked failure. Transfer existing fault-word mapping leases
  without acquiring a conflicting second buffer borrow.
  Reject empty-success pipeline, descriptor and command identities before
  dependent SDK calls; release partial native construction exactly once.
- Bind native pipeline-cache envelopes to artifact, entry, device and driver
  identities. Preserve typed cancellation/timeouts, reserve the `.pending`
  staging namespace and recheck admission immediately before atomic replacement;
  distinguish pre-publication failure from committed durability failure.
  Reject nonregular cache inputs through nonblocking descriptor acquisition and
  pre-admit array-growth, retained-copy and hash scratch budgets before allocation.
- Release owned nullable JSON lookup boxes while retaining borrowed reflection
  nodes, preserving exact allocation baselines on valid and malformed artifacts.
- Preserve finite JSON floating-point values in incremental, compact and pretty
  serialization with bounded, nearest-even 17-digit Seen formatting. Keep signed
  zero and out-of-integer-range values; explicitly reject NaN and infinity.
  Preserve representable native parser subnormals without admitting overflow or
  nonzero underflow-to-zero.
- Keep JSON numeric-formatting dependencies reachable through both compiler
  bootstrap entry imports and curated roots, avoiding undefined formatter
  symbols at the final link.
- Emit relaxed SPIR-V atomics without storage-memory semantics bits, preserving
  source ordering and satisfying Vulkan's non-relaxed storage-semantics rule
  without strengthening fault-flag atomics unnecessarily.
  Use implicit Workgroup array layout unless explicit-layout features are enabled,
  rather than emitting unsupported `ArrayStride` decorations.
- Keep instrumented module functions and data in individually collectable sections,
  preserving unused-import SDK isolation under sanitizer builds.
- Release compiler-created scalar `print`/`println` formatting temporaries after
  output while preserving borrowed caller Strings and static Boolean text.
  Keep allocating floating-point formatting out of the read-only ABI class.
  Reuse width- and signedness-aware conversion for fixed-width integer and
  floating-point aliases instead of forwarding a numeric register as a String.
- Keep GPU and Gate 0 acceptance on native values, resource traces, structured
  errors and coverage rather than fixture PASS wording or source-presence pins.
- Consume POSIX file-close ownership after one native attempt even on failure,
  preserving the reported error while clearing and releasing the opaque handle.
  Prevent close retries from reaching reused descriptors and verify exact
  allocation cleanup under fast, ThinLTO, UBSan and ASan.
  Repeated close reports no effect without attempting native close again.
- Release filesystem context, range and write-all progress Result containers on
  success and propagated failure while preserving their transferred payloads.
- Add `File.openNonBlocking` without changing ordinary `File.open` behavior.
  Retire newly exclusive-created files after post-open metadata or wrapper-allocation
  failures without removing pre-existing or competing paths.
- Store repr(C) literals through typed pointers as aggregate values, not their
  temporary addresses, and release the copied literal storage. Preserve mixed
  fixed-width fields, adjacent-record canaries and stable live allocation
  across repeated stores under all four native execution profiles.
- Emit pointer/64-bit integer casts from physical ABI metadata rather than
  treating the language `Ptr` spelling as a no-op and generating malformed IR.
  Keep native `Ptr`/Array/List field projections as pointers while retaining
  typed `*T` address and class-handle word ABIs.
- Keep the native command-result aggregate bridge independent of lexical math
  intrinsic dispatch. Imported process helpers retain success and captured output
  for successful, failed and empty-output commands during compiler self-hosting.
- Preserve the element identities of builtin `Array<T>.get` and `String.split`
  in deterministic effect analysis without granting intrinsic purity to
  same-spelled user classes or unresolved methods.
- Keep generated callback IDs and definitions module-owned across recursive
  lowering. Reserve identities before nested callbacks and parallel bodies;
  stop recursive snapshots from discarding definitions or rewinding body IDs.
- Run the reproducibility producer's default/full/ThinLTO matrix as native
  Linux x86-64 builds and bind the executed mode/package flags to recorded
  commands and build-input identities, instead of selecting the cross-target
  path where full LTO is deliberately ineligible.
- Give native Linux runtime C units stable directory-descriptor input identities
  without changing the caller working directory or copying source trees.
  Runtime-object cache schema v5 separates the new identity and caller search
  context from old physical-path-dependent objects.
- Preserve Clang's original include, forced-header, macro-file, environment,
  sysroot and framework search semantics instead of partially reinterpreting
  its option families; retain native default/full/ThinLTO raw-artifact checks.
- Shell-quote checkout discovery and runtime-shim availability paths so
  installations with spaces retain their common TEE, SGX and SEV source shims
  instead of silently dropping them from native links.
- Validate baseline repository revisions as Git object IDs rather than binary
  SHA-256 digests, while retaining SHA-256 for compiler and environment bytes.
- Capture live baseline inputs for no-argument acceptance, bind nested probes
  to their own attested compiler scopes, and propagate actual probe failures
  before publishing evidence instead of hashing failed command output.
- Replace required-CI source-string wiring assertions with the actual
  outside-containment rejection contract; keep parsed workflow checks and
  native acceptance gates authoritative.
- Make instrumentation fixtures release temporary name arrays, borrowed-success
  result containers, owned errors, plans and contexts. Require exact live-memory
  cleanup and retain ASan/LSan checks; add a complete ownership example.
- Check instrumentation execution counts through validated JSON reports instead
  of CLI wording, and remove build/test instrumentation source-string pins while
  retaining validation, fuzz, benchmark, coverage and native execution gates.
- Validate ownership-trace ASCII identities with a compiled character scan
  instead of per-character Python generators, preserving length bounds,
  duplicate-field rejection and typed errors. Keep the pinned hard 5% benchmark
  threshold unchanged.
- Borrow bounded immutable launch inputs when constructing deterministic contexts,
  releasing temporary capture records on success and failure instead of retaining
  copies of every process argument. Check native snapshot bounds, disabled mode,
  empty environment values and ambient-mutation isolation, including UBSan.
- Preserve exact origin-qualified lock nodes when two aliases select the same
  package identity from different registries; continue rejecting foreign-origin
  substitution in normal, locked, and frozen modes.
- Give hosted-source free functions native identities bound to verified origin,
  archive and source-module ownership. Preserve lexical imports, private helper
  calls and function addresses across same-named packages, while keeping explicit
  foreign/export ABIs and local prebuilt object bytes unchanged.
  Keep module-alias calls and function values qualified through lexical shadowing;
  resolve async return metadata, initializer registration and intrinsic wrappers
  to the same native owner. Correct first/middle/last async-registry lookups.
- Exercise local registry publication and consumption through authenticated
  loopback HTTPS, signed metadata, quarantined submissions, and real archive
  integrity checks instead of the removed filesystem publication protocol.
- Preserve portable transitive object provenance and hash-pinned dependency
  interface modules in prebuilt packages; check downstream fast/ThinLTO
  execution and reject malformed provenance, collisions and symlink redirection.
- Verify read-only installed payloads through freshly bound copied compilers,
  isolated project-local caches, portable native execution and genuine runtime
  compiler/cache failure controls without source-tree or stale-object fallbacks.
- Separate AMDGPU numeric/specialization parity from capability/artifact checks,
  retaining all four profiles, native instruction validation and seeded fuzzing
  as mandatory gates within unchanged bounded test deadlines.
- Test copied compiler-fixture metadata with real native success and failure
  controls; reject missing logs, malformed or failed statuses and stale binaries
  before execution instead of trusting an executable filename alone.

- Run line/extension, local native-dependency and package-prerequisite regressions
  through the selected attested compiler. Audit CPU isolation against that actual
  binary, with bounded dependency reads even when legacy output paths are absent.

- Bind bundled CUDA, stream-token, checked-allocation and CLI regression gates
  to the runner-selected attested compiler; replace obsolete role-marker checks
  with numerical scope readback while retaining native and rejection controls.

- Preserve target-specific C scalar extension attributes across extern
  declarations, imported aliases, renamed wrappers and call sites without
  changing the Seen-internal ABI; cover signed narrow callback boundaries.

- Add contained LLVM optimizer/object failure probes with native fast/ThinLTO
  controls, preserving bounded tool identities and rejecting invalid requests.
- Migrate the historical compiler regression suite to attested serial execution
  and private retained artifacts without deleting shared caches or replacing
  bounded LLVM tools.
- Keep expected allocator-abort inputs under their dedicated native harness
  instead of discovering them as exit-zero unit tests.
- Correct JSON-RPC and nesting-budget fixture brace escapes and assert their
  decoded input bytes before testing parser behavior.
- Refresh reproducible-program fixtures with the required source epoch pin and
  exercise bitwise token kinds, spellings and EOF through the shipped lexer API.
- Bound shared fixture coverage merging and export to one worker, the optimizer
  VMEM ceiling and a hard command timeout; retain fail-closed tool errors.
- Distinguish imported test helpers and harness-driven program inputs from
  standalone tests in native and host discovery, retaining their owning gates.
  Keep the large-JSON gate's serial flags compatible with attested execution.
- Preserve concrete generic receiver return types through method and chained
  lookup, including String-valued maps, without losing qualified-owner identity
  or resolving a missing method against an unrelated same-named class.
- Keep HashSet constructor type arguments explicit and give the basic file-I/O
  fixture newly owned ignored scratch independent of the package working directory.
- Launch deterministic time compatibility tests with bounded startup inputs,
  preserving immutable clock capture and auditing fast and ThinLTO executables
  before execution through the attested time-contract harness.
- Lower StringHashMap capacity and load-factor queries against the native map
  layout without nonexistent source-method declarations. Preserve explicit
  factory type arguments and cover integer- and String-valued native maps.
- Preserve concrete Option payload layouts through both default-value call
  paths, loading only present payloads and merging typed String, scalar and
  aggregate values instead of eagerly selecting erased integer words.
- Preserve signed evdev statuses through structured errors, report allocation
  failures without invented native codes, and explicitly widen Steam app IDs
  at the reusable helper boundary. Cover native-status width boundaries.
- Document asynchronous byte-stream ownership, partial progress and explicit
  cleanup, distinguishing direct-ready memory streams from OS completion I/O.
- Restore byte-storage, synchronous-stream, bounded-adapter and UTF-8/endian
  API documentation with ownership, limits and links to compiling examples.
- Isolate standalone artifact-namespace probes from inherited rebuild roles
  without changing their real resource limits or production rejection guards.
- Honor the runner-selected compiler in legacy CLI, allocation, native-dependency
  and GPU regressions; retain aliases, attested scopes and negative
  dependency/ABI cases, and bound native fixture execution with hard timeouts.
  Inspect the selected CPU compiler's dependencies even when default build
  paths are absent, and keep baseline evidence tied to the same selected binary.
- Preserve genuine compile logs and statuses when GPU probes are copied into
  case-specific executables. Reject missing, malformed, failed and stale
  fixture evidence without bypassing compile-status checks.
- Split GPU IR input ownership from reflection/CLI acceptance so both mandatory
  gates retain cold fast, ThinLTO, undefined- and address-sanitized execution
  within bounded test deadlines, without dropping reflection hashes or fuzzing.
- Separate Metal numeric/specialization parity from synchronization/artifact
  acceptance, retaining four compiler profiles and both seeded fuzz gates
  within the same bounded test deadlines.
- Separate PTX numeric/specialization and packed fuzz from capability/hardware
  acceptance, retaining all four compiler profiles, official assembly and
  designated-device execution without increasing test deadlines.
- Separate GPU foundation metadata coverage from explicit Vulkan software-
  reference coverage while retaining all profiles, fault cases and parser fuzz
  thresholds. Keep the fault-profile merge bounded and single-worker too.
- Add raw-IR phase regressions for cold/warm caches, SDK-independent cross-
  target emission, no object/link outputs and retained native-policy rejection.
- Export raw module IR before optimization and native object emission, including
  generated test mains; bypass object caches for IR-only requests and defer
  native SDK discovery without relaxing ordinary cross-compilation policy.
- Preserve special-token error positions before releasing tokenizer scratch
  arrays, avoiding use-after-free in disallowed-token and output-limit errors.
- Pair character strings with their UTF-8-length allocation size, and release
  BPE symbol, substring, result-container and decode temporaries on success
  and rejection. Exercise cold/warm exact live-byte and reserve baselines in
  fast, ThinLTO, undefined- and address-sanitized tokenizer lifecycle tests.
- Preserve imported callback signatures and opaque pointers through parsing,
  semantic checking and LLVM mapping; retain source coordinates and reject
  malformed callback types before code generation. Share fixed-width C
  function/record mappings and test signed, floating and raw-pointer native
  roundtrips instead of widening C values into incompatible Seen types.
- Add experimental pinned CUDA staging owners with fixed byte/ticket ceilings,
  retained initialization and cleanup failures, source dependencies for
  asynchronous H2D/D2D/D2H copies, and explicit consumer acknowledgement.
  Private-stream observation drains uncertain or unqueryable events without
  waiting, while preserving the error and rejecting poisoned output.
  Exercise CPU-only imports, cross-ring rejection, late-deadline ownership and
  measured source coverage; retain native initialization failure diagnostics.
  Add seeded byte-range reuse, multi-submission completion and stale-ticket
  regressions with per-cycle live-resource checks and bounded RSS telemetry.
  Require a bounded 60-second native lifecycle test with exact live cleanup,
  stable recyclable reserve and a parent-owner survival oracle.
  Full hardware/sanitizer certification remains separate.
- Add an explicit CUDA-compatible ASan shadow layout, retaining strict leak and
  access checks and fixed resource limits. Negative controls verify ordinary and
  newly shadowed address ranges; native-library leaks remain acceptance failures.
- Add nonblocking CUDA event observation through the existing opt-in resource
  ABI and `CudaEvent.poll()`, preserving pending/error ownership without event,
  stream or device synchronization. Include pinned-byte hardware round trips
  and deterministic pending/error probes.
- Add owned, fixed-capacity Vulkan staging rings with synchronous checked host
  spans, asynchronous byte transfers, retained completion tickets and consumer
  acknowledgement. Backing and native commands are preallocated; host-coherent
  storage is explicit and does not claim OS page locking.
- Add preallocated Vulkan asynchronous byte-copy queues with private timeline
  completion, retained buffer leases, OOM retry, uncertain-submission quarantine
  and explicit supported unified-memory access. No per-copy native fence,
  resource creation, global idle wait or silent fallback is introduced.
- Add checked, lease-owned Vulkan host mappings over pooled buffers, with
  coherent sharing, exclusive noncoherent visibility operations and retryable
  cleanup ownership. Native byte-copy submission remains separate.
- Add bounded device execution checks for Seen-emitted PTX layout, packed
  values, integer atomics, subgroups and FP16/BF16 matrices on SM89, with independent value/fault oracles
  and separate hardware evidence. Add a focused regression entry point that
  retains exact-version builder admission and scope-attested containment.
- Add bounded staging reservations, checked buffer byte borrows and validated
  Vulkan timeline feature admission. Submitted staging metadata retains its
  range until native completion and consumer acknowledgement, preventing reuse
  of unread download bytes; native copy submission is a separate API.
- Add typed pooled GPU buffers, explicit memory kinds and device-wide commitment
  budgets. Reuse bounded free ranges, report native allocation padding and
  unknown residency accurately, and retain failed or late cleanup ownership.
  Vulkan resource creation uses direct FFI with Seen-owned policy and state.
- Add move-only resource context leases with device-wide quotas, generation
  validation and shutdown ordering that prevents native context destruction
  while resource owners remain alive.
- Add explicit Vulkan 1.2 discovery and owned native device/context creation in
  Seen, with optional free-memory reports, device kinds, bounded SDK metadata,
  software-device opt-in and a Mesa software reference acceptance suite.
- Add Seen compute backend identities, bounded device metadata and discovery
  catalogs, with independent owning snapshots, explicit provider membership,
  duplicate/quota rejection and cleanup checks. CPU-default imports require no
  accelerator SDK; native device/context creation remains separate.
- Add move-only GPU device/context ownership with explicit provider dispatch,
  generation-checked quotas, cancellation/deadline admission and retained late
  cleanup failures. Verify lifecycle behavior with a test-only native-call oracle.
- Add experimental Seen-to-MSL source emission for macOS 13/14/15, a reflected
  native Metal buffer ABI, structured helper/loop lowering, checked scalar and
  vector memory, and bounded threadgroup storage. Add shared scalar CPU witnesses
  and explicit separation from Apple SDK validation and device execution.
- Add Metal packed floating/integer word conversions through shared scalar plans,
  bounded specialization clones and independent CPU numeric witnesses.
- Add checked Metal integer atomics, bounded strong compare/exchange and native
  execution barriers, with MSL 3.2 scoped acquire/release and standalone fences.
  Reject unsupported target/order combinations explicitly.
- Certify HIP artifact integrity, source relocation and deterministic HSA code
  objects with the pinned LLVM toolchain and malformed-input fuzzing.

- Add a Seen fixed-worker executor with typed Send admission, bounded queues,
  worker-assisted nested joins, cancellation, deadlines and deterministic drain.
  Add task groups, executor-aware wait groups, barriers, typed queues and
  deterministic checked integer reductions.
- Add independent CPU/blocking pools with bounded workers and queues, explicit
  placement snapshots, and narrow affinity/NUMA platform normalization.
- Add bounded reactor readiness and indexed deadlines; owning asynchronous
  byte spans, pipe/socket streams, process spawning and reaping, DNS queries,
  owned task-context captures, redacted diagnostics and monotonic progress.
- Add bounded completion I/O with explicit Linux io_uring, Windows overlapped
  and macOS worker backends; cancellation, partial-read and device acknowledgement
  ownership contracts; and trace-based overlap/resource evidence.
- Add portable SIMD vectors and masks, checked multiversion planning, 512-bit
  spellings, masked memory operations, packing, prefetch and SIMD reports.
  Add x86 AVX2/AVX-512/VNNI/BF16 and ARM NEON/SVE lowering with OS-state checks,
  explicit scalar fallback and isolated target-specific functions.
- Add checked quantized decoding and scalar/vector parity fixtures for GGML
  Q8_0, Q4_0, Q4_K, Q2_K and IQ3_XXS with its E8 codebook, plus MXFP4 and
  finite E4M3FN layouts. Add bounded tensor-loop proofs and vectorization reports.
- Add typed GPU frontend validation, structured GPU IR, explicit precision and
  cooperative-operation rules, reflection manifests and rejection fixtures.
  Add SPIR-V/Vulkan emission, capability validation and pinned-toolchain checks.
- Add the experimental CUDA/PTX emitter with shared GPU artifact ownership,
  scoped atomics, subgroup collectives, packed precision, bounded specialization
  materialization and checked native FP16/BF16 cooperative matrices. Add
  seven-target launch/reflection checks and a digest-pinned NVIDIA assembler.
- Add experimental HIP/AMDGPU LLVM emission for five targets, reflected HSA v5
  launch arguments, checked scalar/vector memory and structured control flow.
  Add pinned LLVM code-object validation and independent CPU execution of
  normalized emitted LLVM for numeric, bounds and launch-geometry checks.
- Add HIP scoped atomics, packed conversions, bounded specialization, native
  wave collectives and checked FP16/BF16 cooperative matrices on CDNA targets.
  Verify native MFMA instructions and independent scalar/addressing goldens.
- Add execution, cancellation, allocation and resource-lifetime regressions,
  sanitizer profiles, stress fixtures and machine-readable software evidence.

- Closure parameters are inferred without a declared function type: `|x|`
  takes its type from the first call of the bound closure (`square(4)`) or
  from how its body uses it (`acc += x` with `acc: Int`). When nothing
  determines it, the error names the parameter and suggests a typed binding;
  there is no unknown-type fallback.
- Generic methods of plain classes (`fun upload<T>(b: GpuBuffer<T>)`) are
  compiled once per concrete type-argument set, as generic functions are.
  A generic method of a generic class is still
  `E_GENERIC_METHOD_SPECIALIZATION`.
  Each compiled copy infers its parameter conventions from its own body, so
  a copy that mutates an argument (`bag.add(value)`) is no longer rejected
  as a write through a borrowed parameter.
- `assert` is in the implicit prelude, in all six keyword languages.
- Type names that are not ASCII (for example an Arabic `data struct`) now
  compile; their LLVM names are quoted, and diagnostics keep the source
  spelling.

### Removed

- The standard-library modules `net/poll`, `net/tcp`, `input/gamepad`,
  `audio/audio` and `graphics/renderer` did not compile and are deleted.
  `input/gamepad_unified`, `audio/openal`, `graphics/gpu` and
  `graphics/shader` remain.

### Changed

- `AsyncEventLoop.register(task, descriptor, interest, timerDeadline, ctx)`
  takes the callback job alone. The old form also took a borrowed witness
  view of the same job, so a matching registration aliased one owner as two
  arguments and the 0.23 ownership checker rejected it
  (`E_OWNERSHIP_USE_AFTER_MOVE`): only a mismatched witness could reach the
  call. `T` is closed, so no witness is needed; the unusable
  `OwnedAsyncIoJob.bind` is removed (use `own`). A rejection still returns
  the exact job and descriptor.
- `AsyncIoLeaseCounter.release()` returns
  `Result<Bool, Refused<AsyncIoLeaseCounter, AsyncError>>`. It returned a
  status while consuming the counter, so a release refused for outstanding
  leases could not be retried and leaked the counter; the refusal now hands
  the live counter back (`async.unavailable`, operation `io.lease.release`).

- `&local` is the address of the local's slot for every type, a class local
  included, so `*(&c)` is `c`. A class local had yielded its handle, so
  `*(&c)` loaded the object's first word. The object's own address is the
  explicit cast `c as *T` (or `c as Int`); `@repr(C)` data locals are stored
  in their slot, so `&info` still passes the struct to C.

- A fallible `release()` hands its owner back when it fails. The GPU
  owners (`GpuDevice`, `GpuContext`, `GpuContextLease`, `GpuAllocator`,
  `GpuRangeSet`, `GpuBufferRegion`, staging rings and slices, Vulkan streams,
  events, timestamp pools, graphs, pipelines, dispatches, mappings and copy
  queues, CUDA staging and peer links, fallback attempts and statistics) and
  the I/O owners (`AsyncTcpSocket`, `AsyncFdStream`, `CompletedFileIo`,
  `AsyncFileCompletionQueue`, `IoQueue`, `IoRequest`, `IoCompletion`,
  `IoRejectedSubmission`, the io_uring, IOCP and macOS open-failure owners)
  return `Result<Bool, Refused<Self, E>>`: on failure such as `gpu.busy` the
  error carries the object in `owner`, so the caller retries or inspects it
  (`device = refused.owner`). Before, a failed release consumed the owner and
  dropped it. The generic owners `GpuBuffer<T>` and
  `WorkerCompletionQueue<T>`, and `MacPositionalQueue`, which releases one,
  return `Refused` the same way: the compiler now gives a generic class whose
  body names a partially open aggregate (`Refused<GpuBuffer<T>, GpuError>`)
  one concrete class per closed use instead of rejecting it with
  `E_GENERIC_AGGREGATE`. Ten GPU contracts that check a busy release now run under the full
  rules.
- `AsyncByteSpan.take` and `AsyncFdStream.take` return the rejected owner:
  their error type is `core.ownership.Refused<OwnedBuffer<UInt8>, AsyncError>`
  and `Refused<OwnedHandle, AsyncError>`, carrying the error and the caller's
  buffer or still-open descriptor. Before, a rejection consumed the owner, so
  the caller could neither retry nor close a rejected descriptor.
- `Mutex.lock`, `RwLock.read` and `RwLock.write` borrow the lock and the
  `LockOrderTracker` instead of moving them into the guard. The guard reaches
  both through a `Link`, so the caller can lock again after releasing it.
  `Mutex`, `RwLock` and `LockOrderTracker` are `@linkable`.
- `GpuVulkanCommandGraph.prepare` always takes ownership of its region and
  node arrays and returns them inside the error on a preflight rejection.
  Passing the same owner twice is now a compile-time error. sync.atomic, async.completion_io,
  io.completion_queue, async.pools and io.worker_queue follow the full safety
  rules.
- A worker I/O job owns its outcome while it runs and returns it to the
  queue at join (`WorkerIoJob.intoOutcome`); the outcome is no longer shared
  by aliasing. The I/O overlap timestamps are atomic cells.
- async.task_diagnostics and async.queue now follow the full safety rules.
- The standard library modules async.dns_wire, async.join_report,
  async.barrier, async.reduction, async.wait_group, collections.list_utils and
  collections.vecdeque now follow the full safety rules.
- `AsyncDnsQuery.release` and `AsyncDnsResolver.release` no longer consume
  the wrapper. A failed release keeps every owner so the caller can retry;
  after success the caller frees the empty wrapper. `OwnedAsyncIoJob.own`
  registers a reactor job without aliasing the notice.
- `AsyncProcessSpawner` owns its quota counter directly instead of linking to
  it, so the counter stays `Send`. `IoRequest` keeps its own copy of the
  caller's context from creation instead of borrowing it in a field.
- The Vulkan command graph takes a link to a caller-owned timestamp pool
  (`Link<GpuVulkanTimestampPool>?`, null when untimed) instead of consuming an
  `Option` of the pool. The caller keeps the owner and releases it.
- Trait implementation methods are keyed by (type, trait, method). One trait
  can now be implemented by several classes in one module, a class can
  implement two traits that share a method name, and an ambiguous direct call
  is reported as `E_METHOD_AMBIGUOUS`. A call through a generic bound uses the
  bound's trait.

- Declared `@send`/`@share` generic classes are now Send/Share per
  instantiation, exactly when that instantiation's fields are (like Rust's
  auto traits). `Option<T>` is Send when `T` is.
- The executor gains `ExecutorOwnedJob<T>.own(value)` for a job that is its
  own witness; passing one owner as both job and witness is now rejected.

- Types with a user `drop()` may now be created inside a `region { }`. Their
  destructors run exactly once when the region ends, newest first, and all
  of them run before the region's memory is released, so a destructor may
  read other objects in the same region. `@c_resource` types are still
  rejected (`E_REGION_DROP_TYPE`) and belong in `outside { }`.
- Fields can be moved out of any owner one at a time: a local, a parameter
  or a receiver. Using the whole owner after a field move is still an
  error, and the error names the moved field.
- An unannotated parameter never consumes its argument by default: its
  convention is the written one, else the inferred one, else a borrow.
- **Breaking:** a file is compiled only when something imports it or the
  manifest lists it. Implicit inclusion of `<stem>_*.seen` companion files was
  a bug and is removed.
- **Breaking:** taking an object's address, as a raw pointer or as an
  integer (`obj as Int`), needs `unsafe`; making a pointer from null, an
  integer or another pointer does not. Freeing a module global needs `take`
  or `replace`, even inside `unsafe`.
- A local function, class or renamed import named like a prelude or builtin
  name (`Some`, `None`, `Ok`, `Err`, `Link`) shadows it within its module.
- Standard-library and compiler modules are always parsed with English
  keywords, so a program written in another keyword language can import them.
- An expression `a ?: b` whose arms are a borrow and an owned value now frees
  the owned arm only when it was chosen (a runtime drop flag), instead of
  being rejected.
- Moving fields out of an owned receiver works like a destructor: a final
  `this.free()` releases only the fields that were not moved, including
  nested paths.

- **Breaking:** `unsafe` is now enforced (FEL-3116). Outside an `unsafe` block
  or an `unsafe fun`, these are compile errors with the stable code
  `E_UNSAFE_REQUIRED`: raw pointer dereference (`*p`), address-of (`&x`),
  indexing and arithmetic on `*T` bindings, the `ptr_deref*`, `ptr_store*`,
  `ptr_add` and `ptr_alloc_*` intrinsics, `transmute`, the raw memory
  intrinsics (`stackAlloc`, `constructAt`, `cstr_to_str`, `seen_pool_free`,
  `simd_unsafe_*`), calls to `extern` functions and calls to an `unsafe fun`.
  Earlier compilers only wrote a comment into the generated IR and kept
  compiling. The diagnostic names the operation, the file, line and column,
  and how to fix it. `unsafe fun` (and `@unsafe` on methods) is new syntax; its
  body is an unsafe context and calling it requires one. Taking a function
  value of an extern or unsafe function also needs `unsafe`, and global
  initializers are checked. A mutable global of an ordinary type is now
  thread-local (one copy per thread, initialized at thread start), so using it
  needs no `unsafe` and cannot race; globals of synchronised types stay
  process-shared, and only replacing one needs `unsafe`. There is no opt-out: the rule applies to
  all code. Write `unsafe` once, at the binding: a pointer-free foreign
  declaration marked `@safe` is called like any Seen function, and a
  pointer-taking one gets a safe wrapper (`@safe` on a pointer signature is
  `E_UNSAFE_SAFE_DECLARATION`). See `docs/migration/unsafe-enforcement.md`.
- **Null dereferences stop the program by default (FEL-3121).** Reading or
  writing a field, calling a method, or indexing through a `null` object handle
  now prints `PANIC: null dereference: <kind> on a null object at
  <file>:<line>` and aborts, instead of reading invalid memory. Before this
  release the check needed `--null-safety`, and that flag emitted nothing. The
  check is a compare and a branch to a cold block and is removed where the
  handle is proven non-null. It has no opt-out; `--null-safety` is accepted
  and ignored.
- **Integer arithmetic is defined for every input (FEL-3121).** `+`, `-`, `*`,
  unary `-` and `abs()` wrap in two's complement in every profile; the compiler
  no longer marks user loop counters, negation, `abs()` or folded constant
  multiplications as non-overflowing, which let the optimizer assume overflow
  never happened. Division and remainder by zero print `PANIC: integer division
  by zero at <file>:<line>` and abort, and the minimum integer divided by `-1`
  wraps. `--panic-on-overflow` remains the trapping mode and now also covers
  loop counters.
- **Floating point is strict IEEE 754 by default.** The compiler used to mark
  every floating-point operation `fast`, fuse `a * b + c`, and pass
  `-fp-contract=fast` to code generation, so results could differ from Rust,
  C++ and Zig and NaN, infinity and signed zero were not reliable. Operations
  now carry no fast-math flags and are not fused, in every profile. `x + 0.0`,
  `x * 0.0` and `0.0 - x` are no longer simplified. Numeric results of
  existing programs can change in the last bits, and loops that relied on
  reassociation to vectorize a floating-point sum run slower. Add `@fast_math`
  to a function, or pass `--fast-math` for a whole program, to get the old
  behaviour.
- `--panic-on-overflow` works again: it produced IR the optimizer rejected.
- **Null is checked at compile time.** A class type `T` no longer accepts
  `null`; only `T?` does (`E_NULL_NOT_ALLOWED` for `null` assigned, returned,
  passed or stored as a `T`). A `T?` must be checked before it is used as a
  `T` (`E_NULLABLE_UNCHECKED`, for locals, parameters, fields and call
  results). `if x != null`, `if x == null { return }` and `while x != null`
  smart-cast a `T?` local or parameter, and `x?.field` and `x ?: fallback`
  now work on `T?` values (they used to read the Option box as the object).
  Passing a `T` to a `T?` parameter, assigning it to a `T?` local or storing
  it in a `T?` field now boxes it; before, the raw handle was stored and read
  back as a box.
- **Definite assignment.** Reading a local of any type on a path where it may
  not have been assigned is a compile error (`E_UNINITIALIZED_READ`). The
  analysis covers branches, loops, early exits, `try`/`catch` and
  short-circuit operators.
- `--panic-on-overflow` now also traps on unary minus, `abs()`, out-of-range
  shift counts and overflow of fixed-width integers (`Int8` ... `UInt64`).
  Without the flag, shift counts are reduced to the operand width instead of
  producing an undefined result.
- **Indexing is always bounds-checked.** Indexing an array, string or buffer
  out of range now stops the program instead of reading or writing other memory
  or quietly returning a default value. The message gives the index, the length
  and, for checks the compiler emits, the source file and line:
  `PANIC: index out of bounds: index=5, length=2 at src/main.seen:7`. The exit
  status is non-zero. This covers `values[i]` reads and writes for every
  element type, `for` iteration over an array that the body shrinks,
  `Array.get`/`set`/`swap`, `String.byteAt`/`charAt`/`charCodeAt`, and the
  runtime-backed `Vec`, `SmallVec`, `ByteArray` and primitive buffers. A negative
  index is out of range. `String.substring` and `ByteArray.slice` stop the
  program when the range starts below 0, ends past the end, or starts after it
  ends, instead of clamping. Code that relied on an out-of-range `get` or `byteAt`
  returning 0, or on `values[values.length()] = x` appending, must test the
  length or call `push`.
  There is no flag to turn the checks off; `--bounds-check` is still accepted
  and changes nothing about them. A `for i in 0..values.length()` loop over a
  numeric array pays nothing for `values[i]`. A `while` loop that calls nothing
  but math intrinsics cannot resize its arrays, so it loads each numeric array's
  length and data pointer once and checks every access against that length. Any other measured hot loop can
  index the raw element pointer inside `unsafe`, which has no length and is not
  checked: `unsafe { let data: *Int = values.data(); data[i] }` (FEL-3115).
- Queue version-branch CI behind its active run so publishing acceptance fixes
  preserves the verification already underway. Explicit `[replace-ci]` repair
  commits can replace a run with a proven obsolete configuration.
- Share bounded text construction and explicit launch-argument packing between
  CUDA and AMDGPU. Describe both launch ABIs in the published GPU JSON schemas.
- Share bounded packed-number conversion plans across PTX, SPIR-V and AMDGPU while
  independently checking emitted instructions against common numeric goldens.
- Bind the combined executor, completion I/O, SIMD and GPU foundations to
  runtime-v15 and standard-library 0.17.0 with complete module checksums.
  Deterministic contexts require the immutable borrowed argument/environment
  views; retain the allocation-observer callback ABI introduced in runtime-v14.
- Replace the untyped C work-stealing pool with Seen scheduling and ownership.
  Serialize allocator budget transactions, use thread-local runtime errors,
  and keep native adapters limited to platform operations.
- Keep unsupported platforms and fallback explicit. Hardware/platform
  certification and designated-machine performance enforcement remain pending
  until their separate verification is completed.

### Fixed

- Cross-package generic class specializations with `@repr(C)` value-struct
  fields (`DependencyOuter<CallerRecord>`) now resolve qualified `@repr(C)`
  field types via their base type name during struct layout registration and
  field access, preventing layout mismatches with emitted LLVM struct types.
- Shadowed bare class names across modules (`caller_types::Text` vs.
  `support::Text`) resolve to their exact canonical layout row in code
  generation, and unknown field lookups fail closed with
  `E_CODEGEN_UNKNOWN_FIELD` rather than emitting an arbitrary slot offset.
- Source coverage builds (`--coverage`) skip heuristic `alwaysinline` /
  `inlinehint` attributes so LLVM optimization stays within bounded memory
  without exponential IR growth.
- Runtime command, JSON, deterministic, and TEE string producers now return
  reference-count-headed strings compatible with automatic string release;
  temporary collection `Result.expect()` values release cleanly; and `ref`
  `data struct` parameters preserve pointer inout ABI across call boundaries.
- Builtin method contracts are validated by the checker (rejecting unknown
  methods and wrong arities, including on scalar aliases) and missing builtin
  methods (`Array.reverse()`, `Vec.tryWithCapacity`, `StringHashMap` fallible
  `tryInsert`/`tryReserve`, and module-qualified native collections) lower
  directly to their native runtime calls.
- Declaring-module resolution now governs call-result, field, and signature
  parameter classes across packages; `@unsafe` class fields are rejected from
  safe code; owned globals drop their previous value on overwrite; enum
  `toString` results are tracked as fresh owned strings; bootstrap type tables
  apply only to compiler/stdlib types; and `TypeNode` uses the memberwise
  value drop protocol.
- GPU frontend owner strings are sealed as views and selected GPU kernels
  lower in place without cloning; `import-c` wraps generated bitfield helper
  bodies in `unsafe`; `extern` calls returning function values preserve plain
  function bindings in the borrow checker; and determinism graph analysis
  models `T?` and mutating `Array` methods.
- Standard library string code no longer runs a UTF-8 byte index
  (`length()`, `indexOf()`) through `charAt()`, which counts code points. On
  non-ASCII text this gave wrong results and, where `charAt()` is checked,
  an index-out-of-bounds panic. `StringEscape` (`escapeJson`, `needsEscaping`,
  `urlEncode`, `escapeHtml`, `unescapeJson`), `BufferedReader.readChar`/
  `readLine`, routing `isStaticPath`/`isValidPattern`/`splitPath`, and the
  JSON hex, timestamp and safetensors-name scans read bytes. `urlEncode`
  percent-encodes each UTF-8 byte (RFC 3986); `readChar()` returns a whole
  character's code point. `String.reverse()` reverses code points instead of
  bytes, so it no longer produces invalid UTF-8. `padStart`/`padEnd` widths
  count characters. `docs/api-reference/string.md` lists which methods count
  bytes and which count code points.
- Elvis binds tighter than comparison and the named checks follow it, as in
  Kotlin: `f() ?: 0 > 0` is `(f() ?: 0) > 0`; `a ?: b ?: c` chains. Elvis arms
  of different types are `E_ELVIS_TYPE`; `Bool?`/`Float?` elvis produced
  invalid IR.
- `==`/`!=` between types that can never be equal is E012. Comparisons with a
  nullable operand follow Kotlin (both null, or equal payloads); they had
  compared box handles or folded to a constant. `in` scans arrays of any
  element type and ranges; `when` arms on nullable, Char, Float and negative
  values match.
- Type aliases of classes, generics, nullables and renamed imports resolve
  consistently in code generation and the checkers: a borrowed result through
  an alias receiver was freed twice ("pool release size class mismatch").
- Fresh temporaries are dropped after a field is read off them (`mk(k).n`), a
  field moved out of them, used as a receiver, or iterated in `for`; the value
  a moved field replaces is dropped. Moving a field out of a temporary whose
  class has `drop()` is rejected like moving it from a local.
- Fresh `T?` values are released after comparisons, `in`, `when` subjects,
  `!!`/`unwrap`/`expect` and nullable elvis; an owning `x ?: fallback` no
  longer frees the value it returns.
- `defer` bodies are stored as copies, so statement lowering borrows its
  statement (a use-after-free in tools built from compiler modules).
- Class results of dyn calls and dyn results returning arrays are owned and
  lowered correctly.
- Arithmetic on a smart-cast `Int?` read the box address.

- A value whose type is a transparent alias of a builtin (`type Label =
  String`) is now treated as that builtin everywhere: `==`/`!=` against the
  base type type-checks and compares contents (it compared as always-unequal),
  method calls (`label.length()`) dispatch to the base type, alias-typed
  arguments, results and locals are owned and dropped like the base type, and
  an imported function's `r: Label` resolves in its declaring module.
  `distinct` types stay distinct.
- Assigning to a `String` module global now takes ownership of the value and
  releases the old one: the global kept a value the statement's cleanup freed,
  so later reads saw freed memory (`g = f()`, global initializers).
- Passing `if c { a } else { b }` over `String` locals to a borrowing
  parameter released one count of the selected local per call.
- A `String` local handed to an `own` parameter at its last use leaked when an
  earlier `let` had read it into a fresh value (`let n = name.length()`).
- Passing a concrete value as `borrow dyn Trait` no longer leaks its 16-byte
  trait box, and a `borrow dyn` result no longer dangles when its box is
  freed at statement end; a static method returning `borrow dyn` no longer
  drops the caller's object. Boxes for `Array<dyn T>.push` use the trait's
  declared (quoted) vtable name, so they link.
- The event loop accepted deregistration status 6, which the readiness
  runtime never returns (an unwatched descriptor, ENOENT, is already 0); the
  dead condition is gone and every nonzero status keeps the registration
  for retry.
- Executor job witnesses are plain data (`ExecutorJobWitness`) that own
  nothing; `executorCaptureWitness` borrowed a trait box nobody could free.
  `ExecutorOwnedJob.bind` and `OwnedAsyncIoJob.bind` no longer free the
  borrowed witness box their caller also frees (a double free that could
  surface as `Option_unwrap: called on null`).
- Calling a method an unimported `HashMap` or `BTreeMap` does not have
  (`map.put(k, v)`) is rejected at check time and points to `insert`; it had
  failed at link time as an undefined `HashMap_put`.
- The borrow checker no longer rejects returning a parameter of a `String`
  alias type as an owned result (`E_BORROW_ESCAPES`).
- AddressSanitizer builds register pool slabs as LeakSanitizer root regions,
  so objects reachable only from pool memory are no longer reported as leaks.

- A `when` arm or an if-expression side effect written as an assignment
  (`when v { 2 -> x = 5 else -> x = 0 }`, `x += 1`, `obj.f = v`, `a[i] = v`)
  stored nothing: it was lowered as a value. It is now lowered as an
  assignment statement, with the old value released.

- Pointing a `var` borrow binding (`var active = items` for a borrowed
  `items`) at an owner's field (`active = frame.items`) moved the field out:
  the owner then read an empty field and the array was never freed. The
  borrow is now re-pointed and the field stays with its owner.

- A `var` borrow pointed at a place owned by an inner block (`e = local[0]`,
  `b = other.item`, `text = sb.view()`, an `if let` binding's field, a
  `getOrDefault` default) and used after that block, a `break` or the next
  loop iteration dropped the owner is rejected with E_BORROW_ESCAPES (Rust's
  E0597). It had been accepted and read freed memory. Pointing the borrow
  elsewhere before its next use is still accepted.
- An extension whose body never names `this` (`fun Array<Int>.doubled(v: Int)
  r: Int { return v * 2 }`, or one that reaches the receiver's fields
  implicitly) is an instance extension: `values.doubled(5)` passes the
  receiver as the receiver. It had no receiver parameter, so the call passed
  the receiver in the slot of `5` and returned an address, and a generic one
  (`fun <T> Array<T>.selected(value: T?)`) was rejected with E_TYPE_BOUND.
  Passing a non-null value to a `T?` parameter now binds `T`
  (`values.selected(values[0])`). Only a constructor-style `fun Type.new()`
  that never names `this` stays a static function.
- `if let child = owner.get(k) { child.set(...) }` is rejected with
  E_BORROW_IMMUTABLE: a nullable lookup lends its payload shared, and the
  `if let` binding of it had been inferred exclusive when the body wrote
  through it. Use the exclusive accessor (`getMut`) instead.
- A call whose argument applies the parameter's generic type to other type
  arguments (`Result<Bool, Refused<X, E>>` where `Result<Bool, E>` is
  expected) is rejected with E_TYPE_ARGUMENT_MISMATCH; it had been accepted.
- `cell.get().unwrap()` on the `Result` of a generic class's method frees the
  temporary; it leaked one Result per call.
- A `ref` result passed straight to a `ref` parameter
  (`named(field(root, k), n)`) compiles; it stopped the compiler with
  E_VALUE_REFERENCE_TRACKING. `if let x = value.getMut(k)` on a non-nullable
  value binds the value itself; it had produced invalid IR or a wrong
  receiver type.
- A scalar local passed to a `ref`-returning call is not a root of the
  returned borrow, so returning that call's result no longer reports
  E_BORROW_RETURN_ROOT.
- `E_ARGUMENT_TYPE` also judges constructor arguments (against the fields
  they initialize, positional or named), named arguments (against the
  parameter they name), arguments to a local function value (against its
  type), and function parameters: a lambda must take the function type's
  parameters (it stopped code generation with E_FUNCTION_VALUE_ABI) and a
  number, Bool, String or object is not a function (`apply(3, 7)` compiled
  and called address 7).
- A closure lowered after another reused that closure's cached arithmetic:
  `apply(3, |v| v + 1)` then `apply(4, |w| w + 1)` returned an undefined
  register and failed IR verification. Each closure body starts and leaves
  with an empty expression cache.
- A defer inside a closure runs once, when the closure returns. It had stayed
  registered for the enclosing function's exits, so it ran again there (and
  failed to link when it named a captured local out of scope), and the
  enclosing function's defers ran at the closure's own returns.
- An argument must be of its parameter's type: a call whose argument is a
  String, Bool, number or class where the closed parameter type is another of
  these, or a class that is not the parameter's class or a subclass of it, is
  `E_ARGUMENT_TYPE`, naming the parameter and both types (functions, methods,
  extensions and imported callees). `h("str")` for an `Int` parameter had
  compiled and run with the string's address. Integer literals for sized
  integers, scalar widths, `T` for `T?`, `null` for a nullable parameter,
  traits, links and generic parameters stay accepted. The standard library's
  route validator passed a `Char` to a `String` parameter (fixed), and a
  compiler unit test still passed `Array<String>` caches to functions that now
  take interned `Array<Int>` keys (fixed).
- A call must pass the arguments its callee declares: `seen check` and
  `compile` report `E_CALL_ARITY` when a parameter without a default is left
  out, an extra argument is passed, or a named argument names no parameter.
  Code generation had zero-filled missing arguments and dropped extra ones,
  so `five(1, 2)` for a five-parameter function ran and printed 3. The rule
  covers free, imported, extern and runtime-provided functions, static and
  instance methods, extensions, trait and bound generic methods, and function
  values; a trailing lambda counts as the last argument. Stale
  compiler unit tests that still called `dropBindRegistry` with the old seven
  arguments and `dropAppendObjectGlue` without its `firstField` now bind the
  codegen registry tables and pass every argument.
- `extends Base<T>` keeps its type arguments. The parser stopped after the
  parent's name, so the class body that followed was silently dropped, and
  inherited methods could not see the subclass's type argument.
- A class extending a generic parent (`class Named extends Wrapper<String>`)
  gets that parent's fields, defaults and descriptor at the closed type, and
  an inherited method returns the closed type (`n.unwrap()` is a `String`).
- A `ref` parameter of a Copy type or class handle is passed through its slot
  on every Seen call path: direct and generic calls, function values, closures
  and methods. Writes through the parameter had been lost on some paths.
- A generic data struct whose default reads an earlier field
  (`data struct D<T>(first: T, second: T = first)` at `String`) gives the
  default its own count of that field; the constructor aborted with
  E_VALUE_REFERENCE_TRACKING.
- A `(` at the start of a line begins a new statement, as in Kotlin:
  `let c = 5` followed by `(c + 1).toString()` had parsed as `5(c + 1)`.
- A method call on a struct literal, `if`/`when` expression, array literal,
  interpolated string, `?`, `.await` or `?:` result keeps its receiver
  (`Resource{..}.drop()`, `(if c { a } else { b }).drop()`); the receiver had
  been dropped from the call.
- An `if` expression branch may `return` (`f(if fail { return 7 } else { 42 })`),
  as a `when` arm may; `return` had been read as a variable.
- A destructor may return the standard `Unit` (`fun drop() r: Unit`).
- An owned call result used only as a method receiver (`make().count()`,
  `fresh().insert(k, v)`) is destroyed at the end of the statement; it leaked.
- A class passed where a `dyn Trait` parameter is expected no longer leaks its
  16-byte dispatch box on every call.
- Assigning through a `ref` parameter (`fun put(ref slot: T, value: T) { slot = value }`)
  infers that `value` is owned, as storing it anywhere else does.
- A data struct with its own `drop` is not treated as a freely copied Value
  during inference: freeing or storing such a parameter makes it owned.
- Moving an implicit receiver field (`Pair{first: second, second: first}` in a
  method) follows rule O7 exactly as the explicit `this.second` does.
- A later argument evaluated against a two-phase `ref` reservation may be an
  `if` expression (or leave the function with `return`) when every part of
  it only reads: `replace(text, if ok { return "a" + text } else { "b" })`.
- A generic function item used as a callback (`let f: (ref Int8, Int8) -> Void
  = genericWrite`) passes Copy arguments through its erased symbol.
- A callback type that names the enclosing class's type parameter
  (`(own State<T>) -> Void` inside `Factory<T>`) resolves at its call.
- Returning a `let` alias of a parameter's field infers a shared result, never
  `ref`, even when the function also writes through that parameter.
- Async suspension capture inference no longer leaks one function's call-result
  roots into the functions checked after it.
- Generic function items without a written result (`fun write<T>(ref v: T, x: T) {}`)
  coerce to function types ending in `-> Void`.
- Native map snapshots accept immutable class elements, as code generation
  already retained them.
- A field of a generic instance stored as an erased word (`Pair<Int, Float>`)
  is read back as its Float type.
- Overwriting a field whose old value was partly moved out destroys only the
  remaining fields once; the whole old value had been destroyed a second time.
- A local class that shares a standard library class's name (`AllocError`)
  is never used as that class's layout.
- A module's own class owns its short layout row even when another module
  declares a class with the same name (a `HashEntry` beside the standard
  library's).
- A renamed import whose class name a local class shares can be used for its
  static members (`ImportedRemote.SCALE`).
- Function types work as generic arguments: `id<(Int) -> Int>(f)` and
  `Some<(A, B) -> R>(f)` resolve (the `>` of `->` no longer closes the type
  argument list), and an `Option` of a function value stores, unwraps,
  extracts, overwrites and drops it as the plain function word it is.
- Calling the result of another call, index or closure (`make()(1)`) is
  rejected with E_CALL_RESULT_CALLEE; it had silently compiled as `make(1)`.
- `unsafe fun` methods in classes, traits and `impl` blocks require an unsafe
  context at every call, including through a generic bound or `dyn Trait`.
  The `unsafe` keyword had been dropped from such methods.
- `Option.Store` releases the value it replaces, and `Option.WithValue` keeps
  its own count of a String payload (the box pointed at a freed string).
- `StringHashMap<V>` with any value type uses the native String-keyed map:
  `get` returns the stored value, and the map is freed with its values.
- `Vec<T>.withCapacity(n)` lowers natively instead of failing to link.
- A generic queue or ring storing an inline data struct owns and drops each
  value exactly once (the owned-queue contract leaked or freed it twice).
- Moving a field out through a nested path (`holder.child.first`) no longer
  runs the destructor again on the emptied slot.
- A generic data struct whose fields do not use its type parameters
  (`GenericEmpty<Int>`) runs its destructor on `free()`; an `Array` of an
  alias of an empty data struct uses the target's layout.
- `isSome`, `isNone` and `unwrapOr` treat a cleared (zero) `T?` slot as null,
  and a `null` literal stored into a `T?` slot is the zero handle rather
  than an allocated None box.
- A field read through a `T?` field (`this.outcome.progress`) reads the
  payload object, and a narrowed data-struct local is the struct value, in
  every module.
- A generic method that forwards to a body needing a concrete inherited
  layout is rejected with E_GENERIC_METHOD_SPECIALIZATION instead of
  crashing code generation, and unused generic templates that build an
  inherited class are no longer emitted.
- A multithread executor is handed out only after its workers are idle, so
  live-resource counts are stable (they changed intermittently under load).
- The memory-safety release gate reports a failure when it cannot read the
  tracked source inventory or complete a source scan.
- A method that owns its receiver can move a nullable field's payload out
  with `this.slot.unwrap()`; it lowers to taking the field, so the payload is
  moved once instead of read through a dangling slot.
- The validation pass no longer types a generic call's result as its type
  parameter's name, which caused a false E012.
- Under all safety rules the built-in `String.unwrap()` has type String.
- `unwrap()`, `expect()` and the other Option and Result payload queries
  borrow again. A method that returned a nullable field's payload had been
  inferred to take ownership of its receiver, so a plain `c.unwrap()` left
  `c` empty and the next call on it panicked.
- `unwrap()`, `unwrapErr()` and `expect()` on a temporary, or on a named
  owned local at its last use, consume the value instead of borrowing it, so
  the payload is not dropped under the caller. A later read is reported with
  a suggestion to call `intoOk()`/`intoErr()`.
- `Ok<Option<T>, E>(Some<T>(x))` type-checks: the ownership checker loads the
  core Option and Result declarations instead of a built-in special case.
- The reference check accepts the raw-owner pair inside generic code that is
  specialized from another module; it takes the operation's conventions from
  its declaration instead of stopping on a missing instance.
- More of the standard library now runs under the full ownership rules:
  `collections.map`, `collections.string_hash_map`, `sync.mutex`,
  `async.streams`, `async.sockets`, the Windows IOCP, macOS and io_uring file
  backends, and `framework.component`, `framework.routing` and
  `framework.store`. `Map` and `StringHashMap` declare their natively lowered
  methods' ownership in the same contract as `HashMap` and `BTreeMap`.
- `async.dns` and `formats.safetensors` run under the full ownership rules.
  A DNS query's `release()` and a safetensors file's `close()` end the
  value's life; `close()` reports its error as a Result, and an unclosed
  mapped file closes itself when dropped. `tensor()` returns a borrowed view,
  and `cloneTensorBytes` copies it.
- `TaskGroup.spawn`, `MultithreadExecutor.spawn` and `TypedWorkerPool.submit`
  take the task once; the executor derives the job view from the task it now
  owns, so a call can no longer move and borrow the same value.
- `Mutex` guard `get()` copies the value out and therefore requires `T: Copy`.
- `async.multithread` now runs under the full ownership rules: submitted jobs
  cross to worker threads through the raw-owner pair and come back at join.
- Calling `free()` directly on a value returned by a call (`make().free()`,
  `opt.intoSome().free()`, `arr.pop().free()`) releases everything the value
  owns, the same as freeing a named local.
- `take()`, `replace()` and `swap()` inside a null check operate on the
  nullable field or local itself, not on the narrowed payload.
- After a null check, reading a member through the narrowed local reads the
  payload in every module, not the Option box.
- A generic class can declare `drop()`. Each concrete instance gets its own
  drop function, and every cleanup site (fields, values inside Option or
  Result, arrays, regions) calls that instance's drop and frees its own
  layout.
- `GpuVulkanPipeline.prepare` reads device features from its stream core; it
  referred to a local that no longer existed, which older compilers silently
  compiled as an integer.
- A local bound from an owned call result (`intoOk()`, `intoErr()`,
  `intoSome()` or any function returning an owner) is marked moved when it
  is passed to a consuming call, so it is no longer dropped a second time at
  scope end. This removes a double free that aborted programs such as the
  Vulkan provider during capability decoding.
- A program function or class method with the same name as a standard
  library function gets its own symbol instead of colliding at link time
  (for example a user `round`).
- Coroutine promises are initialised after `coro.begin`, with their immediate
  alignment.
- Standard library framework modules import `Option` explicitly; a missing
  import no longer links through weak runtime fallbacks.
- Native fallible operations (`tryInsert`, `tryPush`, `tryReserve`, …) and
  `removeEntryAt` hand back owned results, fixing per-insert leaks.
- The runtime's allocation-failure message is a static string, so releasing it
  no longer decrements a refcount in read-only memory.
- Freeing a class with subclasses goes through its descriptor's drop.
- Concrete closed `Result<A, B>` uses get their own class, so their methods
  link.
- `toString` on a class named by its canonical identity calls its own method.
- `seen translate` keeps names the source declares (a local named like a
  builtin alias is not translated) and validates the language code before
  pack completeness.
- `unwrap`, `expect` and `unwrapOr` on a nullable field with an owned
  payload move the payload out of an owned receiver, consistently in
  inference, the ownership check and the reference check; a `Copy` payload is
  copied. `Some<T>(x)` is typed in local inference.
- A generic extern function is declared when a concrete copy of its
  template needs it, so the concrete async queue links.
- Region values whose class declares `drop()` are destroyed in reverse
  creation order again (newest first); they join the region's cleanup queue
  when constructed.
- A call that never returns (`abort`, `panic`, `exit`, or a function typed
  `r: Never`) ends its branch, so `if x == null { abort(..) }` narrows `x`
  afterwards, in the checker and in generated code.
- `GpuError` no longer frees its fields twice: its release is a plain drop.
  `GpuVulkanMemoryInfo.release` frees its memory types in declaration order
  again, with the array intact while each one drops.
- `Option` of a nullable payload (for example `Some<Bool?>`) no longer
  rejects its own `unwrap`, `expect` and `unwrapOr` as a move out of
  `this.value`; a returned nullable-header field is inferred as a borrowed
  view, and forwarding calls take the callee's result convention.
- Joining an executor task now returns the join handle's binding. Before,
  a later task whose handle reused a freed handle's address failed with
  `async.invalid op=executor.join.bind`, and each join kept a strong count.
- The DNS question and response release methods consume their receiver and
  release their fields directly.
- A generic instantiation such as `Option<X>` now proves `Send`/`Share` using
  the using module's names for its type arguments, so a type defined in that
  module no longer fails as unknown in `core.option`'s scope.
- The standard library's gamepad, XInput and Lua bindings now call their
  unchecked foreign functions inside `unsafe` blocks, and the integer sort
  routines and SIMD progress helpers pass the reference check.
- Calling a method on a global no longer conflicts with that global just
  because the method calls a generic container operation (for example
  `BTreeMap.insert`). A generic body's class type parameters drop nothing, and
  a call never counts the destructor of a value it only borrows.
- Boxing a class as a `dyn` trait works when the local's type is spelled
  with its canonical identity (`module::Name`); the box, trait table and
  vtable now name the class by its physical row.
- Returning a `Copy` element of a receiver (`return this.values[i]`) no longer
  reports `E_BORROW_RETURN_ROOT`.
- Consuming a nullable view now reports the escape (`E_BORROW_ESCAPES`) with
  notes naming where the view was built and where the payload moved.
- `let x = result?` on a declared `Result` local now types as the payload.
- Region values reached through a projection can be read through a borrow;
  handing one to an `own` parameter is still `E_REGION_ESCAPE`.

- Send and Share bounds on generic function type parameters are now enforced
  at every call; previously only `Copy` bounds were checked.
- Generic bodies that call free functions by their canonical name now link
  instead of emitting an undefined `module::name` symbol.
- A free function of the same name but a different arity no longer shadows a
  prelude operation such as `replace` in code generation.

- `return Some(x)` in a function declared to return `X?` no longer reports a
  spurious type-bound error.
- `unsafe fun` bodies, and bodies that are a single `unsafe { }` block, are
  treated as unsafe by the ownership checker.
- `seen run` works again. The JIT could not load the runtime's thread-local
  variables; the runtime is now loaded as a shared library, and thread-local
  globals keep one value per thread under `seen run`.
- A class returned as `dyn Trait` is boxed, so calling a method on the
  result no longer crashes.
- `Option`/`Result` methods on user classes call the real method instead of
  a weak runtime fallback, so `Result_isErr` and `Result_unwrap` no longer
  fail to link.
- A raw `T?` narrows after a null test, and storing a narrowed payload into
  a container no longer leaks its box.
- Dropping a very long linked chain no longer overflows the stack.
- Runtime strings from float formatting, `StringBuilder` flattening and the
  Windows executable path carry the string header, so freeing them is safe.
- Compiles are about twice as fast again on large programs. The compiler
  rebuilt its class layout tables at the start of every function; it now
  rebuilds them only when a class or layout changes (IR generation for a
  173-module GPU program went from 103 s to 36.5 s, with byte-identical
  output).
- A generic class that extends another (`class Leaf<T> extends Root`) no
  longer crashes the compiler with `E_CLASS_LAYOUT`.
- `fun drop() { ... }` without a written result type is accepted as a
  destructor.
- Built-in element getters (`get`, `first`, `last`, `peek`, `at`) are
  inferred to return a borrow of their collection, so a generic
  `fun read<T>(values: Array<T>, i: Int) r: T { return values.get(i) }`
  needs no annotation; storing that result into an owned place is still an
  error.
- Methods of generic classes infer their parameter conventions per concrete
  type, like generic functions.
- A call between generic instances that has no matching instance is now a
  hard error instead of silently using the generic template.
- `let b = a as Base` moves `a`, so using `a` afterwards is reported instead
  of freeing the object twice.
- A method that consumes one of its receiver's fields and then returns
  `this` is inferred to own its receiver, so no annotation is needed.
- A user class named `Option` with its own `drop()` is dropped through that
  method, so the reference check sees what the destructor does.
- `StringBuilder.new()` and `Map.new()`/`withCapacity` always own their
  result, so the value is dropped at scope exit. Before, whether it leaked
  depended on which unrelated modules happened to be loaded.
- Moving the payload out of a narrowed owned `T?` no longer frees the
  payload twice (consuming method call) or leaks the box (passing it to an
  owning parameter).
- A call from one generic instance to another now reaches the concrete
  instance instead of the template, so ownership agrees on both sides.
- `File` error messages are owned strings, so freeing them no longer reads
  past the allocation.
- `None<T>()`, `take` and `replace` type-check for trait-object and pointer
  payloads (`(dyn Job)?`), and a two-argument `replace` no longer resolves to
  `String.replace`.
- `let u = Upd(1, 2)` for a positional data struct no longer produces an
  invalid module.
- A failed `?` leaked the empty Result it propagated (96 bytes per failure)
  when automatic drop was off.
- Strings returned by the runtime (`env.getOrDefault`, `getcwd`, `realpath`,
  `readlink`, stdin lines, directory entries, `strerror`) lacked the count
  word owned strings need, so freeing them read out of bounds.
- A function returning `T?` that returned a borrowed element allocated a
  wrapper on every call that callers never freed.
- A computed `String` passed to a positional constructor (`Rect(w, h)` with a
  default like `"r{w}x{h}"`) was freed while the object still held it.
  Positional construction of a data struct copied only its first 8 bytes and
  typed `Color(1, 2)` as `Int`.
- `unwrap()` on a `Link<T>?` or `Option<Link<T>>` was looked up on `T`
  (undefined symbol or a type-argument error).
- A scalar type alias took its signedness from its own name instead of its
  target (`Counter16` of `UInt16` was sign-extended), and a nullable alias
  default was rejected as non-constant.
- A narrowed `T?` returned from a function freed its payload along with the
  wrapper.
- Weak runtime fallbacks (`Result_isOkay`, `Ok`, `Err`, `Some`, `None`,
  `Option_unwrap*`) hid wrong dispatch; they are deleted, so a wrong call now
  fails to link.
- Static calls through a renamed import whose class shares a name with a
  local class called the local class; they now resolve by declaration, and a
  real ambiguity is `E_SYMBOL_AMBIGUOUS`.

- A method written with `=> expr` returned 0 instead of the expression's
  value, and a function written with `= expr` silently compiled to an empty
  body; both now return the expression.
- A field initializer in a class body (`var hits: Int = 100`) was silently
  ignored; it is now the field's default.
- Declaration scanning of a top-level `fun f() => expr` no longer skips every
  declaration that follows it in the file.
- A struct literal that leaves out fields no longer exposes stale memory in
  them; the omitted fields start zeroed.
- `defer` and `errdefer` bodies never ran. They now run on every exit of
  their scope (end of block, `return`, `break`, `continue`, `?`), newest
  first, with `errdefer` only on error exits (a returned `Err` or a
  propagating `?`); a returned value is computed before the defers run.
- `r?` on a `Result` never propagated the error (it tested the object
  pointer, which is never 0) and yielded the pointer instead of the value; an
  `Err` now returns from the function and an `Ok` yields its value.
- Compound assignment to a field or element (`p.y += 1`, `a[i] -= 2`,
  `flags |= 4` on a field) silently did nothing; it now updates the target,
  evaluating calls and indices in the target once. Where the assignment is
  not a statement (a lambda body), a call or computed index in the target is
  `E_COMPOUND_TARGET` instead of running twice.
- Struct literals of types named in scripts without letter case (Arabic,
  Chinese, Japanese, ...), such as `نقطة{x: 2, y: 3}`, are recognised.

- Serial `--no-fork` builds of large graphs no longer keep every module's AST
  in the compiler (FEL-3110). The runtime does not collect ASTs, so Pass 1b and
  Pass 2 IR generation now run each module in one isolated worker at a time;
  `--no-fork` still never runs workers concurrently. A failed fork falls back
  to in-process work. On HeartOn's 603 modules, peak memory drops from about
  12 GB to about 5 GB. The object manifest is built in one buffer, an
  allocation failure now prints a real backtrace, and build-trace events record
  `mem_used` and `mem_peak`.
- Generic discovery no longer parses every module in the compiler process
  (FEL-3112). On large graphs a forked pre-scan reports which modules use
  generic lowering and only those are reparsed. On HeartOn's 603 modules the
  compiler reparses 5, and peak memory for a serial build drops from about
  5.0 GB to about 4.2 GB. Build-trace events now report generic discovery and
  instantiation separately.
- Native ThinLTO links pass LLD the host feature set clang detects, so VMs that
  mask AVX-512 no longer receive zmm code and crash with SIGILL (FEL-748).
- Add a regression test for Float array literals, which 0.22.12 lowered as
  `Array_push(ptr, ptr 2.0)` (FEL-3111).

- Windows programs that use `Result` or `Option` link again. The runtime's
  fallback `Ok`, `Err`, `Some`, `None` and `Result_*` helpers were strong symbols
  on every Windows toolchain and collided with the standard library's
  definitions. They are now weak on MinGW and clang, and strong only for MSVC.
- Windows programs no longer crash at their first string operation. Functions
  that take or return a struct, such as `String`, now use the Win64 C calling
  convention: large structs by reference, returns through a hidden result
  pointer, and 1, 2, 4 or 8 byte structs as integers. Before this, Seen code
  and the C runtime disagreed about where arguments were.
- `seen_async_process_pipe` now creates a real pipe on Windows instead of
  reporting the platform as unsupported, and the runtime's per-thread counters
  are thread-local under MinGW and clang, which ignored `__declspec(thread)`.
- Use the filesystem root for Ubuntu ARM64 cross-linking rather than treating
  the GNU target installation prefix as a sysroot. Check real C and C++ runtime
  links before the full compiler input build, preserving SDK linker-script
  bytes, exact-source transport and the existing memory and job deadlines.
- Avoid repeated path-object construction in ERR-001C contract validation when
  a path cannot contain a parent component. Preserve full platform checks for
  dotted inputs and every fresh contract validation; keep the pinned warmups,
  sample count, baseline and five-percent benchmark ceiling unchanged. Replace
  source-text/count-only assertions with path-boundary behavior checks while
  retaining the compiled native migration cases in complete acceptance.
- Keep the positive hosted-workflow fixture aligned with explicit finite TSan
  provisioning and the Ubuntu ARM filesystem root. Check out exact source
  before the final job rejects failed dependencies so bounded failure
  diagnostics remain available.
- Admit sealed SDK resource selection inside the established rootless artifact
  namespace by validating unmapped root ownership and actual write protection,
  rather than requiring host UID zero to remain numerically visible.
- Carry the 0.22.11 indexed-loop `continue` fix into milestone bounds-proof
  lowering without losing nested loop targets. Keep range, array, and string
  progress and parameterized cross-zero world-grid coverage in fast and
  ThinLTO release profiles (FEL-3069, FEL-3070).
- Bind official Metal tool invocation names separately from pinned resolved
  executables, supporting Xcode's `metallib` to `air-lld` alias while preserving
  `argv[0]` and rejecting alias/target replacement. Require explicit version-2
  policies rather than weakening identity checks or retaining a compatibility
  path.
- Apply Darwin DATA limits using XNU's existing-map accounting, matching the
  unchanged finite AS mapping-growth ceiling instead of rejecting a launcher
  whose existing mappings exceed the allocation budget. Keep live-derived RSS
  admission, inherited limits and native process cleanup unchanged.
- Preserve bounded active-child diagnostics when accelerator runtime Gate C is
  interrupted before its aggregate report: atomically publish incomplete and
  actual statuses, prioritize the active child's identity/log/status, and retain
  allowlisted metadata without copying IR or relaxing any resource limit.
  Distinguish truncated, changing, incomplete and unavailable evidence from
  a stable snapshot or successful gate.
- Carry FEL-3067 signed-range termination coverage from the published 0.22.10
  hotfix into this milestone: negative literal and folded bounds, signed
  extremes, nested/empty ranges and collection iteration run in both fast and
  ThinLTO release profiles. Keep signed induction free of unsigned-no-wrap
  assumptions and document the exclusive upper bound.
- Invalidate prebuilt objects using the previous generic record method ABI;
  advance the live layout identity and verify object and manifest SHA-256
  digests consistently in the compiler and package client.
- Keep sanitizer-runner setup diagnostics on stderr so supervised JSON
  checkpoint streams remain unchanged, with exact stdout regression checks.
- Preserve generic `@repr(C)` span descriptor fields in local value storage and
  match aggregate argument types between class methods and their callers.

- Preserve explicitly hash-bound SDK fault libraries in sanitizer fixtures
  while continuing to reject inherited preloads and unsafe fixture paths.
- Keep scalar dot controls from auto-vectorizing and retain the candidate's
  selected variant before the alternating scalar call overwrites progress.
  Preserve thirty raw timing pairs and assert cold ARM lifecycle cleanup.
- Store fields of local native ABI values in their original aggregate storage,
  preserving pointers and layout when Seen constructs native SDK requests.
- Preserve conditional guards around array/member reads and nested effects.
  Branchless assignment optimization now requires safe scalar operands, so
  untaken branches cannot read absent elements or execute hidden calls.
- Size pooled allocator slabs to available budget and preserve room for error
  construction. Checked pool exhaustion now exits with a bounded allocation
  diagnostic instead of returning a null address to generated field stores.
- Emit dynamic `Void` trait calls without an LLVM result assignment. Exercise
  mixed return types, receiver arguments and repeated destructor cleanup.
- Admit bounded GPU validator tools after cached builds by accounting for clean
  unmapped file cache while preserving the aggregate memory limit.
- Check Seen streams, process and DNS policies against source coverage gates,
  including stricter DNS/process-input branch thresholds, CNAME/IPv6 corpus, real
  loopback UDP, closed-peer progress and retry policy, and unclaimed-child cleanup.
- Check reactor admission, context snapshots, stale registrations, wake leases,
  loopback transfer/EOF and deadline ordering against Seen source coverage gates.
  Assert exact allocation cleanup across the full reactor lifecycle.
- Resolve methods on generic receiver declarations before diagnosing unrelated
  extension calls. Capture borrowed executor dispatch before moving process jobs,
  while continuing to reject use after ownership binding.
- Express MD5 complements as explicit 32-bit XORs so the pinned frozen frontend
  can generate the corrected algorithm without undefined LLVM registers.
- Preserve hyphenated module identities when parsing nested canonical types,
  so safe callbacks declared in files such as async-002e retain their Send proof.
- Release filesystem path/open validation containers and I/O stress argument
  snapshots. Keep readiness callbacks on the explicit typed witness API.
- Check task-diagnostic redaction, bounded causes, partial-copy cleanup and
  snapshot lifetimes against Seen source coverage thresholds.
- Check pool admission, placement snapshot ownership and detailed join cleanup
  against real Seen source coverage thresholds.
- Allow nested executor joins to wait for children already running on another
  worker while preserving the synchronization guard against producer deadlocks.
  Enforce Seen source coverage thresholds for executor and synchronization APIs,
  including cancellation, invalid-context and ownership cleanup paths.
- Exercise the typed SPIR-V emitter in instrumentation probes and remove the
  obsolete GLSL exception from test orchestration. Build the instrumented host
  with bounded serial forks so module heaps are reclaimed.
- Emit Seen source coverage counters and LLVM mappings, with atomic updates
  for concurrent code and checked mapping budgets. Reject C-only coverage
  evidence, and correct the Seen MD5 implementation used by profile identities.
- Run the instrumented compiler and GPU-emitter source-coverage acceptance in
  verify-tier checks, preserving the guarded build's selected package client
  instead of requiring an already installed checkout sidecar.
- Bound coverage reporting and profile merging to one worker in the test CLI
  and execution acceptance so post-processing respects the aggregate task cap.
- Re-enter self-wrapping shell regressions with their own verified scope and
  the test CLI's selected compiler and package client, retaining aggregate
  containment and serializer proofs.
- Migrate the legacy sanitizer CLI test to attested, project-local compilation
  and finite ASan/LSan admission, preserving its address/undefined execution
  checks without suppressed leaks or checkout-wide cleanup.
- Run incremental CLI tests with an isolated project cache, verify actual warm
  source-object hits and uncached execution, and keep the warm cache unchanged
  during `--no-cache` compilation.
- Migrate the Linux x86-64 SIMD CLI tests to attested, contained execution with
  native CPU admission, exact scalar/AVX2/auto comparisons, executable baseline
  checks, structured report validation, and fail-closed backend rejection.
  Exercise deterministic compilation with a pure program and require printing
  to retain its typed nondeterministic-effect rejection.
- Preserve verified serial linker and auxiliary-tool settings when isolating
  deterministic compiler environments, rather than failing at ThinLTO linking
  or losing helper worker limits.
- Preserve multicall driver names in bounded tool wrappers so canonicalized
  linker and C++ aliases retain their actual frontend/linker behavior.
- Instrument Seen LLVM functions for PGO generation and consume their profiles
  in both per-module and merged optimization. Require actual Seen function
  counters in the project-local PGO cycle instead of accepting C-runtime-only
  profiles, and verify profile-use execution in ThinLTO and full-LTO modes.
- Avoid temporary name/profile strings in instrumentation validation and verify
  10,000 success/error lifecycle iterations return live allocations to baseline,
  with bounded recyclable reserve and native sanitizer/coverage checks.
- Match generic class release to allocator provenance: free malloc-backed
  native headers normally and reject mismatched pool size classes instead of
  corrupting freelists or hiding retained headers behind negative live counts.
- Give test CLI catalogs and reports their own bounded output budget and preserve
  reporter error codes instead of masking size-limit failures as invalid reports.
- Retain trait receiver field types and generic function return signatures during
  inference, and validate lifecycle bounds on static factory type applications.
  Keep completion ownership fixtures on current canonical declarations.
- Release atomic ordering-validation result containers on successful and
  rejected integer operations, preserving returned errors and values.
- Run the SPIR-V emitter fuzzer for its required wall-clock duration; retain
  the outer timeout instead of failing early on faster hosts at an iteration cap.
- Budget four hours for serial acceptance inside a five-hour-forty-five-minute
  CI scope and a six-hour job. Preserve memory, swap, task and per-case caps.
  Retain bounded diagnostic log tails separately from large frontend artifacts.
- Run required CI directly on the 0.23.0 release branch using the existing
  concurrency rule to queue version-branch runs. Keep the canonical workflow
  contract and fixture aligned with that trigger.
- Preserve array pointers in Option payloads so nested synchronization
  containers retain their typed values and ownership.
- Restore instantiated pointer and scalar representations after generic method
  returns, preserving the declared word ABI and typed executor cleanup.
- Store nested inline aggregate field assignments in their original receiver,
  preserving adjacent fields and evaluating receiver expressions once.
- Validate GPU intrinsic and helper calls through shared GPU lowering during
  `seen check`, while preserving unresolved-call rejection in CPU code.
- Keep compiler acceptance fixtures on the owning GPU annotation and type
  mapping APIs so required checks link after module refactoring. Release GPU
  frontend fixtures through the shared AST owner and verify exact cleanup.
- Share checked GPU IR fuzz timing and fuel limits so faster compilers still
  complete the required duration without exhausting a short iteration budget.

- Speed up canonical test-path validation while preserving strict path checks
  and the existing discovery performance gate.

- Share read/write array bounds guards and derive their labels from unique SSA
  registers so nested expressions cannot reuse control-flow blocks.
- Provision and verify an ARM64 libc sysroot for CI cross-target object checks.
- Preserve scalar floating-point types in mixed-precision comparisons,
  arithmetic and fused promotion; resolve portable SIMD fixture helpers locally.
- Normalize `Float64` cast aliases for real widening, narrowing and scalar
  conversions, including casts around function calls.
- Lower `Float` array literals through the shared typed scalar storage path and
  preserve fixed-width element types during array-literal inference.
- Restore fixed-width integer payload types when unwrapping generic Options.
- Load borrowed `repr(C)` method receivers before reading aggregate fields.
- Own boxed aggregate Option payloads across nullable returns, unwrap and cleanup.
- Release copied aggregate literal storage in arguments, returns and locals.
- Keep conservative tensor proof scalar classification free of temporary strings.
- Read and write packed views through typed byte indices with shared null and
  bit-offset overflow checks.
- Remove per-lane Option allocation from prevalidated SIMD unpacking while
  retaining checked packed-view reads for untrusted metadata.
- Broadcast scalar vector constructors to every lane in SPIR-V, PTX and AMDGPU.
- Preserve owning Result constructors when repairing frozen bootstrap IR, with
  bit-preserving scalar payloads and owned string boxing.
- Keep generic Result error unwrapping on its erased-word ABI during bootstrap.
- Keep GPU byte access and owned-wrapper cleanup compatible with the frozen
  bootstrap compiler so the version branch can link during CI rebuilds.
- Return backend-specific CUDA artifact integrity errors, preserve SPIR-V
  diagnostics and verify shared ownership/rejection paths. Certify relocated
  PTX/reflection/hash identity with pinned official assembly and malformed-input
  rejection; bound artifact snapshots and reject unsafe file types. Run the
  executable PTX acceptance harnesses with the selected compiler.
- Keep CUDA capability admission compatible with the frozen bootstrap compiler
  by checking mask inclusion without unary bitwise complement.
- Align CI workflow contract fixtures with PTX diagnostics and pinned assembler
  provisioning so the required regression validates the current workflow.
- Release temporary GPU frontend allocations through a bounded Seen owner,
  restore parser scratch registries between calls, and preserve independently
  owned lowered IR. Reject partial ASTs left by parser recovery. Release old
  hash-map storage budgets during growth.
- Own GPU CLI parse snapshots, including inline option values and error paths,
  and verify argument-container cleanup against exact allocation baselines.

- Add `env.releaseArgs()` to consume owned argument snapshots, including copied
  strings and their tracked allocation budget. Document the snapshot lifetime
  and verify repeated cleanup under sanitizers. Share that cleanup across I/O,
  SIMD benchmark and GPU artifact fixtures.
- Preserve Boolean array literal values, evaluation order and allocation
  ownership through the same storage path as Boolean array push.
- Preserve declared trait methods when free functions share their names.
  Share receiver-function naming across declarations, definitions and module
  symbols, and build complete imported/impl-block trait witnesses before boxing.
- Keep fixed-width filled arrays consistent with typed access, and share
  assignment conversions with call lowering while preserving LLVM value order.
- Preserve SHA-256 typed byte/word storage and public signatures across
  bootstrap generations with masked native-word arithmetic. Cover canonical,
  binary and split-block vectors, rotations, digest comparison and cleanup.
- Construct I/O resource checkpoints with the supported JSON builder API and
  check aligned-buffer cleanup through its Boolean contract.
- Use the existing array data intrinsic for GPU byte packing, avoiding a
  duplicate runtime declaration in compiler builds.
- Preserve borrowed file-error success text and own empty GPU manifest slices,
  keeping CPU-only project compilation safe across blank lines and comments.
- Preserve meaningful escaped quotes in already-decoded string literals,
  including strict GPU manifest table checks.
- Consume optional statement separators after compound blocks before expression
  recovery, preserving valid GPU helper and control-flow programs.
- Keep inlined SPIR-V helper returns inside structured selection and loop exits,
  preserving return values and skipping work after early returns.
- Retain the active failing fixture log and emitted LLVM in bounded CI
  diagnostics so nested gate failures remain visible.

## [0.22.13] - 2026-11-10

### Fixed

- Never evaluate the value of a conditional assignment when its condition is
  false (FEL-3107). An `if` whose only statement assigns a local, such as
  `if index < 0 { index = engine.spawn() }`, was lowered to a branchless
  select that evaluated the assigned value unconditionally and then kept the
  old value. Method calls, `%`, and array reads therefore ran even when the
  condition was false, so their side effects happened, a division by zero
  could trap, and an out-of-range read could panic. Selects are now formed
  only when every assigned value is a literal, a local, a negation, or
  `+ - *` of integer or float operands.
- Let the shipped macOS compiler build programs natively (FEL-3108). The
  bundled C runtime defined `_POSIX_C_SOURCE`, which on Darwin hides `flock`,
  `arc4random_buf`, `st_mtimespec`, `fstore_t`, and
  `pthread_cond_timedwait_relative_np`, so every native Mac compile failed with
  "runtime object cache compilation failed". Release cross-builds passed only
  because the cross wrapper adds `-D_DARWIN_C_SOURCE`. The runtime now defines
  it on Apple targets, and the macOS release build checks the runtime without
  the wrapper flag.

## [0.22.12] - 2026-11-08

### Fixed

- Keep both quotes in a string literal whose payload starts and ends with an
  escaped quote, such as `"\"quoted\""` (FEL-3077). The parser stripped a
  second pair of quotes from the lexer's already-unquoted payload, so the
  string silently lost them, and `"\"\""` became empty. This also corrects
  compiler-generated GLSL reflection JSON keys and WASM import names, which
  used such literals.
- Zero-initialize class and struct literal storage, so fields omitted from a
  literal read as `0`, `0.0`, or `false` instead of stale heap bytes
  (FEL-3078). Optimized builds could previously return arbitrary values or
  trap when reading an omitted field.
- Apply class field initializers such as `var budget: Int = LIMIT` or
  `var items: Array<Int> = Array<Int>()` when a class literal omits the field
  (FEL-3092). Initializers were previously parsed and silently discarded. An
  initializer is evaluated in the declaring module, runs only when its field is
  omitted, works for literals written in other modules, and is inherited by
  subclasses. Initializers are type-checked against the field type, and they
  cannot refer to `this` or to other fields.

## [0.22.11] - 2026-11-04

### Fixed

- Make `continue` advance range, array, and string loops before their next
  condition check instead of repeating the same index indefinitely (FEL-3069).
  Preserve nested loop targets, `break`, and `while` behavior, including
  unconditional and nested-conditional `continue`.
- Retain the signed range-induction fix from 0.22.10: crossing `-1` to `0`
  must not carry an unsigned no-wrap assumption (FEL-3070). Extend optimized
  regression coverage to parameterized 13-by-13 cross-zero coordinate ranges,
  checking both cell coverage and coordinate-dependent results.
- Put hosted CI's existing LLVM SDK compiler probes and frozen-loader bridge
  inside a live-derived kernel memory/task scope before compiler execution.
- Verify packaged CUDA execution and invalid dependency/ABI rejection without
  coupling acceptance to internal cache filenames or human-readable status text.

## [0.22.10] - 2026-11-03

### Fixed

- Fixed signed ranges with negative literal or constant-folded starts so they
  terminate at the upper bound instead of continuing past it (FEL-3067).

## [0.22.9] - 2026-10-10

### Fixed

- Released file, read, update, close, and error-result owners in
  `sha256File()`. Repeated file hashing now returns allocator live usage to
  baseline in fast and release/ThinLTO builds while preserving the digest.

## [0.22.8] - 2026-09-26

### Fixed

- Released temporary strict-JSON `Result` and indexed `Option` containers while
  parsing Safetensors shard indexes. Repeated successful and rejected parses
  now return allocator live usage exactly to its baseline without invalidating
  names and shard values borrowed from the parsed document.

## [0.22.7] - 2026-09-25

### Release

- Require one exact-source Linux x64, macOS arm64, and Windows x64 asset set
  before publishing; stage cross-built inputs in a draft, sign the combined
  checksums, and publish only after downloading and comparing every asset.
- Repair the macOS arm64 runtime cross-build and Windows compiler ABI transform
  so the packaged compiler and version-matched package client can be built for
  those hosts.
- Include the exact version-coupled compatibility manifest beside the Windows
  compiler and verify it survives ZIP and installer creation; the installer now
  retains source-only runtime files and release provenance.
- Transfer unpublished draft assets by validated numeric release and asset IDs
  under the release runner token, with a read-only access probe before dispatch.

### Fixed

- Released the owned 16-byte success or error box when a
  `Result<String, E>` container is released, while preserving the borrowed
  string value. Repeated success and error lifecycles now return to the exact
  allocator baseline in fast and release/ThinLTO builds.
- Removed redundant manual String-box releases from SHA-256 and canonical-JSON
  cleanup paths now covered by `Result.releaseContainer()`.

## [0.22.6] - 2026-09-25

### Fixed

- Widened signed and unsigned fixed-width integers before storing them in
  `Option<T>` payloads. Vulkan readback now emits valid LLVM for an `Int32`
  result passed to `Some<Int64>`.

## [0.22.5] - 2026-09-21

### Fixed

- Closed every owned container and heap object created while opening, parsing,
  and closing Safetensors files, including mapped-file results, indexed JSON
  options, tensor metadata, shapes, dtype values, and strict-JSON limits.
- Made Safetensors metadata cleanup idempotent and completed strict-JSON UTF-8
  validation-result cleanup, so successful, repeated, and rejected lifecycles
  restore exact allocator live usage while recyclable reserve remains separately
  observable.

## [0.22.4] - 2026-09-20

### Fixed

- Resolved immutable module constants used by omitted default arguments during
  declaration registration, so same-module and imported calls emit typed
  scalar values instead of unresolved source identifiers. The compiler now
  covers fixed-width signed and unsigned integers, Boolean and floating-point
  constants, methods, and explicit-argument overrides, while rejecting
  mutable, compound, and unsupported defaults during semantic checking.

## [0.22.3] - 2026-09-20

### Fixed

- Preserved the concrete `String` ABI through `unwrap()` compatibility
  dispatch, so packaged `readText()` consumers and genuine
  `Result<String, E>` payloads lower `String.length()` to `seen_length`
  instead of emitting an undefined `ptr_length` symbol.

## [0.22.2] - 2026-09-19

### Fixed

- Standardized every generic `Option<T>` heap box on a 24-byte ABI and made
  nullable `.free()` lowering release that same concrete size, preventing
  `Option<String>` and indexed JSON traversal from retaining eight bytes per
  call or returning 24-byte slots to the 16-byte allocator size class.

## [0.22.1] - 2026-09-19

### Fixed

- Released every temporary native C-string adapter through the matching
  budget-aware runtime path, so file, path, directory, process, environment,
  and deterministic-path operations restore exact live allocator usage on
  both successful and failing calls.

## [0.22.0] - 2026-09-17

### Added

- Exposed recyclable small-object slab capacity through
  `memoryReservedBytes()` while `memoryStats().usedBytes` reports only live
  allocations; the memory limit and remaining budget still charge retained
  physical slabs.

### Fixed

- Reified generic `Result` payload types for `.free()` and released boxed
  repr(C) aggregate storage when its container closes, preserving imported
  aggregate layouts and exact allocator cleanup.
- Matched owned integer, floating-point, and Unicode text allocations to
  their release size classes, and avoided allocating temporary canonical-JSON
  key/value wrappers during indexed traversal.

## [0.21.1] - 2026-09-17

### Fixed

- Released nested successful canonical-JSON results and owned numeric text so
  repeated serialization returns to its warmed allocator baseline.
- Lowered indexed class `.free()` through the accounted class-release path
  instead of emitting an undefined class method symbol.

## [0.21.0] - 2026-09-16

### Fixed

- Released SHA-256 hexadecimal digests as owned strings without leaking
  temporary builder parts, and added an explicit digest-result cleanup path.
- Matched compiler-created array storage to the runtime's aligned resize and
  release accounting so repeated narrow-array lifecycles return to their warm
  allocator baseline.

## [0.20.15] - 2026-09-16

### Fixed

- Matched compiler-generated class destruction to accounted allocation and
  corrected allocation/array-release memory effects so repeated class and
  strict-JSON lifecycles return precisely to their warm allocator baseline,
  including optimized builds.
- Extended fixed-width signed and unsigned integer receivers correctly for
  string conversion, including the full `UInt64` range.

## [0.20.14] - 2026-09-16

### Fixed

- Fixed FEL-1585 so `Array<T>` constructors retain the complete byte width of
  fixed-width `@repr(C)` aggregate elements instead of defaulting to an
  eight-byte pointer slot.
- Lowered aggregate `Array.push` through bounded concrete-value scratch while
  preserving ordinary class-handle arrays, with same-module, cross-module,
  nested-layout, growth, indexing, borrowing, and cleanup coverage in fast and
  release/ThinLTO builds.

## [0.20.13] - 2026-09-15

### Fixed

- Fixed FEL-1550 so generic `Result<T, E>` constructors explicitly preserve
  `Float`, `Float32`, Boolean, and fixed-width integer payload bits in the
  erased storage word instead of emitting mismatched LLVM call operands.
- Corrected scalar unwrap reification, including the required 32-bit truncation
  before `Float32` bitcasting, with same-module and cross-module fast plus
  release/ThinLTO execution and IR coverage.

## [0.20.12] - 2026-09-15

### Fixed

- Fixed FEL-1583 so fixed-width `@repr(C)` aggregate decorators are registered
  across the complete import graph before enclosing class layouts are frozen.
- Preserved concrete nested aggregate layouts through same-module, direct, and
  transitive imports, including `Result` construction and fast plus
  release/ThinLTO execution of the Qwen resident-tensor geometry.

## [0.20.11] - 2026-09-14

### Fixed

- Fixed FEL-1581 so `Array.free()` releases both physical storage and Seen's
  allocator reservation, preventing chunked large-file validation from
  accumulating impossible live-byte totals before accelerator startup.
- Hid the Seen `env.remove` implementation from native ELF interposition so
  CUDA's libc `remove(3)` call cannot enter a mismatched SeenString ABI, with
  fast and release/ThinLTO RTX 4090 coverage after repeated bounded allocation.

## [0.20.10] - 2026-09-14

### Fixed

- Fixed FEL-1579 so native Linux x86-64 projects can explicitly declare the
  packaged `seen_cuda` resource runtime and link it from a signature-keyed,
  project-local cache without system installation or source copying.
- Kept CUDA SDK discovery behind the manifest opt-in, rejected missing or
  incompatible packaged runtimes before output publication, and added fast,
  release/ThinLTO, installed-layout, and real RTX 4090 ownership coverage.

## [0.20.9] - 2026-09-13

### Fixed

- Fixed FEL-1578 default-argument parsing so negative scalar defaults retain
  their numeric operand instead of producing a bare minus token in LLVM IR.
- Preserved the declared ABI width for omitted `Int8`, `Int16`, `Int32`,
  `Int64`, and machine-`Int` defaults in same-module and imported calls, with
  fast, release/ThinLTO, pre-optimization call-shape, and installed-payload
  regressions.

## [0.20.8] - 2026-09-12

### Fixed

- Fixed FEL-1577 right-shift lowering so unsigned fixed-width integers use
  logical zero-fill while signed integers retain arithmetic sign extension.
- Defined shift counts modulo the declared left-hand width and added fast plus
  release/ThinLTO coverage for every integer width, cross-module and container
  use, and the deterministic Qwen RNG stream.

## [0.20.7] - 2026-09-12

### Fixed

- Fixed FEL-1576 static lowering for `String.fromCString` so packaged CUDA
  diagnostic conversion calls the shipped `seen_cstr_to_str` runtime ABI and
  never emits an undefined `String_fromCString` symbol.
- Added null-safe CUDA diagnostic conversion, explicit paired C-string cleanup,
  and fast plus release/ThinLTO executable coverage for `cudaError` and
  `cudaErrorAt` with real native strings.

## [0.20.6] - 2026-09-11

### Fixed

- Fixed FEL-1575 lowering for addresses of nested fixed-width `@repr(C)`
  aggregate fields passed to C pointer parameters. Nested member paths now
  preserve field storage addresses across class-handle transitions instead of
  loading the aggregate or treating its first bytes as another object handle.
- Added same-module and cross-module, const and mutable pointer, direct and
  multi-level member, fast, release/ThinLTO, generated-IR, and exact Qwen
  projection-selection regressions.

## [0.20.5] - 2026-09-11

### Fixed

- Fixed FEL-1574 lowering for fixed-width `@repr(C)` aggregate literals
  assigned to aggregate-typed class fields. Imported ABI identity now survives
  type-header loading, class layout registration retains concrete aggregate
  fields, and literal storage is loaded before by-value assignment.
- Added same-module and cross-module constructor, assignment, repeated-reset,
  readback, fast, release/ThinLTO, generated-IR, and source-only installed
  payload regressions, including the packaged CUDA `CudaAlgorithm` shape.

## [0.20.4] - 2026-09-09

### Fixed

- Fixed FEL-1573 lowering for fixed-width `@repr(C)` aggregate values passed to
  generic `Result` constructors. Direct and cross-module `Ok<T, E>` calls now
  erase aggregate payloads through owned storage while preserving the concrete
  aggregate ABI at construction, propagation, and unwrap boundaries.
- Added fast and release/ThinLTO regressions for direct `BFloat16` results,
  cross-module propagation, generated LLVM signatures, and the source-only
  installed release payload used by downstream Qwen compilation.

## [0.20.3] - 2026-09-09

### Fixed

- Fixed FEL-1572 call lowering for fixed-width `@repr(C)` aggregate literals.
  Literal construction storage is now loaded as the concrete aggregate value
  before a by-value call, preserving the declared ABI in same-module and
  cross-module calls without changing local or generic `Result` values.
- Added fast and release/ThinLTO regressions for direct literals, locals, and
  `Result`-unwrapped values, including the Qwen `BFloat16` call shape and the
  source-only installed release payload.

## [0.20.2] - 2026-09-09

### Fixed

- Fixed FEL-1571 lowering for pointer-typed fields in fixed-width `@repr(C)`
  aggregates. Pointer fields now retain the concrete LLVM `ptr` ABI through
  construction, assignment, direct and cross-module returns, field access,
  and generic `Result` payloads, while Seen expressions continue to observe
  the established integer-handle representation.
- Added release-payload and fast/release ThinLTO regressions for the exact
  pointer-field cast shape used by the Qwen SQW reader.

## [0.20.1] - 2026-09-08

### Fixed

- Fixed FEL-1570 aggregate lowering so fixed-width `@repr(C)` values retain
  their concrete LLVM ABI through constructors, locals, direct returns,
  cross-module declarations and calls, and field access.
- Fixed packaged CUDA standard-library executable compilation by preserving
  the concrete `String` return type of `String.fromCString` and placing native
  object functions and data in independently removable sections. CPU-only
  builds can import CUDA API types without locating or linking a GPU SDK.

## [0.20.0] - 2026-09-08

### Added

- Added FEL-1569's generation- and device-checked borrowed CUDA stream launch
  token, allowing separately built model-kernel adapters to enqueue on the
  exact Seen-owned stream without ownership transfer, allocation, fallback,
  or implicit synchronization; RTX 4090 coverage includes ordered transfers,
  graph capture/replay, stale-handle rejection, and teardown.
- Advanced the release runtime compatibility identity to `runtime-v4`, binding
  the optional `seen-cuda-stream-launch-token-v1` ABI without changing
  CPU-only dependency isolation.

## [0.19.4] - 2026-09-07

### Fixed

- Completed FEL-1559 for qualified pointer types: unary dereference now strips
  `const` from the pointee before selecting its fixed-width LLVM load, so
  `*const UInt8` remains an `i8` load instead of widening to `i64`.
- Fixed FEL-1560 mapped-resource close ownership by adding consuming close
  operations whose typed failure values retain the sole retryable
  `MappedWindow` or `MappedFile` owner; deterministic runtime fault injection
  verifies unlock, unmap, busy-file, and file-close retry paths.
- Fixed FEL-1561 strict-JSON error cleanup so failed parse results destroy only
  parser-owned state and never claim that an unsuccessful result transferred a
  value to the caller.
- Fixed FEL-1565 standalone stdlib packaging to copy only canonical tracked
  sources and to reject temporary, build, target, or cache members before a
  component can be signed or uploaded.
- Fixed FEL-1567 ownership analysis across calls and conditional control flow:
  borrowed parameters do not consume their arguments, moves in non-terminating
  branches are merged conservatively, terminating branches do not poison the
  surviving path, and invalid use-after-move is rejected before LLVM lowering.

## [0.19.3] - 2026-09-01

### Fixed

- Fixed FEL-1550 for scalar `Result<T, E>` payloads: `unwrap()` on
  `Float`, `Float32`, `UInt32`, `Int32`, `Int16`, and `Int8` results now
  reifies the erased `i64` handle to the concrete payload type (bitcast for
  floats, truncation for narrow integers) at method finalization instead of
  returning raw handle bits.
- Fixed FEL-1551 for `transmute<T>` and `unsafe` blocks: the parser now
  pushes `unsafe` blocks into the current statement block, so returns and
  assignments inside them execute instead of being silently dropped; the
  statement driver publishes the incremented unsafe depth to nested
  statement lowering so unsafe-only builtins are reachable inside the block;
  generic meta-builtin calls (`transmute<T>`, `stackAlloc<T>`,
  `__default<T>`) resolve during call validation; the transmute result
  register is allocated after its scratch slot so the fallback
  alloca/store/load path emits monotonically numbered, optimizer-valid IR;
  and `transmute<T>(x)` infers type `T` instead of the argument type, so
  assigning the punned result no longer double-coerces the bits.
- Fixed FEL-1552 for float-to-unsigned casts: `Float`/`Float32` to
  `UInt32`/`UInt64` conversions now emit `fptoui` instead of leaving the
  value unlowered.
- Fixed FEL-1553 for `UInt64` operations: comparisons use unsigned
  predicates (`ult`/`ule`/`ugt`/`uge`), division and remainder use
  `udiv`/`urem`, and mixed `Float`/`UInt64` conversions use `uitofp`.
- Fixed FEL-1559 for pointer dereference width: `*UInt8` (and other
  fixed-width pointees) now load the pointee's actual LLVM type instead of
  an `i64` slot.
- Fixed FEL-1561 memory leak in `parseStrictJson`: failed parses destroy
  the `JsonParseResult` before returning the error, reclaiming roughly
  2 KB per malformed document.

## [0.19.3] - 2026-08-30

### Fixed

- Made the signed Linux compiler component the canonical stripped byte
  sequence embedded by the complete archive, DEB, RPM, and AppImage delivery
  paths. Every package now carries bounded provenance metadata and verifies
  compiler SHA-256, size, build ID, version, CPU baseline, source commit, and
  signed source-asset identity before use and after installation.
- Added a fail-closed pre-upload release gate that extracts every produced
  Linux delivery, compares its compiler byte-for-byte with the signed
  component, and performs a clean-prefix install with installed-path hash
  readback. Tampered, stale, mismatched, or ambiguous provenance is rejected.

## [0.19.1] - 2026-08-30

### Fixed

- Completed FEL-1554 for aggregate values first bound to a local before
  `Ok`/`Err`: `@repr(C)` literals now enter locals as concrete LLVM
  aggregates, and non-literal aggregate payloads receive correctly sized
  escaping storage before crossing the generic `Result<T, E>` handle ABI.
  Same-module and cross-module fast and release/ThinLTO regressions cover the
  production Qwen source shape.

## [0.19.0] - 2026-08-30

### Added

- Added the `seen-structured-async-v1` native Seen contract with one-shot tree
  cancellation, bounded operation contexts, a duplicate-suppressing wake
  queue, move-only scopes and typed join handles, deterministic scheduling,
  select/race/timeout helpers, bounded fan-out, wait groups, barriers, and
  deterministic reduction.
- Added named ASYNC-001A through ASYNC-001G adverse-path fixtures and a
  compiling structured-async example. The release gate verifies cancellation,
  limits, partial progress, deterministic order, and idempotent cleanup using
  the fresh compiler.

### Changed

- Replaced the pre-1.0 poll-all coroutine coordinator and disconnected future
  class with the bounded `async.mod` surface. Scheduling and cancellation
  policy remain in Seen and use only the ledgered monotonic-clock adapter.

### Fixed

- Fixed FEL-1544 by preserving Float32 receiver types through method lowering
  and promoting them explicitly before runtime string conversion, including
  direct, array-loaded, concatenated, and multilingual expressions.
- Fixed FEL-1545 by emitting true LLVM `float` arithmetic and comparisons for
  `Float32` operands, preserving finite, overflow, underflow, infinity, and NaN
  behavior after generic array access.
- Fixed FEL-1546 by lowering fixed-width integer-to-float conversions with the
  source integer width and correct signedness; `UInt64` now uses `uitofp`
  before floating-point division.
- Fixed FEL-1549 by giving postfix `as` casts their correct precedence before
  comparisons and short-circuit operators, so every Float-to-Int conversion is
  lowered before integer comparison.
- Fixed FEL-1554 by preserving concrete multi-field aggregate types through
  generic `Result<T, E>` validation and unwrap, including cross-module
  release/ThinLTO calls, instead of routing value payloads through `i64`.
- Fixed FEL-1555 by lowering `Array<T>.data()` to the typed array data-pointer
  primitive; accepted source no longer emits an undefined `Array_data` symbol.

## [0.18.1] - 2026-08-29

### Fixed

- Completed FEL-1547 by distinguishing conventional `///` documentation
  sequences from isolated triple-slash block comments in both lexical and raw
  import scanning. Production-shaped recursive module graphs now retain their
  imports and declarations, including `CpuMiniEngine_open`, instead of linking
  an incomplete graph.
- Strengthened recursive-import certification with conventional documentation,
  true hidden block-comment imports, multiline imports, a 24-module graph, and
  release/ThinLTO symbol and execution checks under bounded memory.
- Replaced the prior missing-symbol or invalid-IR failure with stable source
  diagnostics when a downstream module has an independent ownership error.

## [0.18.0] - 2026-08-29

### Added

- Added the `seen-sync-v1` synchronization contract: compiler-proven `Send`
  and `Share`, checked `Arc<T>`, typed atomics and memory orders, bounded typed
  channels, scoped mutex/RW-lock guards with poisoning, and bounded lock-order
  diagnostics over a generation-checked OS adapter.
- Added the `seen-deterministic-context-v1` runtime-input contract and the
  `seen-program-artifacts-v1` / `seen-program-reproducibility-v1` evidence
  formats, with fail-closed required-CI, fresh-compiler, and release-preparation
  wiring.

### Changed

- Unified deterministic CLI handling across `compile`, `check`, and `run`.
  `--deterministic` now implies the semantic deterministic profile and
  `--simd=none`, contradictory options fail with stable `core.004c.*`
  diagnostics, deterministic run uses the policy-aware AOT path, and the
  legacy `seen determinism` command is rejected.
- Removed the pre-1.0 raw mutex, atomic, pipe-channel, barrier/TLS, atomic queue,
  and atomic stack compatibility surfaces; synchronization policy now lives in
  native Seen with no silent fallback.

### Fixed

- Kept deterministic compiler re-execution separate from the public bounded
  user-program environment snapshot, so contained builds can preserve their
  verified toolchain controls without weakening the 128-variable runtime cap.
- Made `seen run --deterministic` launch generated programs with only the
  validated deterministic input set, so compiler containment variables cannot
  overflow or perturb the program's bounded environment snapshot.
- Fixed FEL-1547 by closing recursive project imports deterministically from a
  root source file, typing the complete declaration graph before lowering, and
  rejecting invalid or unresolved project-module IR before publication.
- Fixed FEL-1548 by streaming moderate multi-module compilation rather than
  retaining the whole-project AST, with a required 24-module release/ThinLTO
  regression capped at 7 GiB and a stable bounded failure path.
- Made two-builder reproducibility certification consume independently signed,
  pre-pinned builder inventories; the finalizer no longer creates signing keys
  or signs either builder's evidence.

## [0.17.0] - 2026-08-27

### Added

- Added the backend-neutral bounded `reactor` standard-library surface with
  move-only native handles, generation-safe registrations, finite readiness
  and completion batches, cross-thread wakeups, monotonic timers, fair event
  budgeting, stable diagnostics, and deterministic cleanup.
- Added real Linux epoll readiness, macOS kqueue readiness, and Windows IOCP
  completion adapters with explicit capability reporting and no silent backend
  substitution.
- Added a fixed-worker bounded blocking pool for operations without native
  completion support, including queued cancellation, joined shutdown, and
  worker/queue limit evidence.

### Fixed

- Fixed FEL-1538 by keeping production Safetensors traversal indexed and
  bounded, preserving the parsed document through metadata cloning, and
  certifying the exact 124-tensor Qwen header plus repeated ownership cleanup.
- Corrected compiler lowering for addresses of class fields so foreign
  close/out-parameter calls receive field storage rather than the field value.
- Removed an invalid LLVM `inaccessiblemem` claim from general foreign
  declarations so ThinLTO cannot discard writes through pointer-valued ABI
  arguments.
- Made Windows and Unix release payloads recursively source-only for the
  runtime, including the reactor adapter, while excluding generated objects,
  signatures, and archives.
- Made the compiler resolve its version-coupled sibling `seen-pkg` before any
  stale checkout build-tools helper, and preserved the underlying per-test log
  when post-install Gate-0 certification fails.
- Closed a detached-process cleanup race in the hard memory guard by requiring
  repeated empty token scans across `setsid` fork/exec transitions before the
  supervisor may report the guarded tree drained.
- Pinned and audited every post-bootstrap contract executable to the declared
  portable release CPU baseline before execution, preventing native-only
  instructions from reaching hosted x86-64 runners after a successful rebuild.

### Changed

- Bumped the runtime compatibility identity to `runtime-v3` and added the
  reactor source set to project-local runtime cache signatures.
- Added named REACTOR-001A-H fixtures plus native, undefined-behavior,
  address-sanitizer, cleanup, and 30-sample wakeup contracts to required CI.

## [0.16.0] - 2026-08-27

### Added

- Added checked nanosecond `Duration`, monotonic `Instant`, wall-clock
  `SystemTime`, injectable manual `Clock`, stable time errors, and a minimal
  ledgered native clock/sleep adapter.
- Added bounded one-shot and interval timer queues with cancellation,
  deadline-aware waits, explicit missed-tick policy, and no per-operation
  worker threads.
- Added strict RFC 3339 parsing and canonical UTC formatting plus seeded,
  caller-owned deterministic backoff with bounded attempts and jitter.

### Fixed

- Made unimported extension-style calls fail consistently during both checking
  and compilation instead of lowering to a latent runtime trap.
- Made `str.string.lines` a single byte-indexed pass, preserving mixed UTF-8,
  LF, CR, CRLF, trailing-empty, and `dropEmpty` behavior for the full Qwen
  merges corpus.
- Retained the v0.15 large-object JSON, tokenizer, installed-payload, bounded
  Array mutation, and portable executable repairs as required release
  regressions so Seen Qwen can proceed against the v0.16 toolchain in parallel.
- Kept serial builds serial through LLD and ThinLTO, cached every native TEE
  runtime component as an atomic signed object, and replaced POSIX command
  capture's fork path with `posix_spawn`, allowing cold-cache builds to remain
  below the verified 24-task containment ceiling.

### Changed

- Added fast and release/ThinLTO time, extension-resolution, and production
  line-splitting contracts to required CI after the clean-checkout compiler
  rebuild.

## [0.15.0] - 2026-08-26

### Added

- Added the production `fs` surface with raw bounded `OsString` and `Path`
  values, move-only files and directories, checked 64-bit positional I/O and
  metadata, confined traversal, symbolic links, secure adjacent temporary
  files, advisory locks, durability, preallocation, sparse-file operations,
  space queries, crash-safe atomic replacement, recursive cleanup, and
  cross-filesystem move policy.
- Added backend-neutral bounded gather I/O and explicit direct-I/O
  `Off`/`Preferred`/`Required` policy with alignment diagnostics, partial
  completion, and observable fallback counters.
- Added reproducible Unicode 16.0 tables and the independently packable
  `seen_tokenizers` package with bounded strict tokenizer JSON, deterministic
  byte-level BPE, byte fallback, explicit special-token policy, hostile-input
  fixtures, and Qwen UTF-8 vocabulary coverage.
- Added real ext4 and XFS filesystem certification, offsets above 4 GiB,
  direct-I/O execution, lock contention, overflow, sparse allocation,
  durability, resource cleanup, and native-boundary inventory coverage.

### Fixed

- Defined and tested distinct UTF-8 byte and codepoint indexing contracts so
  U+2581 and other non-ASCII tokenizer entries can be scanned and sliced
  without truncation or representation drift.
- Made strict JSON grammar scans byte-indexed while preserving decoded Unicode
  strings, allowing valid Qwen vocabulary files to parse deterministically.
- Kept strict JSON parsing behind a release-safe stack boundary and added
  bounded indexed object traversal for large model vocabulary objects.
- Installed the compatibility manifest alongside the compiler and certified
  that release payloads include the strict JSON and SHA-256 standard modules.
- Corrected LLVM 22 coroutine-end declaration and call emission while retaining
  the prior LLVM ABI on older supported toolchains.
- Lowered Boolean Array push and assignment and String Array assignment through
  width-correct runtime helpers, and bounded remaining synchronous generic
  mutation scratch so production vocabulary loops cannot exhaust an 8 MiB
  stack.
- Moved installed-compiler runtime object generation into signed,
  content-addressed project-local caches with atomic publication and
  fail-closed compilation, eliminating writes to installed prefixes and stale
  object fallback.
- Changed bulk tokenizer vocabulary ingestion to indexed object traversal and
  certified all 248,044 mixed UTF-8 entries with deterministic ownership and
  cleanup.

### Changed

- Updated required CI to run the filesystem and tokenizer release contracts
  inside the existing read-back-verified aggregate scope with serial workers,
  per-command virtual-memory bounds, swap disabled, and bounded timeouts.
- Pinned required CI to the hosted 8 MiB stack and the large-object JSON
  regression to the portable x86-64 release target, preventing developer-shell
  limits or host-native instructions from masking release failures.
- Added an explicit manual trigger for required CI so an exact-main
  certification can be dispatched when GitHub records a push without creating
  its workflow run.
- Made Unicode 16 tokenizer asset checks verify the committed pinned digest
  without depending on the host Python Unicode database version; regeneration
  still requires UCD 16 and must reproduce the same digest.
- Made installer and signed runtime-component payloads source-only and
  recursive, including CUDA sources, while explicitly removing legacy runtime
  object cache files during upgrades.
- Pinned post-bootstrap filesystem and tokenizer release contracts to the
  declared portable CPU baseline and added direct VEX/EVEX executable audits
  with positive AVX and negative AVX-512 fixtures.

## [0.14.0] - 2026-08-26

### Added

- Added stable low-precision storage ABI types, checked 64-bit tensor geometry,
  borrowed spans, bounded 2/3/4/8-bit packed views, and move-only aligned host
  buffers with 16–256-byte alignment.
- Added move-only read-only mapped files and bounded windows with offsets above
  4 GiB, truncation detection, paging advice, page locking, optional NUMA
  placement, deterministic cleanup, and 60 GiB sparse-file certification.
- Added native streaming SHA-256, strict bounded I-JSON parsing, deterministic
  canonical JSON output, and zero-copy Safetensors tensor windows with hostile
  metadata validation and shard-index routing.
- Added an explicit Linux x86-64 CUDA resource subsystem for devices, device
  and pinned memory, asynchronous transfers, streams, events, graph
  capture/replay/update, and deterministic F16/BF16 cuBLASLt selection.
- Added frozen Qwen3.8-27B source/model/tokenizer locks, strict configuration
  and tensor-role contracts, content-addressed artifact promotion, environment
  capture, and versioned correctness, benchmark, engine, profile, SQW, and
  terminal-experiment evidence schemas.
- Added release-blocking CPU-only dependency isolation, native-boundary
  inventory, sanitizer/leak paths, schema rejection fixtures, and real RTX 4090
  prerequisite certification. Qwen model execution remains planned for 0.15.

## [0.13.0] - 2026-08-25

### Added

- Added native bounded growable byte storage with explicit alignment policy,
  checked capacity and growth limits, borrow-safe mutation, zeroed allocation,
  explicit copying, stable failures, and deterministic cleanup.
- Added synchronous byte stream traits and bounded native Seen memory streams
  with context-aware read, write, seek, buffered-read, flush, exact partial
  progress, stable cancellation/timeout failures, and idempotent cleanup.
- Added bounded limited, counting, tee, hashing, and buffered stream adapters,
  plus `copyLimited` with caller-sized scratch storage, separate read/write
  progress, explicit completion/limit state, and deterministic cleanup.
- Added strict and lossy bounded UTF-8 codecs plus checked little- and
  big-endian integer and lossless Float16, BFloat16, and Float64 bit-pattern
  storage codecs.
- Added asynchronous byte stream traits and native direct-ready memory streams
  with checked borrowed spans, exact 64-bit partial progress, cancellation
  before side effects, bounded writes, and deterministic cleanup.
- Fixed async coroutine IR register allocation so generated setup instructions
  are emitted in valid SSA order.

## [0.12.0] - 2026-08-25

### Added

- Added native checked byte ownership with 64-bit range geometry,
  generation-bound immutable views, exclusive mutable views, cancellation-aware
  acquisition, stable `byte.*` failures, and idempotent cleanup.

## [0.11.1] - 2026-08-24

### Fixed

- Added release-blocking regression coverage proving compiler-emitted and
  aligned allocation failures terminate generated processes promptly with
  status 134, a bounded diagnostic, and no lingering child process after the
  allocation limit is reached.
- Locked in safe tiny, empty, nested, and malformed JSON-object parsing,
  optional/class-return lifetimes, owned one-pass serialization and builder
  cleanup, and repeated adverse-input handling.
- Kept imported scalar functions distinct from same-named class methods and
  added the `E015` semantic diagnostic for proven imported-call argument type
  mismatches before invalid LLVM can reach optimization.
- Preserved nested `Array<Array<Int>>` construction, push, return, indexing,
  mutation, optimizer verification, and destruction across tokenizer-shaped
  batches.
- Preserved owned fields and shapes in class values returned from Array-backed
  safetensors metadata lookups, including missing and partially constructed
  paths.
- Verified and locked in `seen check`/`seen compile` agreement when tests import
  modules through their project-qualified package path, without probing a
  nonexistent package below `tests/`.
- Kept external consumers of `seen_std` free of the historical
  `str.string`/`io.file` import cycle without consumer-local shims.
- Made keyless release signing tolerate bounded, classified transient Sigstore
  transport failures while continuing to fail immediately for permanent
  signing or identity errors.
- Normalized the leak/soak checker benchmark against its frozen accepted
  implementation so the unchanged 5/30/5 regression gate measures checker
  changes instead of differences between hosted-runner CPU models.

### Changed

- Added release-blocking, capped regressions for the seven stabilization fixes,
  with tracked compiler fixtures, bounded failure diagnostics, repeated
  ownership/adverse-input matrices, and supported sanitizer execution.
- Restored group-wide OOM setup on modern systemd user managers by requesting
  scope `OOMPolicy=kill` before entry. Managers older than 253 retain the
  direct `memory.oom.group` fallback, and every path still refuses execution
  unless the kernel read-back is exactly `1` with swap disabled.

## [0.11.0] - 2026-08-23

### Added

- Added native `seen-gate0-certification-v1` evidence and a clean-checkout
  required-CI gate that hash-verifies the pinned bootstrap compiler, performs
  the full contained serial rebuild and canonical `seen test` acceptance,
  fuzz-smokes the bounded parser with seed 1101, proves deterministic package
  bytes, records platform applicability, and forbids repair or disabled
  workflow fallbacks.

- Added `seen-release-artifact-manifest-v1` and native CORE-004B policy for an
  exact, ordered compiler, runtime, standard-library, and package-client set.
  Release components now carry canonical source pins, checksums, verified
  signature-bundle digests, signer identity, bounded sizes, deterministic
  archives, and fail-closed verification before upload.

- Added `seen-bootstrap-reproducibility-v1` and release-matrix peer comparison
  for byte-identical compiler outputs from two independent builders, including
  strict GNU build-ID/dynamic-relocation normalization where required, with
  pinned source/toolchain/epoch/containment evidence, safe atomic manifests,
  and fail-closed builder, root, and artifact identity checks.

- Added `seen-test-leak-soak-v1` with canonical bounded providers for host,
  mapped-I/O, persistent-task, GPU, staging, and committed/resident VRAM
  resources; balanced lifecycle accounting; typed leak failures; explicit
  unsupported states; and deterministic fuzz, coverage, benchmark, and soak
  gates.

- Added `seen-benchmark-evidence-v1` with canonical hardware, toolchain,
  commit, cgroup, correctness, bandwidth, memory, VRAM, transfer, fallback,
  and maturity evidence; pinned 5/30/5 sampling; and a hard five-percent gate
  for designated kernels that forbids silent fallback and compile-only claims.

- Added `seen-test-fuzz-corpus-v1` with bounded deterministic corpus
  minimization, content-addressed payloads, stable failure-code replay,
  canonical manifests, cancellation, atomic output, and cleanup validation.

- Added `seen-test-instrumentation-v1` and canonical `seen test` coverage,
  UndefinedBehaviorSanitizer, and ThreadSanitizer profiles. Per-test builds
  carry instrumentation reports and bounded profile outputs; component
  evidence requires software execution of compiler host, GPU emitters, Seen
  modules, runtime, and ABI shims while forbidding compile-only or hardware
  self-certification.

- Added `seen-secret-marker-v1` with move-only `SecretString` and
  `SecretBytes`, always-redacted formatting, explicit typed reveal policy,
  bounded construction, cancellation, idempotent clearing, mutable-byte
  zeroisation, and deterministic no-plaintext-leak verification.

- Added `seen-owned-resource-v1` and compile-time move-state analysis for
  `@move` and `@c_resource` owners. Transfers invalidate the source binding,
  control-flow joins reject possibly moved use, cleanup is idempotent, and the
  contract includes bounded trace, fuzz, coverage, benchmark, and native tests.

- Added `seen-error-policy-v1` with deterministic permanent, retry,
  cancellation, and exhaustion dispositions; explicit bounded attempts;
  fail-closed contradictory-policy validation; and orthogonal sensitive-message
  redaction.

- Added `seen-error-api-migration-v1`, replacing standard-library and bootstrap
  verifier string-error `Result` APIs with `SeenError`, removing the bespoke
  file result carrier, preserving a closed frozen-bootstrap exception inventory,
  and adding deterministic audit, fuzz, coverage, benchmark, and native tests.

- Added the native `seen-typed-error-v1` classification contract for OS, I/O,
  process, network, timeout, cancellation, parse, and resource failures with
  stable codes, explicit retry policy, native codes, and bounded validation.

- Added the native `seen-error-v1` structured error and operation-context
  contract with bounded recursive causes, explicit retry/redaction policy,
  sensitive-message redaction, stable diagnostics, schema, tests, and example.

- Added the native `seen-test-migration-v1` ownership contract for compiler,
  standard-library, and external-package tests, including package-rooted
  execution, deterministic host validation, bounded fuzz/performance evidence,
  Stage-1 acceptance coverage, documentation, and a compiling example.

- Added native `seen-test-report-v1` validated human, canonical JSON, and
  escaped JUnit reporting with deterministic ordering, stable diagnostics,
  bounded output, byte fuzzing, coverage, and performance gates.
- Added native `seen-test-fixture-v1` deterministic isolated fixture plans
  with explicit seeds and targets, canonical file/environment inventories,
  owned cleanup roots, strict materialization fixtures, and bounded
  fuzz/coverage/performance gates.
- Added native `seen-test-assertion-v1` structured assertions and
  `seen-test-snapshot-v1` exact-text snapshot comparison with bounded portable
  names, explicit update policy, stable diagnostics, deterministic rendering,
  fuzz/coverage/performance gates, and a compiling example.
- Added the native `seen-test-run-v1` canonical `seen test` runner with
  deterministic selection, bounded serial execution, stable exit codes,
  retained logs, explicit timeout and privilege policy, and transactional JSON
  and JUnit reports.
- Added native `seen-test-discovery-v1` manifests with deterministic path
  ordering, strict unit/integration classification, and composable
  ignored/slow/platform/privileged categories. Legacy all-tests now records
  and validates the same canonical inventory for the forthcoming `seen test`
  runner.
- Added native `seen-release-optimization-plan-v1` validation and explicit
  `--lto=full|thin` release modes with stable `core.rel.003.*` diagnostics.
  PGO generation/use now covers Seen modules and retained native objects,
  requires canonical merged profile input, keys caches by profile bytes, and
  fails closed instead of falling back between profiles or LTO modes.
- Added native `seen-build-instrumentation-evidence-v1` policy and evidence,
  with stable `core.rel.002.*` diagnostics and explicit debug, LLVM coverage,
  ASan, UBSan, TSan, and MSan compiler flags. Instrumentation now reaches Seen
  modules, the retained C runtime, and ledgered ABI shims; compiler builds emit
  compile-only evidence and cannot self-certify hardware execution.
- Added the native `seen-machine-diagnostic-v1` envelope with bounded
  `SeenError` fields and cause trees, deterministic JSON, stable
  `core.rel.001.*` validation diagnostics, source locations, explicit backend
  maturity/fallback metadata, sensitive-field redaction, fuzz and benchmark
  gates, and a compiling example. The compatibility manifest now binds the
  diagnostic schema used by compiler and accelerator gates.
- Added the native `seen-production-source-policy-v1` contract with bounded
  `core.003d.*` diagnostics, deterministic fixtures, fuzzing, coverage, and a
  compiling example. Compiler inputs are unmodified production source bytes;
  production paths reject rewrite requests and digest drift and verify every
  disposable bootstrap source copy byte-for-byte against the checkout.
- Added the native `seen-production-ir-policy-v1` contract with bounded
  `core.003c.*` diagnostics, deterministic fixtures, fuzzing, coverage, and a
  compiling example. Production paths consume unmodified production IR, reject
  repair requests and byte-identity drift, and never
  install a repaired frozen-bootstrap Stage-2 seed as production output.
- Added native deterministic global-initialization planning with a checked
  dependency-first schedule, bounded `core.003b.*` diagnostics, cancellation,
  strict fixtures, fuzz and benchmark gates, a compiling API example, and an
  end-to-end cross-module runtime regression shared by compile, check, and JIT.
  Per-module LLVM constructors now receive unique bounded priorities, and the
  object-cache compatibility identity is `seen-object-cache-abi-v3`.
- Added native bounded recursive import-graph resolution with deterministic
  UTF-8 ordering, stable structured diagnostics, cancellation and cleanup
  behavior, strict fixtures, fuzz and benchmark gates, and a compiling API
  example shared by compile, check, and JIT paths. Existing compiler codegen
  and C-import module cycles were removed so the same fail-closed resolver also
  governs compiler-internal graphs.
- Added a strict release compatibility-manifest schema, canonical 0.11.0
  component/ABI/target record, native Seen validation model, and deterministic
  invalid/limit/cancellation/cleanup fixtures.
- Added explicit-input native Seen compatibility-manifest generation,
  canonical rendering, strict runtime decoding and matching, transactional
  output, and fail-closed package-client consumption of installer-shipped
  manifest bytes.
- Added the versioned canonical reusable-package layout, native Seen
  validation/rendering API, deterministic package archive fixture, and an
  external consumer that imports the package through a local alias.
- Added the versioned, schema-defined native-boundary ledger and a deterministic fail-closed validator for production ABI symbols.
- Added a deterministic foreign-symbol/backend source inventory and restored the required CI gate that rejects unreviewed inventory drift.
- Replaced obsolete disabled workflow fallbacks with one bounded, commit-pinned required CI contract and deterministic validation fixtures.
- Enforced the required CI gate inside a read-back-verified, zero-swap Linux memory and task scope with serial workers, bounded execution time, and deterministic containment fixtures.
- Added a tag-triggered, commit-pinned release workflow that reruns clean
  contained certification, installs pinned Cosign 3.1.3, and invokes the
  existing release script with GitHub OIDC keyless signing and write access
  limited to release publication.

### Changed

- Bumped the shipped Seen compiler, workspace, CLI, LSP, version-coupled
  package client, release documentation, installer metadata, tests, and
  compatibility manifest to `0.11.0` under the pre-1.0 minor-version policy.
- Refreshed the Linux frozen bootstrap seeds for the current compiler graph
  while preserving their immutable v2 compatibility contract. The guarded
  Stage-1 invocation alone uses that historical object-cache namespace;
  produced and ordinary compilers remain on the live v3 namespace, and the
  seed receives only the version-matched package helper built in the same
  contained rebuild. Stage-2-to-Stage-3 rebuilds explicitly bind the live
  compatibility root instead of probing the temporary compiler directory.
- Release packaging now requires the version-coupled package client produced
  by the verified build. It no longer builds or substitutes a missing client,
  accepts missing checksums, or continues after signature verification fails.
- Capped rebuilds now use at most 60% of total memory while retaining a
  10%-of-total live-availability reserve. Zero swap, serial workers, the
  24-task aggregate ceiling, per-process limits, and kernel read-back remain
  mandatory; the larger derived envelope prevents LLVM address-space failures
  on high-memory hosts without permitting uncapped builds.

### Fixed

- Restricted the hour-long required CI certification to pushes on `main`,
  eliminating the duplicate full run previously triggered for every pull
  request targeting `main`.
- Release tags now fail closed unless their exact commit already has a
  successful authoritative `main` CI run. The release workflow reuses that
  attestation and the exact portable compiler artifact retained by that run
  instead of repeating the hour-long certification. The compiler artifact is
  commit-, tree-, baseline-, size-, mode-, and SHA-256-verified before use,
  and a contained local dry-run mode exercises real packaging and checksum
  verification without signing, tagging, uploading, or requiring GitHub auth.
- Pinned RPM post-processing to one CPU inside the verified auxiliary-tool
  environment so host RPM macros cannot exceed the 24-task containment ceiling.
- Removed the redundant background and directory-wrapper shells when release
  package formatting is configured for one job, preserving task headroom for
  serial AppImage and RPM internals under the same hard ceiling.
- Measured CPU validation microbenchmarks with current-thread CPU time so
  hosted-runner descheduling cannot create false performance failures. A
  shared paired-median reducer now preserves each adjacent candidate/control
  sample instead of combining unrelated medians. A required static contract
  covers every benchmark script; their five warmups, 30 samples, iteration
  counts, baselines, and hard five-percent ceilings remain unchanged.
- Included the validated canonical compatibility manifest beside `bin/seen`
  in Linux release archives and derived installers, restoring fail-closed
  packaged `check`, `compile`, and `pkg prebuild` behavior.
- Contained the complete release build, verification, signing, and upload
  process tree under current-memory-derived aggregate limits with zero swap,
  serial package/compiler/optimizer workers, and an explicit no-fork compiler
  mode. Packaged smoke failures now retain and print bounded project-local
  diagnostics instead of discarding the failing command output.
- Paired frozen bootstrap compilers with a hash-pinned package-client source
  snapshot from the same Seen version. Release transitions build that helper
  inside the verified scope, while fresh candidates retain the live helper;
  compiler/sidecar version mismatches still fail closed.
- Hosted clean-checkout certification now provisions a coherent pinned LLVM 20
  toolchain with matching sanitizer and profile runtimes, Vulkan linker input,
  and a symbol-audited loader bridge for the legacy frozen compiler's unused
  SDL3 dependency. Linux compiler links use
  `--as-needed`, preventing rebuilt CPU-only and release compilers from
  retaining unused SDL3 or Vulkan runtime dependencies, and bootstrap startup
  failures now expose bounded diagnostics. Toolchain and prebuild checks reject
  LLVM versions older than 19 and probe Seen's GEP no-wrap IR dialect plus a
  combined coverage/UBSan link before a long bootstrap begins.
- Provisioned the hosted Linux CI runner with the required Bubblewrap
  isolation and ripgrep search tools before executing the fail-closed required
  gate. On Ubuntu 24.04, a noninteractive runner-only administrative step loads
  Ubuntu's path-scoped `userns` AppArmor permission for `/usr/bin/bwrap` and
  read-back verifies a real bind mapping without disabling the global
  namespace restriction. The kernel scope also enables and reads back
  `memory.oom.group=1` directly instead of depending on a systemd-version-
  specific `OOMPolicy`, preserving group-wide OOM enforcement. Clean hosted
  certification therefore uses the same enforced contracts as a local clean
  checkout.
- Increased all required ratio-microbenchmark work to 1,000 operations per
  measured sample while retaining every measured baseline, 30-sample count,
  and hard five-percent ceiling, preventing hosted scheduler noise from
  producing false regressions. Leak/soak measurements also retain each
  candidate's adjacent control pairing when reducing samples, so transient
  runner frequency changes cannot combine unrelated medians.
- Made bytecode coverage measurement resolve source lines through
  `Instruction.positions` when available and the legacy `starts_line` value
  otherwise, so required coverage gates produce the same thresholds on the
  supported Python 3.10 hosted runner and newer local Python versions.
- Preserved manifest-scoped project declaration visibility across large
  forked and `--no-fork` semantic passes, including cross-module constant type
  inference, deterministic ambiguity diagnostics, package isolation, and
  ordinary function parameters named `r`.
- Kept large self-hosted compiler graphs inside the verified memory scope by
  isolating full semantic AST lifetimes and retaining cross-module declaration
  metadata only in its canonical indexed registry instead of rebuilding
  redundant quadratic pipe-string copies.
- Kept Wine-backed atomic I/O verification within the bounded task scope by
  suppressing unrelated Wine service helpers and waiting for server cleanup.

## [0.10.1] - 2026-07-26

### Changed

- Bumped the shipped Seen compiler, workspace, CLI, LSP, version-coupled package client, release documentation and tests, and benchmark baseline metadata to `0.10.1`.

### Fixed

- Fixed generic `Result` pointer-payload lowering so erased integer handles are reified to pointers before use, preventing invalid LLVM IR and compiler crashes during full project builds.

## [0.10.0] - 2026-07-16

### Added

- Added the version-coupled `seen-pkg` client behind `seen pkg`, with commands for dependency editing, resolution, fetching, updates, graph inspection, auditing, and source archive creation.
- Added standards-compliant `Seen.toml` parsing and deterministic transitive dependency resolution for exact, caret, tilde, and bounded comparator requirements, including cycles, diamonds, prerelease rules, yanks, security quarantine, and conflict diagnostics.
- Added enforceable `Seen.lock` version 2 graphs with canonical root edges, all reachable package nodes, exact versions and archive digests, signed target paths and metadata versions, transitive edges, package capability requests, and root grants.
- Added `--locked`, `--offline`, and `--frozen` package-resolution modes to `seen pkg fetch` and to automatic dependency preparation in `seen compile`, `seen check`, and `seen run`.
- Added the package-registry v1 contract, schemas, executable fixtures, API model, threat model, namespace rules, archive policy, signing policy, and deterministic resolver behavior shared by clients and future registry services.
- Added a signed-metadata client with canonical JSON and Ed25519 verification, threshold and role checks, rollback/freeze protection, expiry enforcement, and exact target binding.
- Added bounded HTTPS downloads, immutable content-addressed package storage, project-local read-only package views, and a two-pass archive extractor that rejects unsafe paths, links, devices, native binaries, lifecycle scripts, archive mutation, and resource-limit violations.
- Added package capability consent through dependency-edge `allow` declarations and root `[package-grants]`, checked for direct and transitive dependencies before package download, build, or lockfile update.
- Added an exact, argument-preserving structured-request launch API used to invoke the release-matched package client without a command shell or caller-managed temporary file.

### Changed

- Bumped the shipped Seen compiler, workspace, CLI, LSP, release documentation, and benchmark baseline metadata to `0.10.0`, and bumped `seen_std` to `0.2.0` for its new process APIs.
- Renamed the standard-library module/ABI snapshot from `seen_std/Seen.lock` to `seen_std/Seen.modules.lock`, keeping it distinct from project dependency locks.
- Changed package imports to resolve through an authoritative project-local package map produced only after the complete dependency graph, signed metadata, archive digests, and package views verify.
- Changed release packaging to ship the package client beside the matching Seen compiler and reject client/compiler version mismatches.
- Kept the planned development and production registry origins fail-closed: Seen 0.10.0 does not embed an official trust root or claim that either hosted service is deployed.

### Security

- Package identities, aliases, registry origins, semantic versions, target paths, lockfiles, and metadata are validated canonically and rejected instead of being normalized or repaired.
- Package metadata and blobs are accepted only when their signatures, version chain, target identity, lengths, and SHA-256 digests match the configured out-of-band trust root.
- Capability declarations are explicit consent and policy signals, not an operating-system sandbox; packages using FFI, unsafe operations, native linking, or similar capabilities still require appropriate review.
- Hosted authentication, private-package access, publishing, yanking, and reporting remain inactive until the registry service and Aether authentication integration are available.

### Fixed

- Reconciled the release history so the immutable `v0.9.5` release is an ancestor of `main` before the 0.10.0 release line.
- Hardened rebuild and package verification paths so the exact clean source tree, package contracts, client binaries, compiler/client version coupling, release payloads, and package import maps are checked before publication.
- Prevented hosted archives from shadowing the authoritative package map, bound extracted cache inventories back to the verified archive bytes, and made strict manifest v1 reject fields or dependency shapes outside the published contract.
- Made trusted-metadata refreshes crash-safe and cross-process serialized, and limited release checksums/uploads to artifacts freshly produced for the exact release version.

## [0.9.5] - 2026-07-13

### Changed

- Made Linux platform Vulkan shim exports weak so engines can provide strong Vulkan implementations while still consuming individual standard-library fallbacks such as RGBA8 image readback.
- Bumped the shipped Seen compiler metadata to `0.9.5` and `seen_std` to `0.1.3`.

### Fixed

- Fixed duplicate Vulkan symbol failures when applications combine `platform.linux.vulkan` with an engine-owned Vulkan runtime.
- Fixed Windows payload manifests so host-generated Linux runtime objects cannot invalidate otherwise reusable Windows compiler artifacts.
- Fixed Windows object-cache publication races and included backend optimization settings in cache identities.

## [0.9.4] - 2026-07-13

### Changed

- Changed Vulkan RGBA8 image readback to the caller-provided `vk_read_image_rgba8_into` buffer API, avoiding unsupported generic byte-array object emission while retaining bounds checks and canonical RGBA output.
- Bumped the shipped Seen compiler metadata to `0.9.4` and `seen_std` to `0.1.2`.

### Fixed

- Fixed full native object emission for programs that import the Vulkan readback wrapper.

## [0.9.3] - 2026-07-13

### Added

- Added bounded Vulkan RGBA8 image readback through the Linux platform shim, including transfer-buffer allocation, layout restoration, BGRA conversion, and optional vertical flipping for deterministic compositor-independent captures.
- Added a typed `vk_read_image_rgba8` Seen wrapper returning canonical RGBA bytes through `Result<Array<UInt8>, String>`.

### Changed

- Bumped the shipped Seen compiler, workspace, CLI, LSP, documentation, release tests, and benchmark metadata to `0.9.3`.
- Bumped the `seen_std` package version to `0.1.1` for the Vulkan readback API addition.

### Fixed

- Fixed the prepared specialized-method lowering wrapper to forward argument registers through the current specialization ABI, restoring full self-hosted rebuild compatibility.

## [0.9.2] - 2026-06-12

### Added+

- Added focused trainer-blocker regression coverage for project self-imports, byte-range file I/O, `String.fromCharCode`, string equality, single-evaluation method arguments, global function dispatch, conditional method calls, nested arrays, class-array returns, JSON parsing, and GPU shader artifact emission.

### Fixed

- Fixed project self-import resolution so project-qualified imports from tests and companion modules resolve against both stripped and package-qualified `src/` layouts.
- Fixed stdlib import resolution from stdlib sources so canonical root imports are preferred over invalid relative fallbacks.
- Fixed installed compiler runtime-source discovery and runtime cache signatures so compilers launched from outside the source checkout still find the repo runtime and stdlib through the resolved compiler root.
- Fixed the `io.stdio` byte-read helper name collision with file I/O by using the stdin-specific `readStdinBytes` entrypoint.
- Fixed method-call lowering so arguments are not evaluated speculatively for unrelated user methods, preserving single evaluation for side-effecting call arguments.
- Fixed unqualified global function calls inside class methods so they no longer rewrite to implicit receiver method calls when a same-named method exists.
- Fixed nullable and `Option<T>` receiver handling for suffix-`?` types, including `isSome`/`isNone` inference and explicit `Some`/`None` return preservation.
- Fixed `JsonValue.get` and `getAt` return typing so JSON parser optional values route through the `Option<JsonValue>` method path instead of nullable erasure paths.
- Fixed implicit `Option<T>` storage coercion so scalar nullable-like names are not misclassified as boxed option targets.

## [0.9.1] - 2026-05-25

### Changed

- Bumped the shipped Seen compiler, workspace, CLI, LSP, and release metadata version to `0.9.1`.

### Fixed

- Hardened Pass 2b optimizer/object failure reporting so large builds record the failing subprocess stage and exit status before printing the module log tail.

## [0.9.0]

### Added

- Added runtime memory-budget tracking and fallible allocation ABI entrypoints, including `SEEN_MEMORY_LIMIT_BYTES`, used/peak/failure counters, and `seen_try_*` allocation helpers.
- Added `memory.allocation` stdlib APIs with `AllocError`, `MemoryStats`, `setMemoryLimitBytes`, `memoryStats`, and `ensureAllocationBudget`.
- Added a StringBuilder-backed IR file emission path so compiler modules can write generated LLVM IR without first flattening the whole module into one `String`.
- Added a focused memory allocation contract smoke test covering allocation budgets, `StringBuilder.try*` APIs, and direct builder file output.
- Added runtime/libm-backed stdlib math wrappers for trig, inverse trig, exponential/logarithmic, rounding, modulo, cbrt, hypot, and hyperbolic functions.
- Added build-performance telemetry with `SEEN_TRACE_BUILD=<path>` JSONL output, `SEEN_BUILD_TRACE=<path>` compatibility aliasing, terminal timing summaries, and `scripts/build_perf_gate.sh` baseline/compare support.
- Added tiered guarded rebuild modes: `scripts/safe_rebuild.sh --tier quick`, `--tier verify`, and `--tier full`, with no-argument behavior remaining the full cold verification path.
- Added canonical `scripts/perf_gate.sh` schema-v2 performance gates for build, stdlib, runtime, release-LTO, and package suites, while keeping `scripts/build_perf_gate.sh` as a build-suite compatibility wrapper.
- Added capped Seen benchmark gate fixtures for collections, StringBuilder/JSON, math/sort, runtime allocation, runtime SIMD, and release-LTO behavior.
- Added `seen compile --emit-module-ir-dir <path>` and `--stop-after-ir` so packaging and cross-build tools can request per-module IR without scraping global `/tmp` artifacts.
- Added byte-backed `ByteArray`/`ByteBuffer` runtime storage plus primitive buffer APIs for integer and floating-point data paths.
- Added public collection algorithm helpers for integer binary search, lower/upper bounds, stable and unstable sort, radix sort, and integer priority queues.
- Added reserve/capacity APIs for byte and primitive buffers so binary, parser, and numeric hot paths can grow storage once and reuse it.
- Added floating-point binary search, lower/upper bounds, stable/unstable sort, and priority queue helpers for `Array<Float>` workloads.
- Added integer bit-operation helpers for popcount, leading/trailing zero counts, rotate-left/right, and byte-swap operations.
- Added first-class `linux-riscv64` cross-target plumbing with RV64GC Linux GNU defaults, compile-time target predicates, RISC-V runtime feature reporting, and QEMU user/full-system verification helpers.

### Changed

- Compiler Pass 2 now uses `generateSingleToFile` for module IR emission, reducing peak memory by avoiding the extra full-module `writeText` string.
- Multi-module compiler IR generation and optimizer fanout now use bounded worker counts by default instead of unbounded fork/background job fanout.
- Registry cache hashing now folds module hashes incrementally instead of building a whole-project concatenated signature string.
- Full merged release LTO remains the default `--release` performance path, with `--no-merged-release-lto` available for lower-memory release builds.
- `scripts/safe_rebuild.sh` exports a tracked allocation budget derived from the capped compiler VM limit during low-memory rebuilds.
- Reworked source `Vec<T>` to use the compiler/runtime contiguous layout with O(1) random access and linear `toArray`.
- Routed `repeat` and `join` through `StringBuilder`, and made JSON string/number parsing avoid the largest repeated substring and concatenation paths.
- Replaced runtime `Vec<Int>` and `Vec<Float>` last-pivot quicksort with median-of-three partitioning, insertion sort for small ranges, and bounded tail recursion.
- Reworked `Map<K,V>` compatibility paths so compiled Map constructors and methods lower to indexed HashMap runtime tables, while the runtime `Map` table preserves insertion-order iteration with an open-addressed index.
- Reworked runtime `BTreeMap` variants and the source fallback as sorted contiguous tables with binary-search lookup/removal while preserving deterministic key/value iteration order.
- Moved compiler cache signatures to cache-v4 keys using stable module identities, declaration-level project hashes, module body hashes, toolchain versions, target/profile/LTO/sanitizer/PIC/PGO flags, and runtime payload signatures.
- Rebuild scripts now derive `SEEN_JOBS` and `SEEN_OPT_JOBS` from capped memory and CPU count, while the compiler also honors explicit `--jobs`, `--opt-jobs`, `SEEN_JOBS`, and `SEEN_OPT_JOBS`.
- Release packaging reuses hashed Linux payload staging, builds optional Linux package formats with bounded parallel jobs, and validates Windows `seen.exe` reuse through version, binary, payload, and toolchain manifests.
- Release upload now requires a recent full-rebuild verification stamp from `scripts/safe_rebuild.sh --tier full` before artifacts can be uploaded, unless explicitly overridden for emergency local testing.
- Quick and verify rebuild tiers now defer frozen-bootstrap preflight and source-overlay creation until a frozen fallback is actually selected, and cache smoke compile artifacts by compiler, fixture, runtime, stdlib, flags, and target signature while still running the smoke binary.
- Compiler build traces now use millisecond timestamps, cached trace-path lookup, escaped JSON fields, release-LTO mode events, and a merged release-LTO object cache so warm release builds preserve default merged LTO instead of silently falling back.
- `seen compile` now prints bounded, human-readable phase progress for module discovery, declaration scanning, IR generation, optimizer/object emission, linking, and IR-only exits; `--verbose` keeps full per-module detail and expanded warning diagnostics.
- Windows cross-builds now reuse signature-keyed IR, transformed object, and runtime caches without clearing global compiler caches, while Linux and Windows package builders reuse manifest-checked package artifacts.
- Cache-v4 module object keys now include the active compiler binary hash, so warm builds reject stale objects after compiler codegen/layout changes instead of reusing incompatible cached output.
- Generic source `HashMap`/`HashSet` fallback hashing now derives hashes from key content instead of a constant fallback, and `containsKey`/`getOrDefault` avoid constructing `Option` results.
- Source `HashMap` fallback buckets now use contiguous key/value/hash/state tables instead of `Vec<Option<Entry>>` wrapper buckets, with tombstone-aware O(1) probing, and runtime-backed map imports no longer emit duplicate source-method symbols.
- Generic collection factory inference now preserves concrete types such as `HashMap<String, Int>.withCapacity(...)`, so string-key maps lower to the correct runtime ABI even without an explicit variable annotation.
- `HashSet` constructors now work as static constructors, and `StringHashSet` provides a dedicated string-key set backed by the runtime string hash table.
- The compiler now interns hot registry/cache strings behind stable symbol IDs, reducing repeated string comparisons while preserving user-facing names in diagnostics and generated output.
- Compiler registry emission now keeps cross-module declares/constants in indexed arrays and uses symbol-ID sets for duplicate checks, while local field lookup caches compare interned IDs instead of full strings.
- Core source containers now expose fallible capacity and mutation APIs for `Vec`, map/set fallbacks, `StdString`, and `StringBuffer`, with existing infallible methods routing through budget-checked paths.
- `HashMap`, `Map`, `StringHashMap`, and `BTreeMap` now expose direct-value lookup and removal fast paths such as `getUnchecked`, `removeOrDefault`, and `removeUnchecked` for hot paths that do not need boxed `Option` results.
- String prefix/suffix/search/count/split/replace helpers now scan bytes directly and append unchanged segments instead of allocating a substring at every candidate position.
- String prefix, suffix, contains, `indexOf`, and `lastIndexOf` now route through runtime byte-search fast paths with single-byte `memchr` handling.
- Primitive `Int32Buffer`, `Int64Buffer`, `Float32Buffer`, and `Float64Buffer` now use compact runtime-backed storage instead of widening every element through generic arrays.
- `StringBuilder.toString()` now flattens builder parts through a one-pass runtime helper, keeping large source-built strings linear instead of recursive concatenation.
- `JsonBuilder` now stores output in a `StringBuilder` internally, avoiding repeated whole-buffer concatenation during incremental JSON construction.
- JSON numeric parsing now uses a runtime range parser so large numbers no longer need an intermediate whole-number substring before conversion.
- `round`, `copysign`, `asinh`, `acosh`, and `atanh` now route through runtime/libm-backed wrappers, and integer `gcd` uses native modulo arithmetic.
- Integer unstable sort now uses introsort with a heapsort fallback, and integer radix sort preserves signed ordering without falling back to comparison sort for negative values.
- WASM export/function ordering now uses quicksort with insertion sort for small partitions instead of bubble sort.
- E-graph insertion now uses hash-consing buckets, and class-node lookup uses rebuilt per-class indexes after merges.
- E-graph rebuild now hashes flattened child storage directly and tracks active class counts incrementally, avoiding repeated child-array allocation and full-class scans.
- SIMD runtime reductions now use AVX2 or NEON paths for sum, dot, min/max, and prefix workloads where available, while scalar fallbacks remain explicit on unsupported targets.
- Native SIMD vector expressions remain value-lowered without heap temporaries, and the runtime now exposes non-allocating `*_into` entrypoints for handle-compatible SIMD operations that can provide caller-owned storage.
- `simd.simd_math` array helpers now operate on Seen's `Array<Float>` double storage instead of treating arrays as raw float buffers.
- Architecture optimization now derives target features and preferred vector width from the target string instead of assuming an AVX2 desktop CPU.
- Benchmark gates now prefer the stable verified compiler by default, preserve warm caches unless explicitly asked for cold-cache measurement, and derive memory caps for production benchmark runs.
- Compiler-generated class, enum, array, coroutine, serialization, and repair-script allocation IR now uses checked Seen allocation wrappers instead of direct host allocator calls.
- Benchmark documentation now points to `scripts/perf_gate.sh` and clearly separates maintained 0.9.0 gates from legacy benchmark migration material.
- Compiler ML JSON output helpers now assemble arrays and objects with `StringBuilder` instead of recursive whole-string concatenation.
- Compiler pipe-delimited metadata probes now compare candidate entries in place instead of allocating substrings for each lookup.
- Bumped the shipped Seen compiler, workspace, CLI, LSP, and packaging metadata version to `0.9.0`.
- Refreshed public docs, API references, README, LSP completions, multilingual keyword TOMLs, and VS Code extension metadata for the 0.9.0 target, memory, collection, and performance surfaces.

### Fixed

- Replaced several core runtime allocation hot spots in arrays, StringBuilder, aligned growth, and pool allocation with budget-aware allocation helpers and explicit allocation-failure diagnostics.
- Routed runtime HashMap constructor and growth allocations through the budget-aware allocator so map-heavy workloads respect Seen memory limits instead of bypassing accounting.
- Routed runtime file/path, process command, environment, `split`, and `trim` helper allocations through budget-aware allocation helpers.
- Routed runtime `Vec`, binary byte-buffer, array clone, and JSON builder allocation/growth paths through budget-aware allocation helpers.
- Routed runtime SIMD helper allocations and arena, stack-region, and pool-region constructors through budget-aware allocation helpers.
- Routed runtime linked-list, thread, mapped-region, synchronization, parallel-for, atomic queue/stack, SmallVec, JSON decode, and bootstrap memory helpers through budget-aware allocation paths.
- Routed the standalone region and pinning runtimes, including mmap-backed GPU/CXL regions, through the shared Seen allocation budget counters.
- Routed hot-reload state/module helpers and TEE string/attestation helper allocations through budget-aware allocation paths.
- Routed runtime header inline string helpers and NUMA allocation helpers through checked/budget-aware allocation paths.
- Routed GPU runtime host-side device enumeration, shader loading, pipeline, and descriptor helper allocations through budget-aware allocation paths.
- Routed Windows runtime thread-wrapper allocations through the Seen allocation budget instead of raw host allocation.
- Routed Linux Vulkan platform shim transient arrays through checked allocation helpers with optional Seen memory-budget accounting when linked with the runtime.
- Routed Darwin platform CoreAudio stream allocation through checked allocation helpers with optional Seen memory-budget accounting when linked with the runtime.
- Avoided extra transient string allocation in `StringBuilder.appendLine` and rewrote `split` to accumulate through `StringBuilder` instead of per-character string concatenation.
- Removed per-byte substring allocation from string hash loops used by `hash.mod` and `StringHashMap`.
- Kept collection string hashing on byte scans and removed the remaining per-byte modulo from source `StringHashMap` hashing.
- Reworked string JSON, URL, and HTML escaping helpers to use `StringBuilder` segment appends instead of repeated whole-result concatenation.
- Reworked JSON string escaping, compact serialization, pretty serialization, and indentation helpers to assemble output with `StringBuilder` instead of repeated whole-result concatenation.
- Reworked buffered I/O string assembly paths to use `StringBuilder` and explicit returns, avoiding byte-by-byte whole-string concatenation in line reads and flushes.
- Reworked compiler LLVM string-constant escaping to append unchanged segments with `StringBuilder` instead of growing the escaped string one byte at a time.
- Reworked compiler LLVM string utility cleanup and escaping helpers to use segment-based `StringBuilder` output instead of repeated substring concatenation.
- Fixed legacy `Map<String, String>` lowering so `get`/`getOrDefault` preserve full SeenString values instead of falling through bootstrap fallback layouts.
- Made legacy runtime `Map_*` symbols weak so imported source `collections.map` fallback methods can coexist with runtime compatibility helpers.
- Removed stray debug output from `StringBuilder.mergeAdjacent`.
- Fixed dead-code false positives for values and imports used only as method-call or member-access receivers.
- Fixed collection handle lowering for map `keys`/`values` and `Vec.toArray` so pointer-returning runtime helpers are cast back to Seen handles before storage.
- Registered default-argument metadata during declaration scanning and diagnosed explicit imported/local function name collisions before IR emission.
- Fixed `seen run` option parsing so `--aot`, `--no-cache`, `--verbose`, and `--language` work in any order around the input path.
- Fixed build-performance gate cache counters so module-level `cached=`/`uncached=` trace details are included alongside explicit cache hit/miss events.
- Runtime object reuse now records full build signatures instead of relying only on source timestamps, so incompatible runtime objects are rebuilt with a diagnostic trace event.
- Quick/verify smoke cleanup now preserves `.seen_cache`, `/tmp/seen_ir_cache`, and `/tmp/seen_thinlto_cache`, leaving broad cache removal to full-tier cold verification or explicit `--clean-cache`.
- `memory_guard.sh` now writes machine-readable peak-memory metrics for successful guarded commands, and rebuild trace details include guard state/status and peak RSS.
- Runtime object cache entries are now signature-keyed under `target/seen-build/runtime-objects/`, preventing compiler builds and smoke builds with different runtime flags from invalidating each other.
- Fixed implicit assignment of `T` values into `Option<T>`/nullable storage so field and local initializers construct `Some<T>` wrappers, with specialized payload layout for String, Bool, Float, and boxed/class values.
- Fixed self-hosted quick rebuild failures by removing whole-module IR flattening from late declaration checks, eliminating repeated dead-code name-match string concatenation, and replacing the bounded optimizer `jobs -p` throttle with portable batched waits.
- Fixed Windows installer packaging so unmanifested or stale `target-windows/seen.exe` reuse fails before staging, while `build_windows_installer.sh --force-compile` rebuilds the Windows compiler and writes the validated reuse manifest.
- Fixed fixed-width `Float64` compiler type mapping, primitive classification, and `sizeof` handling so it follows the same double-width ABI as `Float`.
- Suppressed redundant internal `Unit` layout fallback noise during compiler IR generation and reformatted remaining codegen fallback warnings as user-readable warning lines.
- Fixed class method calls whose names match string helper methods, such as `this.indexOf(name)`, so they dispatch to the class method instead of emitting invalid string-helper IR.
- Fixed `Vec.toArray()` method-call lowering so pointer-returning runtime helpers are stored as arrays instead of being coerced through integer handles.
- Fixed `Vec.clear()` so it preserves allocated capacity for reuse instead of discarding the backing storage.
- Fixed string equality lowering so direct `String` function returns can be compared to string literals inside casts without invalid LLVM IR, while mismatched string/non-string comparisons now stop with a Seen diagnostic.
- Fixed generic `Result` payload lowering for string and boolean values so fallible APIs can be unwrapped inside expressions without invalid LLVM IR or runtime ABI corruption.
- Fixed the HeartOn facade clean-baseline compile regression where cross-module `String` and `Void` expression lowering could emit invalid LLVM IR, including `assertEq(void 0, ...)` calls and integer-handle stores into `SeenString` slots.
- Fixed class-like struct literal arguments so methods receive the expected Seen handle ABI even when the literal layout is discovered across module boundaries.
- Fixed companion module discovery for manifest-backed projects so conventional sibling modules such as `greedy_data.seen` are still compiled when the manifest omits them.
- Fixed unresolved struct literals so missing class imports are reported as Seen diagnostics before LLVM IR generation instead of reaching unknown-layout method calls.
- Fixed the stdlib environment module to expose the documented `remove(name)` helper as an alias for `removeEnv(name)`.
- Filled in missing stdlib file helpers for `size`, `hash`, `writeLines`, and parent-directory creation.
- Fixed the root workspace manifest so unrelated repo-local fixtures no longer inherit an absolute external project build entry.
- Fixed guarded rebuild failure watching so stale log contents cannot abort a fresh build before the guarded command rewrites its log.

## [0.8.3] - 2026-05-15

### Added

- Added conservative frontend dead-code warnings for unreachable statements, unused locals, unused parameters, unused import symbols, unused private top-level functions, and unused whole-module imports.
- Added LSP/editor diagnostic conversion coverage for Seen warning codes so dead-code warnings surface as warnings instead of errors.
- Added module namespace import aliases such as `import codegen.ir_call_driver as calls`, including alias-qualified resolution for functions, types, enums, and static-style references without injecting unqualified names.
- Added VS Code import-block folding for contiguous top-level `import`, `use`, and `pub import` lines.
- Added focused parser, compiler, and extension coverage for dead-code warnings, module alias imports, and import folding.
- Added focused stdlib coverage for `VecDeque`, `IntVecDeque`, and `BitSet` behavior around wraparound, growth, clearing, and word-boundary bit operations.
- Added focused compiler cache coverage for struct registry, function return, field index, IR field index, and chained-path type cache behavior.
- Added focused compiler cache coverage for codegen type-info struct lookup, Seen field type lookup, method return lookup, and bool-suffix method inference.
- Added focused compiler coverage for module import graph indexing and duplicate edge handling.
- Added facade `component` functions with compiler-visible metadata plus component-local `state`, `computed`, and `uiEffect` constructs.
- Added named function arguments, callback block arguments, and trailing/named slot block parsing for declarative Seen APIs.
- Added first-class UI callback block lowering through the existing generated-closure path and callback-aware frontend diagnostics.
- Added frontend diagnostics for missing and duplicate stable keys in dynamic facade UI children.
- Added focused compiler and VS Code extension coverage for facade component syntax, named arguments, slots, callbacks, local UI state, and stable key diagnostics.

### Changed

- Optimized source-only `VecDeque`, `IntVecDeque`, and `BitSet` containers while preserving their public APIs.
- Enabled source-level compiler registry lookup caches for repeated struct, function return, field index, IR field index, and chained-path type lookups while preserving existing lookup semantics.
- Enabled remaining internal codegen type lookup caches with bounded reset behavior and stale-registry guards.
- Optimized compiler module path resolution and import-cycle detection with bounded realpath caching and indexed import graph edges instead of pipe-delimited edge strings.
- Extended AST layout metadata, frontend validation, codegen statement/expression dispatch, LSP completions/hover/symbols, and VS Code grammar/snippets for facade declarative UI syntax.
- Bumped the shipped Seen compiler version to `0.8.3`.

### Fixed

- Fixed bootstrap import discovery for newly split compiler helper modules so `bootstrap.dead_code` is compiled before `bootstrap.frontend` indexes dead-code warning arrays, preventing invalid LLVM IR during guarded compiler rebuilds.
- Reworked the dead-code warning regression fixture to exercise the analyzer directly, keeping warning coverage while avoiding the old oversized integration path.
- Fixed release package builders so DEB metadata reports a real installed size, RPM builds keep temporary/database state inside the build directory, AppImage builds can run offline with a supplied runtime and validate without FUSE, and the Linux-built Windows NSIS installer skips absent optional LLVM payloads without warnings.

## [0.8.2] - 2026-05-12

### Added

- Added focused regression coverage for prebuilt artifact `String` helper ABI preservation, `[build].modules` cross-module struct-argument calls, concurrent package prebuild temp-file isolation, and class values returned through Array-backed helper methods.

### Changed

- Documented the refactored LLVM codegen facade, shared state, lowering-driver boundaries, and prebuilt artifact declaration/object split for future compiler work.
- Clarified project configuration docs so `modules` under `[build]` is documented alongside `[project].modules`.

### Fixed

- Fixed prebuilt artifact dependency declaration seeding so linked dependency helpers that return `String` keep their `%SeenString` ABI even when the consumer calls them without an explicit source import.
- Fixed manifest module discovery so `modules` listed under `[build]` are included in the compilation graph, preserving cross-module struct layouts for method calls that pass struct literals.
- Fixed compiler package-build temp paths so concurrent `seen pkg prebuild` invocations no longer overwrite each other's module IR, optimization status, logs, or object files.
- Fixed method dispatch for user-defined `get` methods on class receivers so they no longer get mistaken for failed collection lookups, preserving class handles returned from Array-backed helper methods.

## [0.8.1] - 2026-05-12

### Fixed

#### Release packaging and CPU portability
- Fixed the Linux release rebuild path so portable `linux-x64` packages can be produced and verified against an explicit `x86-64` CPU baseline instead of inheriting AVX-512 instructions from the build host.
- Made the Windows cross-build helper use a serial, no-cache, portable IR generation path by default and lower transformed Windows IR through Clang's COFF object backend so release packages can be rebuilt from the current compiler on AVX-512 hosts.
- Fixed the Windows ABI transformer so struct parameters rewritten to `byval` pointers are materialized back into local aggregate values before the function body uses them.
- Fixed Windows COFF weak-symbol handling for runtime helpers and compiler package constants so cross-built compiler binaries link cleanly under MinGW.
- Pruned transient standard-library `*.tmp.*` files from Linux and Windows release staging so generated packages contain only intentional sources and metadata.
- Extended release artifact verification to require the packaged compiler to expose `seen pkg prebuild` and successfully emit both `objects.tsv` and `interface.index.tsv`, catching stale package-command surfaces before upload.
- Hardened low-memory rebuild recovery by repairing stale builder IR call-shape, void-parameter, and aggregate-return mismatches before LLVM verification.
- Fixed prebuilt package interface import resolution so artifact sources can resolve their own package-qualified sibling imports, preserving dependency class layouts for downstream `String` field access.
- Fixed prebuilt package object-manifest declaration discovery so `String`-returning helpers built into an artifact but omitted from the public interface module list keep their ABI when consumed downstream.
- Made prebuilt object manifests portable by recording project-relative source paths instead of build-machine absolute paths.
- Added shipped compiler support for `seen --version` / `seen -v` and `seen --help` / `seen -h`, and made legacy source-wrapper commands fail with explicit unsupported-command diagnostics.
- Fixed recovered compiler source reads in `seen check` by resolving real input paths more defensively and falling back to a shell-quoted read when the bootstrap runtime read path returns empty content.
- Updated compiler database output, CLI docs, known-limitations docs, and VS Code command labels so editor tooling follows the shipped `seen compile` command surface.
- Revalidated the package/hot-module workflow with the fixed compiler: package dependencies remain declaration-only during consumption, prebuilt objects link correctly, and shared module exports keep the expected ABI symbols.

## [0.8.0] - 2026-05-10

### Added

#### Language, imports, and package workflows
- Added standalone `/// ... ///` block comments as first-class Seen syntax, including compiler raw-scanner masking so fake imports, declarations, braces, and diagnostics inside comment bodies do not affect parsing, import discovery, package visibility checks, runtime-memory discovery, or interface indexing.
- Added array and literal-set membership lowering with `in`, including string and integer membership checks.
- Added `seen pkg prebuild` artifact support with PIC objects, `objects.tsv`, and `interface.index.tsv` so package dependencies can be consumed as declaration/interface artifacts while linking their prebuilt objects and skipping duplicate dependency codegen.
- Added package-root imports from manifest modules without requiring `src/mod.seen`, while keeping explicit package source imports available.
- Added package-private visibility diagnostics for outside-package imports of non-public declarations.
- Added shared-module and hot-reload workflows around `@export`, object manifests, PIC object emission, and inline string casts.
- Added cyclic import diagnostics that report clear cycle paths before compilation proceeds.

#### Bootstrap and validation guardrails
- Added strict prebuild gates through `scripts/seen_prebuild_gates.sh`, including compiler module seeding/import checks, import-cycle scans, codegen ABI-boundary checks, LLVM call-shape verification, aggregate ABI risk checks, and self-hosted ABI smoke coverage.
- Added focused Stage2 IR recovery pattern tests for undefined local register operands, aggregate/scalar mismatches, stale generator layout indices, malformed pointer/scalar stores, raw diagnostic text leaks, and float/double zero literal call operands.
- Added safer Stage2/Stage3 rebuild progress reporting, fail-fast behavior, explicit first-failure logs, recovery source directory control, and guarded recovery paths that avoid relying on stale live `/tmp` IR snapshots.

### Changed

#### LLVM codegen architecture
- Completed the LLVM generator facade split: `compiler_seen/src/codegen/llvm_ir_gen.seen` is now a thin public facade, with lowering moved into focused state-based drivers for modules, functions, statements, expressions, method calls, regular calls, low-level calls, binary expressions, member/index access, loops, `when`, unary, variables, struct literals, and package/interface support.
- Kept `LLVMIRGenerator` and `overrideTargetTriple` as the stable public API while replacing recursive helper coupling with lowering-context/state bridge modules and avoiding helper imports of `codegen.llvm_ir_gen`.
- Split remaining touched LLVM helper files below the 500-line cap by moving binary operands, for-in statement orchestration, and for-in element emission into dedicated modules.
- Broadened bootstrap module seeding in `main_compiler.seen` for the extracted codegen drivers and package artifact helpers.

#### Tooling, docs, and editor support
- Updated packaging docs for prebuilt artifacts, object manifests, interface indexes, artifact dependency linking, and package-root imports.
- Updated VS Code syntax/snippet support for `///` block comments, `@export`, and shared-module compile workflows.
- Made rebuild output less quiet during long bootstrap stages by showing stage, module, object, and latest-artifact progress.

### Fixed

#### Codegen and bootstrap correctness
- Fixed while-condition lowering so loop predicates generate a real `i1` comparison and branch instead of reusing stale or integer-shaped condition values.
- Fixed Stage2/Stage3 malformed IR recovery for undefined register operands, aggregate loads/stores, `store ptr <integer>` cases, `%SeenString` pointer/handle coercions, raw diagnostic line leaks, and `float 0` / `double 0` call operands.
- Fixed object-manifest flows so `--emit-llvm` still emits objects when requested and package prebuild artifacts preserve package and `@export` symbols.
- Fixed PascalCase static `new` locals so class handles use the expected storage shape.
- Fixed package artifact interface codegen so artifact modules are declaration-only during consumption and their prebuilt objects are linked exactly once.
- Fixed `effect(Token)` capability syntax and imported capability propagation so wrong or missing capability tokens are diagnosed consistently.
- Fixed package/source import resolution for project-root runtime memory imports, manifest companion modules, whole-module package imports, and legacy whole-module imports.
- Fixed missing imported modules and cyclic imports so they fail early with actionable diagnostics instead of reaching later bootstrap/codegen failures.
- Fixed installed compiler language-data discovery with executable-relative search paths and an English keyword fallback, so packaged compilers can build package artifacts and large external projects outside the source checkout.
- Fixed synthetic parser-expression construction in loop lowering and added a guardrail so codegen-created AST nodes use initialized defaults instead of partially initialized aggregate literals.

## [0.7.2] - 2026-04-29

### Fixed

#### Release packaging
- Fixed Linux x64 release packaging so the default artifact is built and verified against a portable `x86-64` CPU baseline instead of inheriting native build-host ISA features.
- Added an explicit `linux-x64-v3` release artifact tier for optimized AVX2-class machines.
- Added release-package verification for CPU baseline metadata, AVX-512 instruction evidence in default x64 binaries, and packaged compiler check/compile smoke tests.
- Fixed tarball and Unix installer replacement of `bin/seen` so existing symlink destinations are not overwritten unexpectedly.

#### Bootstrap and codegen
- Fixed S2→S3 self-hosted bootstrap verification by resolving LSP class fields such as `LspError.data` with explicit known field indices and Seen types instead of falling back to the first struct field.
- Hardened known-struct field layout fallback so it only uses a known layout when the requested field has a valid resolved index, preventing invalid LLVM IR in optional field method calls.

## [0.7.1] - 2026-04-28

### Fixed

#### Codegen and runtime regressions
- Fixed `Float32` pointer dereference casts to `Int` so codegen emits a direct floating-point-to-integer conversion instead of invalid LLVM IR.
- Fixed `&&` and `||` lexing, type inference, and short-circuit planning, and fixed Bool-aware `&` / `|` lowering to emit type-correct `i1` operations with integer predicate coercion.
- Fixed no-value class method metadata so calls lower with the `void` ABI instead of as integer-returning calls.
- Fixed declaration scanning for self-hosted builds by avoiding method-body walks while collecting class method ABI metadata.
- Fixed fresh self-hosted compiler crashes by avoiding unsafe global memo-cache mutations in codegen type lookup, method-return inference, and chained-path inference helpers.
- Fixed implicit-`this` dotted receiver lookup for nested property method calls, preserving object receiver pointers through chained member access.
- Made the runtime timestamp-period fallback weak so native implementations can override it at link time.
- Fixed low-memory rebuild recovery so intermediate Polly IR side files are not counted as raw module IR, and serialized legacy frozen bootstrap child processes under the memory guard.
- Added focused regression coverage for the codegen/runtime fixes and the no-value method-call IR shape.

## [0.7.0] - 2026-04-28

### Added

#### LLVM IR generator SRP refactor
- Extracted ~90 new single-responsibility helper modules from the monolithic `llvm_ir_gen.seen`, covering all major codegen concerns: function entry/exit, method dispatch, member access, binary expressions, loop control-flow, async/await, string interpolation, type layout, struct/class/enum emission, and statement dispatch.
- Added `ir_function_lifecycle.seen`, `ir_function_prebody.seen`, `ir_function_state.seen`, `ir_function_param_meta.seen`, `ir_method_receiver.seen`, `ir_method_receiver_lookup_plan.seen`, `ir_method_finalize.seen`, `ir_binary_fold_plan.seen`, `ir_loop_context.seen`, `ir_stmt_scope.seen`, `ir_decl_items.seen`, `ir_decl_registry.seen`, `ir_decl_scan.seen`, `ir_type_header.seen`, `ir_struct_layout_build.seen`, `ir_class_type_layout.seen`, `ir_class_type_decorators.seen`, `ir_module_constants.seen`, `ir_module_emit.seen`, `ir_string_emit.seen`, `ir_when_expr_plan.seen`, `ir_when_pattern_gen.seen`, `ir_when_arm_gen.seen`, `ir_constructor_field_emit.seen`, `ir_call_runtime_plan.seen`, `ir_call_builtin_plan.seen`, `ir_call_constructors.seen`, `ir_async_await.seen`, `ir_async_registry.seen`, and many more.
- Added `scripts/memory_guard.sh` for memory-aware process management during bootstrap builds.

### Changed

#### LLVM IR generator internal architecture
- Function lowering now uses dedicated state-wrapping helpers (`ir_function_state`, `ir_function_prebody`, `ir_function_lifecycle`) for cleaner access to lowering options, entry setup, and exit cleanup.
- Method receiver resolution split into planning (`ir_method_receiver_lookup_plan`) and code generation (`ir_method_receiver_lookup_gen`) phases, with predicates moved to `ir_method_receiver_predicates.seen`.
- Binary expression emission split into planning (`ir_binary_plan`, `ir_binary_fold_plan`) and emit (`ir_binary_emit`) drivers; short-circuit evaluation extracted to `ir_binary_short_circuit.seen`.
- Loop context and control-flow extracted to `ir_loop_context.seen` and `ir_loop_plan.seen`.
- Declaration registration and scanning extracted to `ir_decl_scan.seen`, `ir_decl_registry.seen`, and `ir_decl_items.seen`.
- Module-level constant and emit logic extracted to `ir_module_constants.seen` and `ir_module_emit.seen`.
- Type header and layout building extracted to `ir_type_header.seen`, `ir_type_layout.seen`, `ir_struct_layout_build.seen`, and `ir_field_layout.seen`.
- Class method generation extracted to `ir_class_method_gen.seen`; class constructor and type decoration split into `ir_class_constructor_gen.seen`, `ir_class_type_decorators.seen`, and `ir_class_type_special.seen`.
- Enum constructor emission extracted to `ir_enum_ctor_gen.seen`.
- String collection and emission split across `ir_string_collect.seen`, `ir_string_emit.seen`, `ir_string_interp_gen.seen`, and `ir_string_interp_infer.seen`.
- `when` expression handling split into `ir_when_expr_plan.seen`, `ir_when_pattern_gen.seen`, `ir_when_arm_gen.seen`, and `ir_when_result_gen.seen`.
- Statement dead-store analysis extracted to `ir_stmt_dead_code.seen` and `ir_stmt_scope.seen`.
- `import-c` frontend split into `c_import_ast.seen`, `c_import_emit.seen`, `c_import_layout.seen`, `c_import_type_builtin.seen`, `c_import_type_map.seen`, `c_import_util.seen`, and `c_import_state.seen`.

#### Bootstrap and build system
- `safe_rebuild.sh` now uses `memory_guard.sh` for memory-capped subprocess execution during low-memory bootstrap recovery, with serialized opt execution and cleaner temp-state resets.

### Fixed

#### Validation, codegen, and manifest regressions
- Fixed validation regressions introduced during the IR refactor.
- Fixed post-manifest codegen regressions in package-aware builds.
- Fixed package source import resolution when using `src/` layout in `Seen.toml`.
- Fixed scanner memory usage during large file ingestion.
- Fixed manifest graph preflight not accounting for transitive package dependencies.
- Fixed legacy import visibility resolution for nested module paths.
- Fixed class method return type receiver inference.
- Fixed high-arity parameter handling in codegen for `i64` alias and `uint32` global initialization.
- Fixed nested `continue` in high-arity loop contexts.
- Fixed bool-to-int coercion return paths in codegen.
- Fixed class method receiver resolution for static method calls on class instances.
- Fixed typed store return semantics in the IR backend.
- Fixed `import-c` output to not emit bogus helper bindings for real system headers.

## [0.6.0] - 2026-04-14

### Added

#### Seen package registries and source packages
- Added `seen pkg fetch`, `seen pkg pack`, and `seen pkg publish` for installing, archiving, and publishing Seen source packages.
- Added package dependency support in `Seen.toml` via `[registries]` and `[dependencies]`, including exact-version registry dependencies and local path dependencies.
- Added static-registry support with package indexes under `index/<package>.toml`, source archives under `archives/<package>/<package>-<version>.seenpkg.tgz`, local package installs under `.seen/packages/`, and generated `Seen.lock` files for registry-backed projects.
- Added initial package-management docs covering project config, CLI usage, and static registry hosting, plus a local-registry smoke test for publish/fetch/compile flow.

### Changed

#### Project manifest and import resolution
- Build and check flows now prepare package dependencies automatically before compilation, and import resolution can now load modules from declared package dependencies.
- `seen init` now scaffolds package-aware manifests with a default Seen registry entry.
- Native linker dependencies are now documented and preferred under `[native.dependencies]`, while legacy `[dependencies]` entries with `system = true` remain supported for compatibility.

## [0.5.0] - 2026-04-14

### Added

#### `import-c` bindings and FFI layout support
- Added `seen import-c <header.h>` to generate Seen bindings directly from C headers.
- `import-c` now imports enum constants, typedef aliases, opaque handle aliases, named `struct` records as `@repr(C)` classes, named `union` records as `@union` classes, and function-pointer typedefs as typed Seen callback aliases.
- Added lowering for inline C arrays to Seen fixed-size array types like `T[N]`, synthesized carrier types for anonymous structs/unions, and ABI-correct bitfield storage with generated getter/setter helpers for validated 32-bit and 64-bit storage groups.
- Added focused regression coverage for `import-c` bootstrap availability, typedefs, unions, anonymous records, inline arrays, bitfields, real system headers (`string.h`, `stdio.h`, `vulkan.h`), `@llvm.global_ctors` fixup safety, and runtime Vulkan symbol gating.

### Changed

#### Compiler and bootstrap behavior
- Seen now parses fixed-size type syntax `T[N]` through the parser, type sizing, index inference, and LLVM lowering so imported FFI layouts preserve inline-array ABI end to end.
- Imported unions now lower as storage for their largest field type instead of an opaque byte array, improving generated layouts for C union bindings.
- `import-c` now deduplicates redeclaration-heavy real-header AST dumps, reuses imported aliases and record types in generated fields/signatures, and uses bootstrap-safe `class` carriers for importer result/value objects.
- `--no-fork` now serializes Pass 2b opt/object work as well as IR generation, reducing peak memory pressure during bootstrap rebuilds.
- Added project notes documenting the HeartOn no-project-C groundwork and the remaining import-c/bootstrap follow-up work, and removed the obsolete `seen-fixes.md` scratch note.

### Fixed

#### Parser, import-c, and rebuild reliability
- Fixed bootstrap parser construction so `RealParser.new()` no longer rebuilds the token array in a way that could cause bootstrap-built parsers to drop the entire token stream before parsing.
- Fixed parser method-state handling by mutating `lastFunction` directly before pushing class methods, avoiding stale copies when marking parsed methods static, async, or override.
- Fixed `import-c` handling of redeclaration-style real-header AST lines so imports no longer emit bogus helper bindings like `prev` / `referenced` when run on system headers.
- `fix_ir.py` now inserts synthesized declarations at a stable top-level boundary instead of splitting multiline globals like `@llvm.global_ctors`, keeping rewritten IR valid.
- `safe_rebuild.sh` now hardens low-memory rebuilds with bootstrap smoke fallback, preserved-compiler recovery, opt-wrapper memory caps, serialized low-memory opt execution, and cleaner retry temp-state resets.
- Default runtime builds no longer export raw weak Vulkan `vk*` stubs that can shadow the real Vulkan loader; those stubs are now opt-in for bootstrap-only builds.

## [0.4.0] - 2026-04-09

### Added

#### Native targets and packaging
- Cross-target CLI/build plumbing now covers `windows-x86_64`, `macos-x86_64`, `macos-arm64`, `ios-arm64`, `ios-sim-arm64`, `linux-arm64`, and `android-arm64`, including target-aware output naming and nearest-`Seen.toml` language detection for project builds.
- Added native rollout tooling and packaging helpers, including `scripts/native_target_smoke.sh`, expanded `scripts/platform_matrix.sh`, `scripts/setup_linux_arm64_sysroot.sh`, `scripts/android_ndk_env.sh`, and `scripts/package_android_apk.sh`.

#### Safety and validation
- Added capability-token enforcement for `@using(...)` / `@effect(...)` checks and expanded validation coverage for `@send`, `@sync`, and `sealed` restrictions.
- Added regression coverage for multi-module compiler fixes, `Seen.toml` project resolution, recovery-opt failure handling, and current limitation fixtures.

### Changed

#### Release and tooling
- Corrected the release line back to the pre-1.0 series; this branch is versioned as `0.4.0`, replacing the erroneous `1.0.4-alpha` heading.
- Build caches are now isolated by effective target/profile/build signature, and the native-target documentation now covers Apple, Android, and local Linux ARM64 toolchains plus runtime smoke commands.
- GitHub-hosted CI/release workflows in this branch were moved to `.disabled` variants while the expanded native-target rollout work proceeded outside hosted workflows.

### Fixed

#### Bootstrap and build system
- Linux Stage2→Stage3 bootstrap, self-host rebuild, and recovery-opt handling now recover from staged failures, stale artifacts, and bootstrap crashes without the previous manual cleanup paths.
- Fixed Android bundle/release path handling, emulator APK validation, and widened Windows/Android native smoke coverage.
- `Seen.toml` project discovery now handles absolute-path project members, standalone non-members, build-entry seeding, and root-level scratch `main()` files correctly. This removes the HeartOn standalone IR-generation crash path while preserving nested project fallback behavior.
- `Seen.toml` system dependencies can now declare a local `path`, so project-local native shims link with resolved `-L` flags and native Linux/macOS runtime search paths without extra library-path wrappers.
- Fixed stripped bootstrap workspace lexing by teaching `KeywordManager` to recover `languages/` through the real compiler source checkout when the temporary workspace omits language TOMLs; Stage2→Stage3 self-hosting now reaches the full module graph and links successfully from that layout again.
- Removed unsupported `-align-loops=32` flags from the merged `llc` release path and ThinLTO link flags, so release builds no longer depend on LLVM options rejected by some toolchain installs.

#### Frontend, parser, and codegen
- Fixed keyword lookup, parser type handoff, parser data/function-body regressions, and frontend/class-detection issues that were blocking self-host and multi-module builds.
- Fixed default-parameter lowering so omitted arguments now inject their registered defaults correctly at call sites, including string and integer defaults.
- Added regression coverage for static class methods returning class instances and other receiver-free static call paths.
- Fixed receiver-free static method lowering for class methods like `Type.fromJson(...)`, so derive-generated JSON helpers no longer receive a bogus null receiver and deserialize back into populated objects.
- Fixed positional class-constructor initialization so `ClassName(arg1, arg2)` writes those arguments into the allocated object fields instead of returning a zero-initialized instance; `@derive(Json)` serialize round-trips now observe the constructed values.
- Fixed unicode string lowering, `Vec` dispatch, `HashMap` `Option` lowering, `StringHashMap` dispatch, module-constant type inference, void method calls, extern Float parameter registration/promotion, and `for`-loop SSA ordering regressions.
- Fixed documented multi-module and recovery regressions, including the HeartOn module-handling failures that previously crashed during IR generation and now progress to ordinary diagnostics or linker failures instead.
- Fixed interpolated-string parsing for empty leading, trailing, and adjacent literal segments, eliminating malformed LLVM in cases like `\"{expr}\"`, `\"{expr}!\"`, and `\"{a}{b}\"`; added focused regression coverage for interpolation edge cases.

#### Runtime, standard library, and validation
- Updated runtime and stdlib support used by the new native-target lanes, including string helpers, file I/O paths, `Option`, and hash collection behavior.
- Hardened TEE/enclave support so stub mode is no longer enabled implicitly when no hardware TEE is present, added import-safe availability helpers in `security.enclave`, and linked the TEE runtime object into host/cross-target builds.
- Fixed math wrapper/runtime declaration mismatches around `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`, `tanh`, and `tan`, and added regression coverage for float special values like `INFINITY`, `NEG_INFINITY`, and `NAN`.
- Expanded regression fixtures and root-level smoke checks for compiler crash repros, native-target rollout, and safety-rule enforcement.

## [0.3.7] - 2026-03-16

### Fixed

#### Codegen
- `seen_arr_get_element_ptr` ABI mismatch for both Array<String> and Array<Int>: the function returns a pointer to the element, but the frozen compiler stored/used that pointer directly as the value. For strings, pointer was interpreted as SeenString (causing SIGSEGV). For integers, pointer was used as the size value (causing malloc with ~94TB). Fix inserts proper `load` from the element pointer for both `%SeenString` (16-byte) and `i64` (8-byte) element types
- `extractvalue %SeenString ..., 1` for emptiness checks corrected to field index `0` (length), not `1` (data pointer)
- `this` pre-registration in `generateClassMethod` no longer incorrectly adds `this` for `new` constructors (which are static)

#### Build System
- `fix_ir.py` signature-based detection now scans both `define` and `declare` lines, catching cross-module functions like `pipeGet(%SeenString, i64)` that were previously invisible
- `fix_ir.py` multi-store alloca guard relaxed — shared allocas (used for both array access and boolean/integer values on different control flow paths) are now correctly handled
- `fix_ir.py` alloca widening guard prevents %SeenString widening when the alloca also stores integer constants (avoids type conflicts in mixed-use allocas)
- `safe_rebuild.sh` Linux path now attempts S2→S3 bootstrap verification with 30-minute timeout instead of skipping entirely

## [0.3.6] - 2026-03-15

### Fixed

#### Codegen
- Int-to-Float implicit promotion now works at function/method call sites. Passing an `Int` argument to a `Float` parameter no longer produces garbage values from raw bit reinterpretation — `sitofp i64 → double` is emitted automatically. Covers free functions, implicit `this.method()`, static methods, and receiver method calls.

#### Build System
- `safe_rebuild.sh` opt script race condition fixed with recovery mechanism — parallel opt processes no longer clobber each other's output

## [0.3.5] - 2026-03-15

### Improved
- Rust-quality error reporting with span underlining (`^^^^`), `help:` suggestions, `note:` context, and error codes (`error[E001]`, `E003`, `E004`)
- Type mismatch errors now show conversion hints (e.g., `help: use .toString() to convert Int to String`)
- Missing `main` function error includes suggestion: `help: add 'fun main() r: Void { }' as entry point`
- LSP diagnostics now carry error codes, span the full token range, and include help/note text in hover tooltips
- LSP `textDocument/codeAction` handler returns QuickFix actions from diagnostic suggestions
- VSCode extension parses caret span width (`^^^^`) for accurate error underlining
- VSCode extension parses `note:` lines alongside `help:` lines from compiler output
- VSCode QuickFix actions use correct Seen method names (`.toString()`, `parseInt()`, `.toFloat()`, `.toInt()`)

### Changed
- VSCode extension version bumped to 1.4.0

## [0.3.4] - 2026-03-15

### Fixed

#### Codegen
- FMA peephole optimization (`a + b*c` → `fmuladd`) no longer produces type errors when Int operands are mixed with Float. `sitofp` conversion is now inserted for all non-Float operands before emitting `llvm.fmuladd.f64`
- `getFieldType` for LLVMIRGenerator now falls through to the dynamic struct registry when the hardcoded field table returns empty, enabling correct type resolution for new fields

#### Build System
- Frozen compiler's phantom `declare` statements (from function names in string constants) are now removed during optimization, fixing undefined symbol link errors
- Corrupt `declare` statements containing `\00` escapes from string constant parsing are stripped
- `fix_ir.py`: added `fix_empty_type` pass to handle empty-type `store`/`load` instructions from the frozen compiler

### Added
- `TypeRegistry` class in `type_registry.seen` — encapsulates struct/function registry operations (findStruct, ensureStructEntry, registerStructMethod, getFieldInfo, type sizing, header parsing) with owned parallel arrays. Free-function wrappers preserved for backward compatibility

## [0.3.3] - 2026-03-14

### Fixed

#### Build System / Path Resolution
- Compiler no longer requires CWD to be the project root. All internal paths (`languages/`, `seen_runtime/`, `compiler_seen/src/`, `seen_std/src/`) now resolve relative to the binary's installation location using `/proc/$PPID/exe` on Linux, with `args()[0]` fallback for macOS
- `resolveModulePath()` now prefixes stdlib and compiler module paths with the compiler root
- Runtime linking paths (`seen_runtime/`, `seen_region.c`, `seen_gpu.c`) use absolute paths derived from the compiler root
- `KeywordManager` TOML loading (`languages/`) resolves via `resolveLanguagesRoot()` — probes CWD first (fast path), falls back to binary-relative resolution
- Relative input file paths are resolved to absolute at the entry point of `compileCommandWithAllOptions()` and `jitRunCommand()`
- `ensureJitRuntime()` uses compiler-root-relative paths for the JIT runtime object

## [0.3.2] - 2026-03-14

### Fixed

#### Codegen / Type Errors
- Bool return values compared with `==` no longer produce i1/i64 type mismatches in LLVM IR
- Float comparisons (`!=`, `==`) with mixed types now emit `fcmp` instead of `icmp`
- Implicit Int-to-Float promotion in arithmetic expressions now inserts `sitofp` conversion
- Cross-class method calls preserve the declared return type instead of inferring i1

#### Loop Compilation
- Nested while loops no longer clobber local variables across function calls. Removed incorrect `nuw`/`nsw` flags from general integer arithmetic and `nosync` from function attributes that were enabling unsafe LLVM optimizations. Induction variable state is now properly saved/restored across nested loop boundaries.
- `for i in 0..N` loops in nested contexts no longer hang or produce wrong values
- Nested loops with `floorFloat` calls no longer miscompile at specific coordinates

#### Linker / Module System
- `Array.pop()` now dispatches to runtime functions (`seen_arr_pop_i64`/`f64`/`str`) instead of emitting undefined `@Array_pop`
- `extern fun` declarations are now registered in the cross-module symbol table, eliminating the need to duplicate FFI declarations in every module that uses them
- `__Tan` is now auto-declared in multi-module builds alongside `__Sin` and `__Cos`
- `extern fun` return values used in conditionals are no longer eliminated by LTO; extern declares now carry `memory(inaccessiblemem: readwrite)` to preserve side-effect semantics

#### Build System / Module Resolver
- The compiler no longer requires CWD to be the seenlang root directory. Stdlib imports now resolve relative to the compiler binary's installation path.
- Import resolver no longer unconditionally strips the first path segment when it matches the source directory name. The segment is only skipped if the resulting file actually exists on disk.
- Stale `.o` files from previous builds with different module counts are now cleaned before linking

#### Runtime / Performance
- Method name `get()` with a single parameter no longer incorrectly resolves to `Array.get()` when called on non-Array receivers
- Added `Array.clear()` method that resets length to zero without freeing the backing buffer, enabling array reuse in hot loops instead of repeated allocation

### Added
- `seen_arr_clear` runtime function for zero-cost array reuse
- `getCompilerRoot()` helper for resolving compiler-relative paths from the binary location
- `fix_ir.py` fix for `allocsize(0)` attribute incorrectly rewritten to `allocsize(i64)` during IR fixup

## [0.3.1] - 2026-03-13

### Fixed
- Cross-module `let` constants no longer resolve as 0

### Added
- VSCode Tasks with problem matcher for build/run/check commands
- LSP diagnostics for missing `main`, clickable terminal links

## [0.3.0] - 2026-03-12

### Added
- Windows x86-64 cross-compilation support
- Windows installer (NSIS-based)
