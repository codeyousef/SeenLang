# Memory-safety migration playbook (internal, FEL-3128)

> Historical. The migration is complete: the unmigrated list is empty and the
> internal switches this playbook uses (`SEEN_INTERNAL_MIGRATION_CHECK`,
> `SEEN_INTERNAL_UNMIGRATED_TESTS`, `SEEN_INTERNAL_UNSAFE_AUDIT`) are deleted
> from the compiler and every script. Every module and every test compiles
> with all rules; a plain `seen check` is the migration check. The patterns
> in sections 3 and 4 still apply to new code.

How to take a `seen_std` or `compiler_seen` module off the temporary
unmigrated list (`typechecker/safety_mode.seen`) so that it passes the one
0.23.0 rule set. Written from migrating the standard-library foundation
(`core`, `collections`, `str`, `memory`, `sync`, `ownership.seen`,
`error.seen`). Rules that block a pattern outright, and what the design
should allow instead, are in `safety-migration-findings.md`; read its
blocker list before you start a directory.

Specification: `memory-safety-model.md` sections 3 and 8. Interfaces:
`safety-stub-interfaces.md`.

## 0. What "migrated" means today

A module off the list is checked by everything `checkLexicalSemanticModule`
runs for level 2: local type resolution (`E_OWNERSHIP_TYPE_UNRESOLVED`) and
the ownership checker (O1-O9, D5). The reference check (safety/borrow), the
unsafe checker (safety/unsafe), links, regions and automatic drop arrive on
other branches. Write code that will also satisfy those:

- no borrow stored in a field, element, global, literal or `Option`/`Result`;
- a value is not mutated while a `let` borrow of it is still used (receiver
  conventions such as `ref this` will be inferred: do not write them);
- raw pointer work and `extern` calls inside `unsafe { }`. The safety/unsafe
  branch has already wrapped the standard library's raw sites mechanically
  (commit 97b1ce15 there); do not re-wrap them by hand, merge that branch
  instead, or you will conflict on every line of `memory/`, `sync/` and
  `collections/byte_buffer.seen`;
- shared-reference structures (`linked_list.seen`, `pool.seen`, graphs,
  parent pointers) are rebuilt on `Link<T>` by the links engineer: flag them,
  do not rewrite them.

## 1. Set up once

1. Merge `safety/foundation` (needs 66c4d986: unannotated parameters borrow
   for every callee).
2. Get a compiler that honours `SEEN_INTERNAL_MIGRATION_CHECK` (this branch,
   701c50ee, built once through `serial_quick_build.sh quick` with
   `SEEN_STAGE_BUILDER` set). The variable holds comma-separated identity
   prefixes, for example `seen_std.src.core.,seen_std.src.str.`; matching
   modules are checked with all rules although their line is still on the
   list. It can only add checks. The release gate fails while it exists.
3. Work on a private copy of `seen_std` (the real tree may be read by a
   queued build at any moment) and point the compiler at it with
   `SEEN_COMPILER_SOURCE_ROOT`. `dev.sh` does both (the helpers live in
   `/home/yousef/.codex/worktrees/seen-ms-stdlib/.seen/agent-tools/stdlib/`,
   are not committed, and hard-code that worktree path: copy and adjust):

   ```bash
   .seen/agent-tools/stdlib/dev.sh check .seen/agent-tools/seen-stdlib-dev \
       .seen/agent-tools/stdlib/devtree/seen_std/src/core/error.seen \
       seen_std.src.core.
   .seen/agent-tools/stdlib/dev.sh sync     # copy edited files back
   ```

   The check is capped (`run_in_hard_memory_scope.sh`), sets
   `SEEN_INTERNAL_UNMIGRATED_TESTS=0`, and takes 10-60 s per entry file.
   Checking a file checks every module it imports that matches a prefix, so
   check leaf modules first. A library module has no `main`; check an entry
   file that imports one symbol from it. Helpers there, all capped:
   `mkentry.py <out> <module files>` writes such an entry; `chk.sh <entry>
   <prefixes>` prints the diagnostics with locations; `survey.sh <dir>` checks
   each module of a directory alone and prints its codes and counts (the
   first failing module stops a check, so survey module by module);
   `cmp.sh <tests>` compiles and runs each test against the real `seen_std`
   and the edited copy and diffs output and exit code.
4. Compiler sources and every standard-library module the compiler imports
   (`core`, `str`, `collections`, `json`, `io`, ...) are compiled by the frozen
   seed in the full tier. Only syntax the seed parses may appear there (table
   in `safety-stub-interfaces.md`). Check a new spelling once against the seed
   (see `seedroot` in section 6) before using it widely.

## 2. The recipe, per module

1. Run the check with the module's prefix. Save the diagnostics; count them
   by code (they go in your report table).
2. Annotate every public signature (section 3). Do this before touching
   bodies: most body errors disappear once the conventions are right, and the
   remaining ones are real.
3. Fix bodies with the patterns of section 4, keeping behaviour identical.
4. Re-check until clean. Then check every module that imports it with the
   same prefix list, because a convention change moves errors to callers
   (callers in still-listed modules see no change at all).
5. Run the module's tests the old way (`SEEN_INTERNAL_UNMIGRATED_TESTS=1`,
   the capped runner's default) and compare output byte for byte with the
   unmodified tree.
6. If the module is imported by the compiler, queue one quick build to prove
   the self-build still works (batch several modules per build).
7. Delete the module's `unmigrated.push(...)` line in `safety_mode.seen` and
   commit the source change and the list change together, one directory per
   commit. The list only ever shrinks.
8. A module that cannot pass because of a rule (findings file) stays on the
   list unchanged. Do not pre-annotate it: inference will supply the
   conventions, and churn now only creates merge conflicts.

## 3. Minimal annotations (owner requirement)

Seen must stay Kotlin-concise. Parameter and receiver conventions will be
inferred from function bodies, and strings will copy implicitly. So:

- Add nothing the checker does not demand. Run the check first, annotate
  only the parameters it names, and keep a list of every word you add: the
  report has a section "annotations inference should remove".
- Do not annotate receivers (`ref this`, `own this`) and do not add borrowed
  return types for a reference check that has not run on your module yet.
  If a later checker demands one before inference lands, the only
  seed-compatible spelling is the internal decorator
  `@receiver_convention(ref)` / `@return_convention(borrow)` (findings F11);
  list it the same way.
- Never add `.clone()` or `move` for strings. Strings will copy implicitly
  (ergonomics E6, addendum 10.6); a `move` on a `String` parameter is a word
  inference and E6 make unnecessary. A violation that exists only because a
  string is stored or returned is left in place: the module stays listed.
  (Earlier commits on this branch added such words; they are listed for
  removal in the report.)
- A module whose violations are all "String is owned" (findings F4) stays on
  the list: wait for implicit string copies instead of churning its API.

When the checker does demand a word:

| The checker says... | Add |
|---|---|
| a borrowed non-`String` parameter is stored, returned, or passed to a `move` parameter | `move x: T` on that parameter (then the same on any caller that forwards its own parameter) |
| `E_OWNERSHIP_TYPE_UNRESOLVED` on a local | the type annotation it asks for |

Use `move`, not `own`, until safety/drop's codegen fix is merged (`own:` and
`ref:` parameters miscompile, findings F12).

A public function that validates and hands back its input
(`validateX(x) r: Result<X, E>`) needs `move x`. Callers in the module that
only want the verdict call a borrowing status function instead
(`operationContextValidationStatus`), as the old code did implicitly by
aliasing.

## 4. Violation patterns and fixes

Counts are from the foundation directories (report table).

### 4.1 Stored borrowed parameter (`E_OWNERSHIP_MOVE_FROM_PLACE`, "borrowed parameter")

Most common. Constructors, error builders, `push`/`insert` wrappers.

```seen
// before
fun errorLiteral(code: String, message: String) r: SeenError {
    return SeenError{ code: AsciiString{ value: code }, message: message }
}
// after: the function keeps the strings
fun errorLiteral(move code: String, move message: String) r: SeenError {
    return SeenError{ code: AsciiString{ value: code }, message: message }
}
```

Then fix every caller that forwards its own borrowed parameter: either it
becomes `move` too (cascade up to where literals or fresh values are
passed, usually one or two levels), or it passes a fresh value.

### 4.2 Returned borrowed parameter or field

A string field of a borrowed value that must end up in a new value is copied
with the one helper (and the call is listed for removal once strings copy
implicitly):

```seen
// before: the field of borrowed `spec` is moved into the new error
message: spec.message,
// after
message: errorStringCopy(spec.message),
```

Never copy to get past the checker where the copy changes meaning. A secret,
a buffer the callee wipes, or any value whose identity matters must not be
duplicated: `SecretBytes.reveal` returns the secret's own storage so that
`clear()` wipes what the caller saw. Such a module stays on the list
(findings F15). For a generic or class payload there is no copy and no take
primitive yet (findings F1, F6): leave the module listed and record it. A
borrow cannot travel inside an `Option`/`Result` (B2).

### 4.3 `if`/`when` initialiser mixing a fresh value and a place

```seen
// before: one arm is a literal (owner), the other a field (borrow)
let rendered = if redacted { "[redacted]" } else { value.message }
// after
var rendered = "[redacted]"
if not redacted { rendered = errorStringCopy(value.message) }
```

### 4.4 `var x = this.field` alias-then-write-back

```seen
// before
var keys: Vec<K> = this.fallbackKeys
keys.set(i, key)
this.fallbackKeys = keys
// after: mutate through the place
this.fallbackKeys.set(i, key)
```

### 4.5 Moving two owned fields out of one owned value

Not expressible today (finding F2). Copy all but one, or keep the source
borrowed and copy the fields you store:

```seen
// spec is borrowed; the strings are copied into the new error
operation: AsciiString{ value: errorStringCopy(spec.operation.value) },
message: errorStringCopy(spec.message),
```

### 4.6 Returning or storing a `let` global of owned type

Returning a `let` global of an owned type moves out of the global. For a
string, return a copy through the helper and list it; implicit string copies
remove it.

### 4.7 Freeing a field (`E_DROP_NOT_OWNER`)

`this.items.free()` is rejected even when `this` is owned. Under automatic
drop the field goes away with its owner; until then such shallow-release
helpers (`Result.releaseContainer`) stay on the list (finding F5). A
`.free()` that is really needed on a non-owner goes in `unsafe { }`.

### 4.7b `x.unwrap(); x.releaseContainer()` and hand-written `release()`

Do not delete these by hand: deleting them leaks, and allocation-baseline
tests notice (findings F5). Wait for `Result.intoOk()`/`intoErr()` (F5) and
for user `drop` / inferred `own this` (F18).

### 4.8 Shifting elements with `get`/`set` (`collections`)

`a.set(i, a.get(i - 1))` duplicates an element. Use a swap-based loop and
`pop()`/`remove()` to take the last element out:

```seen
// insert at index: push, then bubble down
this.entries.push(entry)
var current = this.entries.len() - 1
while current > index {
    this.entries.swap(current, current - 1)
    current = current - 1
}
```

(`Vec.swap` must exist first, and `Vec`'s own accessors are blocked by
findings F1 and F7.)

### 4.9 `E_OWNERSHIP_TYPE_UNRESOLVED`

Add the annotation the message asks for. Typical: `let builder =
StringBuilder.new()` from another module, results of cross-module generic
calls, `if`-expression initialisers. When it is reported on a field of a
generic parameter the annotation may not help; report it to the local-types
owner. `let builder = StringBuilder.new()` needs `: StringBuilder` today
(findings F9).

## 5. Tests

- Old-style tests run unchanged under the capped runner
  (`SEEN_INTERNAL_UNMIGRATED_TESTS=1` is its default). They prove behaviour,
  not safety.
- To prove a migrated module passes, run `seen check` on a file importing it
  with `SEEN_INTERNAL_UNMIGRATED_TESTS=0` and, while the module is still on
  the list, `SEEN_INTERNAL_MIGRATION_CHECK=<prefix>`. Once its line is
  deleted the second variable is unnecessary.
- Do not add the override variable to any script that is committed: the
  release gate greps for it.

## 6. Seed probe

To confirm the frozen seed accepts a spelling, build a probe root like
`.seen/agent-tools/stdlib/seedroot` on this branch (the seed binary, its
`releases/compatibility-manifest.json`, `Seen.lock`, `seen-pkg-frozen`, and
symlinks to `compiler_seen`, `languages`, `seen_runtime`, `seen_std`) and run

```bash
env -C "$S" SEEN_PACKAGE_CLIENT="$S/seen-pkg-frozen" SEEN_FROZEN_IR_COMPAT=1 \
    SEEN_COMPILER_SOURCE_ROOT="$S" "$S/bootstrap/stage1_frozen" check probe/x.seen
```

inside the capped wrapper. Verified on the seed: `move`/`own`/`ref`/`borrow`
parameter prefixes, `@receiver_convention(ref|borrow|own)`,
`@return_convention(borrow|ref)` (also stacked on one method), and
`unsafe { }` inside a method.

## 7. Directory notes for the next engineers

See the table in the FEL-3128 report and the per-directory blockers in the
findings file. In short: modules whose public API returns stored generic
values (`get`, `peek`, `first`, `Option<V>` lookups) cannot be migrated with
identical behaviour until findings F1, F6 and F7 are resolved; modules that
only build and read values migrate with sections 4.1-4.6 alone.
