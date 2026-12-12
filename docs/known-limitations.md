# Known Limitations

This page tracks public caveats that matter when using the shipped compiler.
Private bootstrap notes and historical recovery plans live outside the public
docs.

## Bootstrap and Rebuilds

- Every compiler rebuild must run inside one read-back-verified cgroup v2 scope
  that caps the aggregate process tree, disables swap, and limits tasks. A
  per-process `ulimit` or userspace RSS poller alone is not containment. Use the
  guarded path in [Bootstrap System](bootstrap.md).
- The automatic aggregate rebuild cap is the smaller of 60% of total memory
  and currently available memory after retaining a 10%-of-total system
  reserve, with one compiler and one optimizer worker. The build must fail
  before compiler work if a user systemd scope or any required limit read-back
  is unavailable.
- No equally hard standalone entry point is currently documented for direct
  compiler, prebuild-gate, performance-gate, or package-helper builds. Run those
  phases through `scripts/safe_rebuild.sh`; artifact-root isolation alone does
  not cap memory.
- Frozen and legacy builders are rejected unless capability discovery proves
  bounded `--jobs`/`--opt-jobs`, `--no-fork`, or an explicit serializer. A CLI
  silently accepting an unknown flag does not prove serial execution.
- If a rebuild fails, inspect the first concrete failing module/log before
  retrying. Blind retries can hide deterministic compiler issues.
- `scripts/fix_ir.py` is confined to an explicitly marked frozen Stage-1 IR
  compatibility path. Its output is never production-eligible; it is a
  bootstrap seed only. Current compiler, recovery, cross-build, and release
  paths pass emitted IR to LLVM unchanged and fail closed on rejection.
- Unsupported production source rewriting fails closed. The bootstrap
  source view may relocate files for frozen-manifest and symlink-hardening
  purposes, but every Seen source copy must remain byte-identical to checkout.

## Shipped CLI Shape

- The shipped release command is `seen compile`; `seen build` is not a shipped
  alias.
- `seen --version` / `seen -v` and `seen --help` / `seen -h` are supported by
  the shipped compiler.
- These are not compiler commands: `seen init`, `seen fmt`, `seen format`, and
  `seen clean`. They fail with an `Unknown command` error and the usage text.
  Formatting is available only through the language server.
- `seen test <project>` exists in the 0.23.0 development compiler but not in
  the published 0.22.11 release. It runs one worker at a time (`--jobs 1`).
- The shipped backend selector is LLVM-only. `--backend=c` is intentionally
  unsupported until a production C backend is wired into the release entrypoint.

## Packages

- The development registry's official root is embedded and its public signed
  metadata and catalog are live. Production remains unprovisioned and fails
  closed without an embedded root.
- Controlled internal publishing is active, but every submitted release remains
  delayed, unavailable, and invisible to public catalog, resolution, and
  download until promotion is implemented.
- Hosted login/logout/whoami, private-package access, yanking, and reporting
  remain inactive.
- Package capability declarations are consent and policy signals, not an
  operating-system sandbox. In particular, FFI, unsafe operations, native
  linking, and process execution require the same review they would in local
  source.
- The compiler and package client are version-coupled. A partial installation
  that omits the matching `seen-pkg` binary, or supplies a client from another
  Seen release, is rejected.
- Hosted registry archives are source-only. Native prebuilt artifacts remain
  local path dependencies and are not accepted as hosted package contents.
- Local prebuilt artifacts are consumed through `{ artifact = "..." }`
  dependencies and are linked from `objects.tsv`.

## Determinism

`HashMap` and `HashSet` iteration order is nondeterministic. In deterministic
mode, use ordered collections such as `BTreeMap`/`BTreeSet` or explicitly mark
the nondeterministic usage where allowed.

## Secret handling

- `SecretBytes.clear` overwrites its mutable byte storage. `SecretString.clear`
  invalidates the logical owner, but immutable Seen string allocator storage
  cannot yet be guaranteed to be overwritten. Use `SecretBytes` when
  best-effort in-process zeroisation is required.
- Secret values redact their own formatting and have no serialization surface,
  but an explicitly revealed ordinary value is again the caller's
  responsibility. Reveal requires `SecretRevealPolicy.Allow` and is never the
  logging or serialization default.

## Language and Code Generation

- Plain enums and exhaustive matching are supported. Payload/data enums remain
  experimental; do not assume every construction, pattern, ownership, and drop
  path is complete without a focused test.
- A closure that captures enclosing locals captures them by reference when
  it is passed directly to a borrowing parameter of a Seen function. Bound to
  a name, stored, returned or passed to an `own` parameter, it owns a heap
  environment: captured owners move into it, Copy values and Strings are
  copied, and dropping the closure drops them once. Inline values are copied
  (immutable values) or moved (owned inline values); a function value is
  moved when owned or copied when it is a `let` bound to a capture-free
  function. It cannot capture a borrow or a borrowed function value
  (`E_CLOSURE_ESCAPING_BORROW`), cannot outlive a region it was created in
  (`E_REGION_ESCAPE`), and a capturing closure cannot be cast or passed to C
  code, also through a local (`E_BORROW_ESCAPES`). A function value is
  `Send`/`Share` only as a field of a `@send`/`@share` declaration; a closure
  stored there must capture only such values (`E_CAPTURE_SEND`,
  `E_CAPTURE_SHARE`, `E_LINK_SEND`), and a function value whose captures are
  not visible at that store (a parameter or a closure bound to a name first)
  is rejected.
- A generic method of a generic class cannot take or return a function over
  its own type parameters (`class Box<T> { fun map<R>(f: (T) -> R) }`):
  `E_GENERIC_METHOD_SPECIALIZATION`, because methods of generic classes are
  not copied per method type argument. Use a generic free function
  (`fun map<T, R>(box: Box<T>, f: (T) -> R)`); generic free functions,
  generic methods of plain classes and generic-class methods over the class's
  own parameters take function values. A lambda binds a type argument through
  its result only when its value is its whole body; otherwise pass the type
  arguments (`mapAll<String, Int>(words) { ... }`) or annotate the result.
- In the 0.23.0 development compiler, user modules receive ownership and
  reference checks for ordinary owned types as well as resource types.
  If the compiled program includes a module on the internal migration list,
  automatic drop is disabled throughout the program. Code that relies on
  scope exit alone can leak in that configuration.
  [Memory model](memory-model.md#automatic-drop)
- `parallel_for` supports compiler-generated immutable `Share` capture
  environments, with parent ownership retained until workers join. Arbitrary
  mutable outer-local captures and owned closure environments are unsupported;
  use checked synchronization or explicit `Send` task state. See
  [Concurrency](concurrency.md).
- Nullable values generally use an Option box. `Link<T>?` uses a 64-bit
  link with zero representing null.
  [Nullable link example](../tests/memory/test_link_nullable.seen)
- Smart casts cover `T?` locals and parameters whose `T` is a class or a
  `Link<U>`, inside
  `if`/`while` regions and after an early exit. Checks inside a condition do
  not narrow the rest of the same condition (`x != null and x.value > 0`
  must be split), `T?` values of value types (`Int?`, `String?`) are not
  smart-cast (use `?:` or `unwrap()`), and `x?.field` yields the field's zero
  value rather than a nullable result. `if let` parses, but it compiles only
  for `Link<T>?` values. Code generation does not support it on other `T?`
  values yet, so use an `!= null` check there.
- A smart-cast `T?` is accepted as a `T` in member access, arguments of user
  functions, `let y: T = x` and `return x`; assigning it to an existing `T`
  variable or field still needs `x.unwrap()`.
- `--panic-on-overflow` does not cover `Int32`-and-narrower division, and
  `UInt64` traps report their operands as signed numbers.
- `@async` and `await` lower coroutine syntax, but they do not implicitly start
  operating-system threads. Production coordination uses the bounded
  `async.mod` scope/executor surface; no poll-all or best-effort cancellation
  fallback is shipped.
- `comptime` supports the tested integer/string expressions, target predicates,
  parameters, assertions, and simple block control flow. Arbitrary recursive
  compile-time functions, heap-backed values, I/O, and general macro execution
  are not established release features.

## SIMD and GPU

- Native SIMD coverage includes `f32x4`, `f32x8`, `f32x16`, `f64x2`, `f64x4`,
  `f64x8`, `i32x4`, `i32x8`, and `i32x16`. Low-level vector load/store
  builtins take raw addresses, not `(Array, offset)` arguments.
- `--emit-glsl` emits inspectable shader/reflection artifacts and invokes
  `glslc` when available, but arbitrary Seen shader bodies are not guaranteed
  to translate faithfully. The generated host wrapper does not construct a
  usable Vulkan pipeline. Real GPU execution still needs explicit shader,
  buffer, pipeline, synchronization, and fallback handling through the runtime.

## Native Interoperability

- Seen `String` uses the `%SeenString` length/data representation and is not a C
  `char *`. Use a reviewed shim or explicit raw-pointer conversion for native C
  text APIs; the compatibility `CString` wrapper does not by itself promise a
  newly allocated NUL-terminated buffer.
- `pub fun` controls Seen visibility; use `@export` for an unmangled native
  symbol. Even then, verify emitted signatures and use `@repr(C)` for supported
  aggregate layouts before publishing a C header.
- Native library declarations belong under `[native.dependencies]`.

## Low-Level Runtime Rules

- Do not stack-allocate escaping `SeenArray` headers; use runtime allocation
  paths.
- Do not mark mutable array data pointers as LLVM `!invariant.load`.
- Runtime C functions that return 0/1 integer values for booleans may need
  explicit `trunc i64 to i1` in codegen.
- Floating-point `isNaN`/`isInfinite` checks must avoid LLVM `fast` flags that
  imply `nnan`/`ninf`.

## Reporting Issues

When reporting a compiler issue, include:

1. A minimal `.seen` reproduction.
2. The exact `seen compile` or `seen check` command.
3. Any relevant capped rebuild log or generated `.ll` artifact.
4. Whether the system-wide `seen` binary or `compiler_seen/target/seen` was used.
