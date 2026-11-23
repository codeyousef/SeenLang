# Memory-safety integration status

Internal engineering record for the `safety/integration` branch, which merges
every memory-safety work branch into one tree so integration problems
surface early. It is updated each integration round. Nothing here is
user-facing.

## Resumed integration (2026-11-23)

FEL-3124 updated the memory model and known limitations against the
compiler sources at `4011bc669`. The guide links to the contracts for
program-wide automatic drop, reference checks, links and regions. All 25
local links in the two documents resolve. Verify55 remains the latest integration run.

The release gate counts 264 distinct exempt modules at `12c88e911` (261
compiler modules and three library modules). The three library modules are
`async.event_loop`, `async.task_group` and `framework.vdom`. The November
17 handoff overcounted the compiler entries by one.

The migration release gate rejected the current tree with six findings,
including all 264 exempt modules. Isolated controls verified that a clean
tracked source tree passes, a remaining switch is reported with its path
and line, and a missing index or failed Git scan stops the gate.

The quick build of checker branch `cbf21b598` linked all 528 modules and
passed hello-world, the allocator OOM test and the English/Spanish
unsupported-throw test. The memory guard stopped Stage-1 during the lexer
contract with exit 137 (`reserve_limit`). The aggregate cgroup peak was
7,333,933,056 bytes with zero OOM events. The retained compiler SHA-256 is
`9162ab1824b0a9a4595894e05ca4cd71cbd6183fe37f58000362506baa76e6ea`.

That compiler passed all 77 multilingual end-to-end cases across the seven
language packs. The strict global receiver fixture passed the reference
check, and the matching global reassignment was rejected. Running the
accepted program exposed a constructor layout mismatch. The synthesized
global initializer allocated a 24-byte nullable header for `None<Int>()`,
which the field destructor later released as a 16-byte `Option<Int>`.
Both global `None` and `Some` initializers aborted, while the local
control printed `mounted=2`. The follow-up at `86a52ed39` rebuilt all 528
modules and passed native hello-world. Its compiler SHA-256 is
`df1a21eb23fa9140ef00123eb6928b975d569722cee731d0ab0277d00cd915e9`.
On this binary the global receiver fixture printed `mounted=2`, a real
conflicting global write produced `E_BORROW_CONFLICT`, and all ten generic
class tests passed. The focused run exited zero under a 3 GiB cap.
Quick Stage-1 passed the 7 GiB release/ThinLTO workload, packaged
`readText`, and four-profile argument ownership. It stopped at
`block_closure_local_frame` with `E_FUNCTION_VALUE_ABI` after 1,307 seconds.

The closure branch at `2fc44674c` also rebuilt all 528 modules and passed
hello-world. Its Linux compiler SHA-256 is
`d05f7672479ef88ef31d80928b6a089e56108b7ad90a97f4bab2341bb42bcb5f`.
Quick Stage-1 passed the packaged `readText` regression in fast and release
modes, and the argument-ownership contract in fast, release, UBSan and ASan.
Stage-1 then stopped at `explicit_option_declaration` with exit 134.
A user-defined `Option<Int>` allocated eight bytes and its cleanup tried to
free 24. The same program's `Int?` allocated and freed 24 bytes. The nominal
cleanup repair at `84eb920f5` and closure-escape checks at `d3db20cd3` await
native runs on a compiler that includes both.

The r1 compiler compiled and ran the same block-local closure fixture and
the by-reference capture fixture. Both executables printed their expected
output and exited zero. The first combined candidate, `0f962b8b7`,
discovered 529 modules and exited 1 before linking. Its new direct import
of `str.string` exposed two unresolved `AllocError` return types to the
frozen builder. The correction at `8a1a575b4` uses the same consuming
builder destructor through the existing JSON builder import. At `be19fd4dc`
the pinned seed discovered 528 modules and passed those imports. It then
rejected a mutable global read in BTree dispatch. The retry at `21b9ba838`
passes the caller's module owner to the dispatch helper. It completed lexical
semantic validation of all 528 modules and entered LLVM IR generation.

The native determinism metadata test passed on source `ba17f12ab` with the
retained r6 compiler, including the foreign alias and provenance controls.
On that compiler the registered regression suite stopped at FEL-67 after
passing FEL-66. The checker could not resolve the public `HotModule` class
through the fixture's bare import of `framework::hotreload`. A 77-module
native unit at `524462509` verified public and private names, duplicate
providers, namespace aliases, and ambiguous imports. The full FEL-67
program awaits a compiler containing the change. The isolated FEL-646
array-payload regression passed with the r6 binary, including LLVM
verification and the native 17/42 payload checks.

The strict worker error-disposal controls at `7df255f4` passed on r6.
Freeing a borrowed `unwrapErr()` payload produced `E_DROP_NOT_OWNER` at
line 11, column 5. The transferred `intoErr()` payload was released and
the executable exited zero. The complete worker lifecycle is still pending.

The parser unit read a diagnostic line from the wrong field. The retained
unit's checker reported the expected unknown name at line 4, column 1.
The corrected test reads the diagnostic's source location. A separate
zero-argument closure test exposed a parser error. The lexer produces one
`||` token and the old parser expected two pipes, so it visited the
closure body as ordinary statements. The parser correction at `ef693cda9`
and its registered test are awaiting native verification.

The original Vulkan graph contract reproduced on Mesa's software driver.
At its assertion, the two live file strings accounted for 7,565 bytes,
the command-line mode string for 16 bytes, and the timestamp-pool option
for 24 bytes. The fixture evaluated its counters before its local owners
left scope. A candidate moves the assertion into the caller, after the
scenario returns, and checks both original counters against their baselines.

The retained async stress executable grew by 6,400 bytes per batch of
32 tasks. The allocation trace identified five unreleased 40-byte option
replacements per task. The lifecycle fixture also retained a 96-byte reactor
wrapper after releasing its native reactor. The strict-mode stress and
reactor cleanup candidates await native reruns.

Two more archived stdlib contracts have allocation-level diagnoses.
The safetensors reader went from 794 to 818 live bytes after one open/close.
The sole surviving allocation was the nullable header returned by
`SafeTensorMetadata.tensor`. Compiler change `1aa121b1b` addresses this
case, but the archived cg2 run with the legacy script still grew by 24
bytes (789 to 813). The strict reader run is pending. Worker I/O
went from 272 to 320 bytes in a round with two jobs. Both survivors were
24-byte headers from `None<PoolJoinHandle<WorkerMockJob>>()` in reap.
In the retained IR, queue cleanup popped each outer option and freed 16
bytes of storage. Full temporary drop in `74d12bb2c` covers this path.
The pending four-profile contracts keep the original byte assertions.

The archived synchronization fixture returned to zero live links but grew
from 1,288 to 1,408 bytes on the first repeated task-group lifecycle.
The surviving allocations were three 16-byte wrappers and three 24-byte
headers created by `cleanupStorage` as it cleared the owner, cleanup
context and core fields. The strict synchronization run on the migrated
`async.task_group` source keeps the 50-round byte and link checks.

## Stopping point (2026-11-17)

Work stopped at the owner's request. Integration head: `b1d6e26a7`. No build,
verify or agent is running.

The unmigrated list has 265 entries: 262 compiler modules and 3 stdlib
modules (`async.event_loop`, `async.task_group`, `framework.vdom`). It had
289 entries (27 stdlib) on 2026-11-16.

### Verify55 (`8faf96dea`, verify tier, keep-going acceptance)

The compiler built (SHA256 `637e73a1…`) and passed hello. Its own Stage-1
acceptance stopped at `result-string-unwrap/packaged_readtext.seen`, a
fixture that called `isErr()` on readText's String; that fixture is fixed in
r4's `47299d223`, now merged. Per-group failures:

| Group | Verify55 | Verify54 |
|---|---|---|
| core-a | 8 | 14 |
| core-b | 13 | 15 |
| core-c | not complete (see below) | 15 |
| io-simd | 3 | 5 |
| async | 8 | 8 |
| regressions | 2 | 5 |
| gpu-runtime | 1 | 1 |
| gpu-emitter | 2 | 2 |

- core-c was stopped by the memory guard's system reserve
  (`state=reserve_limit`) while other agents' builds ran. Its own cgroup
  peaked at 10 GB with no OOM events. The one failure it recorded before the
  kill is `cli_thread_admission` (missing TSan SDK, owner item). A rerun was
  scheduled and then stopped with the session; core-c still needs a run.
- The new FEL-3161 regression test (owned-call local consume) passed in
  core-a.
- Every other failure is assigned, except one new one: `tests/core/test_utf8_chars.seen`
  fails because a character literal with a multi-byte UTF-8 character
  (`'ا'`) lexes as "Unterminated character literal", and the checker then
  reports the message as an unknown binding.
- gpu-runtime and gpu-emitter failures are the known environment gaps
  (strace, Ubuntu-pinned SPIR-V tools, Metal on macOS).

Verify55 predates everything merged after `8faf96dea`: generic class drop
(FEL-3160), the temporary free fix (FEL-3167), the borrowed-unwrap fix
(FEL-3162), and the dns, safetensors, map and IO migrations. Verify56 must
be the first verify that includes them; no issue they touch may close
before it passes.

### Work on agent branches, not merged

None of these has passed acceptance on its own build; each needs a build and
its contract scripts before merging.

| Branch (worktree) | Head | Contents |
|---|---|---|
| `safety/accept-r1` (`seen-ms-accept-r1`) | `33b7623b5` | Closure capture by reference (FEL-3159). Capturing closures are allowed only as borrowing Seen call arguments. The errdefer slot no longer leaks between functions. Build 27 passed block_closure_local_frame and parallel_for. |
| `safety/r6-dev2` (`seen-ms-r6dev2`) | `cbf21b598` | r5 and r6 checker work: E_UNKNOWN_METHOD and E_BINDING_UNKNOWN (FEL-3164), E_REGION_EXPLICIT_FREE, the Link Copy-result fix, Map.values snapshot ownership, `?` partial move, the Map+StringHashMap E_TYPE_BOUND fix, the native-hashmap checker fix, a dead `resolver` reference in local_types, plus r7's explicit-type-argument footprint, cast and region-contract commits. |
| `safety/stdlib-mig-a` (`seen-ms-stdmig-a`) | `731020074` | async.task_group migrated again with its nullable core. The uncommitted async_io_d/f, gpu_runtime_f and safetensors script flips and the worker_contract fixture fix wait for their scripts to pass. |
| `safety/cg2` (`seen-ms-cg2`) | `a1abf35ba` | partial-moves fixture aligned with O7. An uncommitted borrow_checker change (about 150 lines, cg3's footprint-scan work for the io_f compile blowup) is unreviewed. |
| `safety/lex1` (`seen-ms-lex1`) | `b1d6e26a7` | Created for the UTF-8 character literal fix; no commits yet. |

## Current verification boundary (2026-11-14)

The migration list has 349 entries: 264 compiler modules and 85 stdlib
modules. Complete acceptance, full bootstrap, the approved seed refresh,
benchmarks/corpus and three-platform certification remain pending. These
receipts do not authorize issue closures or release certification.

Work stopped at the owner's request on 2026-11-14 after the reviewed repair
cohort was committed. No rebuild or diagnostic run remains active. The next
step is a fresh detached verification build including that cohort; Verify50
has not been created or launched. The latest source changes have static
preflight and independent review, but no rebuilt-compiler execution evidence.

- Verify40 (`1007f8ba`) compiled and linked all 528 modules in 1237 seconds
  and passed hello. Its diagnostic compiler SHA256 is
  `e3e24df6cb4ad4170c67f6915e062922e752ebe9210b0ba4dcb12f6b024795e5`.
  Unsupported-throw acceptance passes English and Spanish after the Option
  graph correction. Acceptance then stopped at malformed lexer literals:
  AddressSanitizer reports 239,921 bytes leaked in 542 allocations. This is
  a failed verification run. A complete strict check of its 21-module lexer
  graph reported 36 ownership errors, all in release compatibility. The other
  four excluded modules had no diagnostics in that check. Compatibility owner
  transfers are repaired in source; the five graph exclusions remain until
  a fresh strict check and sanitizer run establish actual cleanup.
- Verify40's unchanged synthetic footprint check passed with a peak RSS of
  13,177,796 KiB. Memory is not fixed. A bounded sample of the first global
  footprint scan stopped after 20,000 allocation calls: 70,266,178 of
  87,779,364 requested bytes came from tracked footprint unions. Requested
  bytes are not retained memory. Lazy union construction now avoids repeated
  prefix copies and substring allocations; Verify42 establishes the lower
  peak above. This synthetic result does not certify main-graph memory.
  The first measurement launch failed before compiler execution because this
  host lacks `/usr/bin/time`; subsequent valid measurements use Python `wait4`.
- Verify41 (`5aa9459a`) passed semantic checking and generated/optimized all
  528 modules, then failed linking: the footprint union called the source-only
  `StringBuilder_appendSlice`, excluded from the compiler import graph. No
  fresh candidate or memory improvement was established. The caller now uses
  the checked runtime slice bridge already used by the JSON parser.
  Verify42 (`8894d010`) compiled and linked all 528 modules in 1172 seconds
  and passed hello. Its diagnostic compiler SHA256 is
  `9a975bba6aaa98b7b2c6d5b707ac8aef19934134e52ccc2d5c225e773853b129`.
  Acceptance failed with exit 134 in the compatibility owner roundtrip:
  canonical manifest bytes failed to parse. Its subsequent complete strict
  lexer graph check passes. The unchanged synthetic peak fell to 854,900 KiB
  from Verify40's 13,177,796 KiB (about 93.5% lower); aggregate cgroup peak
  was 884,629,504 bytes with no OOM events. The subsequent profile phase
  stopped before compilation because the private diagnostic runner nested
  different named scopes. It supplies no profile result. The full compiler
  strict check finished at 4,129,000 KiB peak RSS, aggregate peak
  4,260,679,680 bytes and no OOM events. It reported 87 errors in the main
  module, then stopped that semantic worker; this is not a complete audit of
  dependency modules. Four-profile validation remains pending. The
  actual aggregate scope is 16 GiB,
  zero swap, 24 tasks with serial workers. No migration entries were removed.
- A bounded debugger probe using Verify40 reproduced construction failure
  in `core/error.seen`: temporary registration was active at depth 16/floor 0
  when staging `Vec<SeenError>`. Claimed records still occupied several slots.
  The source now gathers exact slot high-water and typed spill requests while
  assembling each function body, then emits the requested storage in its entry
  block. Nested state and chronological cleanup are preserved. Review caught
  and repaired an independent flattened-body String leak while compiler drop
  remains off. Verify43 at fixed `7b1db862` includes the ledger, source visibility,
  coroutine register-order and retry-safe release fixes; it excludes that later
  String cleanup and the new counted synchronization state. It compiled/linked
  all 528 modules in 1148 seconds and passed hello. Its diagnostic compiler
  SHA256 is `547e575ab94688c7b653a70838e19c87f3106f23c4d3e14ed72853f2f581efad`.
  Acceptance failed at the same canonical compatibility parse. A runtime-only
  debugger probe of the exact Verify42 fixture confirms its first JSON key is
  falsely rejected as exceeding 67,108,864 bytes. Retained IR reads both native
  StringBuilder fields through a one-word unknown layout; a provenance-checked
  native layout correction is integrated; Verify44 stopped earlier in acceptance, so its runtime result remains unverified. The exact-entry construction
  regression compiles with Verify43 but fails at runtime with a null method
  receiver; its 2450-drop and exact-byte assertions remain unverified.
  The actual aggregate cap is 16 GiB, zero swap, 24 tasks and serial workers.
- The subsequent source cohort replaces duplicate executor owners with actual
  nullable owner slots and checked Link observers. Coordinator arrays live
  in stable storage, and submission/wait callbacks execute outside storage
  pins. Spawner destruction now retires its executor attachment through the
  same idempotent cleanup used by explicit release. Repeated lifecycle tests
  retain exact warmed allocation, live-Link and native-resource baselines.
  Result-returning release methods now retire resources without conditionally
  consuming their wrapper; callers free the valid retired wrapper after success.
  Canonical cleanup preserves active Join abandonment and recursive pool shutdown.
  Independently counted Barrier, WaitGroup, reduction and shared atomic state is
  integrated in source with exact native wrapper/generation/kind authority and
  matching mutex-held views. Native55 at `b1bfa49f` passed the full native
  executor suite in plain, UBSan and ASan configurations, including counted
  Sync state and cross-thread retirement, under an actual 8 GiB cap, zero swap,
  24 tasks. Native54 first exposed an oracle initialized at 1 while expecting
  600 increments; only that new counter's initial value changed to 0, preserving
  exact 600 and the original Core controls. Generic Queue source now uses typed owning state and independently counted
  Core leases; its complete cleanup and Source execution remain unverified.
- Verify44 at detached `24c5bee2` compiled and linked all 528 modules in
  1170 seconds and passed hello under an actual 16 GiB aggregate cap, zero swap,
  24 tasks and serial workers. Its diagnostic compiler SHA256 is
  `312927f23f79c5216d9f674c4de5b8b5030e24e7d69865d07094a1bbe2644258`.
  Acceptance failed in its first allocator OOM compilation: erased Array cleanup
  emitted an invalid empty LLVM type inside `Result_releaseContainer`. Exact
  physical-name membership and an erased descriptor cleanup guard are corrected
  in source. This failed run supplies no later acceptance result.
- Verify45 at detached `0cc01123` compiled and linked all 528 modules in
  1179 seconds and passed hello under a read-back 16 GiB aggregate cap, zero
  swap, 24 tasks and serial workers. Its diagnostic compiler SHA256 is
  `a7e39c0ac24b0c6f8e93dca4db023d138e3ee8c0745da0043c98073697318c13`.
  Acceptance stopped in the first allocator OOM compilation: concrete generic
  revalidation treated canonical `AllocError` and `Result` identities as local
  import names and reported unknown types. Source `441be17f` checks canonical
  identity before lexical lookup and preserves declaration kind and arity
  checks. That correction awaits fresh executable verification.
  The snapshot includes declared Source Option storage, concrete queries and
  factories, nullable ABI normalization, Array widths and owning Data transfers.
  Later structural nullable cleanup, raw nullable method-return lookup,
  order-independent generic constraints and stale test repairs are outside
  this snapshot. Typed function-value calls, closure production and String
  count transfers are being aligned before the next detached build. No later
  acceptance result or migration removal is established by this failed run.
- Verify46 at detached `044b00c6`, admitted as `run.tKSTIr`, used a
  read-back 16 GiB aggregate limit, zero swap, OOM group control, 24 tasks and
  serial workers. Offline Go inputs have a SHA receipt. Production ABI
  preflight and both static safety contracts pass. The snapshot adds canonical
  generic revalidation, structural nullable cleanup, concrete callback calls,
  typed closure producers, declaration-backed function-item inference, Copy
  count adapters, lexical function-result loans and owning filesystem extraction.
  Independent review covers the call, closure, adapter and loan-tracking changes;
  all 528 modules compiled and linked in 1201 seconds and hello passed.
  Acceptance stopped after lexical validation of the first allocator fixture:
  concrete generic AST ownership was consumed before ABI preregistration.
  The diagnostic compiler SHA256 is
  `7d7224806570c81bb47a8ecf13fef98229b0e7eff9b864905ea290ad0af6c5f5`.
  A keep-going inventory executed 46 failure events through Gate A on that
  exact compiler/source under an independent 16 GiB scope (`run.xImO6m`), then
  stopped on the known missing-strace prerequisite. A separately receipted
  diagnostic continuation (`run.JKLpiO`) ran later gates without
  repeating that executed prefix. Both retain fail-closed containment. These
  disjoint diagnostic runs supply no complete acceptance pass. The continuation
  was intentionally stopped at the owner's request with 136 recorded failure
  events; this is neither an OOM result nor a completed inventory. Events include
  repeated wrapper failures and are not distinct defect counts.
  The standalone Win64 test-helper ABI setup, canonical static
  constant declaration filtering and concrete SIMD provider ownership corrections
  are outside this snapshot and require later verification. The class accounting
  fixture now separately asserts the documented 96-byte physical pool slot and
  exact 88-byte/alignment-8 LLVM allocation and free requests; its baseline,
  allocation-failure and sanitizer checks remain required. These later changes
  have static checks and review, with executable evidence pending.
- Verify47 at detached `43920e40`, admitted as `run.b8MTXI` with a
  read-back 16 GiB aggregate cap, zero swap, OOM group control, 24 tasks and
  serial workers, was intentionally stopped before producing a candidate:
  Verify46 exposed a generic AST replay defect whose correction is absent from this snapshot.
  The next build must include its correction. Its offline inputs have a SHA receipt. This snapshot includes
  the post-46 Win64 helper, static-constant collector, concrete SIMD providers
  and class accounting checks. It also retires the Safetensors fixture's final
  Result owners: the 411 leaked wrappers in the old ASan witness account exactly
  for 78,912 bytes in 1,644 native Array allocations. Borrowed tensor geometry
  remains metadata-owned; only its Result storage is retired before closing the
  file. All original assertions and sanitizer gates remain required. This is a
  source correction awaiting execution, with no strict geometry-API migration
  or complete leak-freedom claim.
- Verify48 at detached `d5f355c1`, admitted as `run.ebI5vJ`, used read-back
  16 GiB aggregate memory, zero swap, OOM group control, 24 tasks and serial
  workers. Its offline inputs have a SHA receipt. It includes the concrete AST
  rematerialization and exact own-class factory replay corrections, native Array
  descriptor identity independent of payload closure, and generic dynamic-trait
  and callback-convention token boundaries. Retained nested-array, native LTO
  and region-baseline failures map to that shared descriptor regression;
  all 528 modules compiled and linked in 1192 seconds and hello passed.
  Its diagnostic compiler SHA256 is
  `855dde52d1e871b337213c9a1505a396db8671b2070940f3ad3886b2eb984b06`.
  Acceptance progressed past allocator OOM, then failed in the parser fixture:
  release compatibility revalidation reports unknown hosted concrete Result
  identities. This new boundary is under investigation. A separate keep-going
  inventory (`run.ChlxVX`) used this exact compiler/source with matching
  read-back controls. Allocator OOM, nested Array optimized/UBSan/ASan lifetime
  coverage and native ThinLTO host features passed. The inventory was intentionally
  stopped at the owner's request after 19 failure events. Its retained boundaries
  include hosted type visibility, raw nullable storage cleanup, narrow scalar
  field call ABI and stale syntax expectations. No complete inventory or
  region-baseline result is established.
- Verify49 at detached `9409e308`, admitted as `run.PlfZBG` under separately
  admitted matching controls and receipted offline inputs. It additionally
  preserves nullable defaults through validation, both metadata-registration
  paths and zero-word emission; preserves parsed alias target root nullability;
  and resolves declared generic method results for chained receivers. Imported,
  nominal-shadow, inherited/alias and live-borrow controls are wired. Independent
  static review, production ABI preflight and both static safety contracts pass;
  all 528 modules compiled and linked in 1189 seconds and hello passed.
  Its diagnostic compiler SHA256 is
  `3546d4ad4877d87f3c9878f67beab9d254525064798e62a4c34b84fded0f0062`.
  Acceptance failed at the same hosted Result visibility boundary as Verify48.
  A separate focused defaults run (`run.60ODJS`) progressed through same-module,
  cross-module and stdlib byte defaults under fast/release profiles, then failed
  semantic checking of the nullable alias default. That alias case remains open;
  the cohort is not certified. Both builds recorded zero OOM events. The
  temporary list stays at 349.
- Later test-only repairs escape literal opening braces inside generated Source
  strings, preserving the intended program bytes. Physical layout tests now
  give each owning registry installation an independently collected registry
  from the same parsed program, preserving canonical identity and layout
  assertions. Independent review and static checks pass; these test changes
  are outside both Verify48 and Verify49 and await a later fixed build.
- The final reviewed source cohort binds selected hosted generic uses to their
  exact declaration owner without changing physical symbols, gives declared
  method results precedence over bootstrap fallback tables, releases mixed-graph
  raw nullable storage without dispatching payload cleanup, and coerces proven
  physical scalar field reads to the declared call ABI. Added regressions retain
  nominal/shadow, collision, null/header and argument evaluation controls.
  The parser trace contract now asserts the actual raw nullable identity.
  ABI preflight, static inference/ownership contracts and diff checks pass;
  runtime and fresh compiler verification remain pending.
- Native56 at `b4ccc49b` passed the complete native executor suite in plain,
  UBSan and ASan configurations under an actual 8 GiB cap, zero swap and 24 tasks.
  A separate translation unit defines strong nominal Option query symbols beside
  the reserved nullable helpers and verifies both families. This proves the
  native symbol isolation on Linux; changed Source code still needs execution.
- The strict Verify43 lexer fixture compiles its 21-module graph but exits 139
  before tokenization. An exact-binary debugger trace and retained constructor
  IR show a Source `Option<SeenError>` containing a nullable header, while its
  generated cleanup interprets that header as the direct SeenError payload.
  Constructor allocation also differs from the cleanup allocator. Source Option
  and raw nullable identities, declared construction, queries, extraction and
  cleanup are now corrected together in source and await a fresh compiler. None, String, physical
  Data, borrowed views and explicit Option<Link> remain required controls.
- Array descriptor recognition exposed element operations that still guessed an
  erased word's width. Source corrections now demand concrete generic bodies
  for swap, get, push, pop, set, insert and remove, and emit typed element loads.
  Static ABI checks pass. Inline Data replacement and producer ownership transfer
  are also corrected in source; all changed Source runtime profiles remain pending. The release gate still fails with 349
  exclusions and the temporary migration mechanisms; no exclusions were removed.
- Verify39 (`78173d5a`) compiled and linked all 528 modules in 1193 seconds
  and passed hello. Its diagnostic compiler SHA256 is
  `ed43369f9b9dfd48ddfbdfea5f15b5d28e62421b9d06c82ca781523655428132`.
  Acceptance progressed beyond the Lexer failure and stopped in
  `core/error.seen`: `seenFailure` did not infer ownership of its stored
  `Option<Int64>` parameter. The focused run passed allocator OOM, imported
  function/method collision and transitive-memory controls. It also found
  layout fixture ownership errors and native nullable-return failures; the
  fixture transfers and native word extraction are corrected in source and
  require a newer compiler. The keep-going diagnostic audit is complete with exit 1:
  it recorded 97 failure events across 33 phase labels, including a broad setup
  label and repeated wrapper failures. These are not counts of distinct failing
  tests. Its multilingual runtime suite passed 66 tests with none failed or skipped.
  Many failures share defects repaired in later source; no unchanged rerun is warranted.
- The strict Verify37 compiler audit completed 230 probes, all failing, then
  the main-module convention worker hit the 16 GiB cap. Parts 6 and 7 are
  incomplete. Bounded debugger evidence locates growth in global footprint
  scanning: one scan grew from 2,111,564 to 5,934,580 KiB while retaining only
  96,260 bytes of alias roots and about 121 KiB of effect text. Allocation-free
  membership tests and a generation counter now replace repeated padded-list
  copies and whole-root fixed-point serialization. A real check-mode memory
  regression is wired; fresh executable measurement remains necessary.
- Native53 at `7cfaf92e` passed plain and UBSan controls in a verified 8 GiB
  cgroup (zero swap, 24 tasks), including transfer at full Join binding-table
  capacity, identity reuse and callback teardown. These C-level results do
  not certify the pending Source Join/Spawn ownership implementation.

- Verify24 (`b693229c`) compiled in 1070 seconds and passed hello, then failed
  acceptance because native `Vec_drain` also received a source definition.
  Dispatch, source-body filtering and declaration scanning now share the same
  Vec method authority; fresh executable confirmation remains necessary.
- Verify25 (`6bb42349`) failed during compiler construction after 1057 seconds.
  A metadata hoist typed an integer declaration index as String, producing
  invalid LLVM. The index is corrected in `7ac5b4d0`. No candidate or acceptance
  certification came from this run.
- Verify26 (`9c391bcb`) completed all 527 IR/optimization jobs, then failed
  linking after 1044 seconds: `JsonValue_set` referenced `ownershipReplace`,
  which the pinned builder had not lowered. No fresh candidate came from this
  run. `7f34436b` replaces that call with constant-time Array owner transfers.
- Verify27 (`1ad39f37`) failed after 1090 seconds: LLVM rejected two new
  cleanup helpers' calls to `substring` without the required end argument.
  `8cab71fc` corrects both calls. Verify28 (`1e1a32c5`) was intentionally stopped
  because it contained the same known defect; its cancellation exit is not an
  out-of-memory claim. Neither run produced a fresh candidate.
- Verify29 (`b2d4541b`) completed all 527 IR and optimizer jobs, then failed
  after 1074 seconds: the pinned builder emitted a word-valued generic
  `Result.intoOk` call for the SHA digest's String payload. No candidate came
  from this run. `b0bacdd1` uses an owned foreign bridge that consumes the
  actual boxed or inline String representation and the complete Result.
- Verify30 (`ec3ff396`) completed all 527 IR/optimizer jobs but failed linking
  after 1130 seconds: eight modules referenced the source-only
  `destroyStringBuilder` wrapper excluded from the compiler import graph.
  `7ebac7e4` binds those consuming sites directly to the real owned C bridge.
- Verify31 (`8fd876ae`) compiled and linked in 1081 seconds and passed hello.
  Its diagnostic compiler SHA256 is
  `9f4212f977c55e9363aa75722754b49ee38304d21272bb772b2c30054ab3bb66`.
  Acceptance first stopped because the function-body parser lost a try/catch
  node and reported an unknown catch binding. `aeace9c0` repairs that path.
  The all-group diagnostic run recorded 31 failures before stopping with status
  126 at accelerator Gate A's missing strace observer. Its retained prerequisite
  evidence identifies an environment failure; no isolation or acceptance pass
  is claimed. The remaining groups require independent runs.
- The complete strict stdlib audit against Verify31 ran all 124 probes:
  7 passed and 117 failed. Five individual modules passed (HashMap, HashSet,
  Vec, env and inference span), plus two family probes. The five individual
  source hashes still match and their entries have been removed together;
  execution and bootstrap certification remain separate. The qualified compiler audit
  completed parts 0–5 and 25 probes in part 6, with no passes. Its next probe,
  the complete main-module closure under strict rules, reached the 16 GiB
  cgroup limit and was killed with status 137. The system journal confirms
  an OOM kill and 16 GiB peak. Part 6 is incomplete and part 7 did not run;
  no entries are removed from that incomplete audit. Serial frontend isolation
  had excluded compiler-source graphs, retaining their full ASTs. `222a3f54`
  now isolates those parses too, with actual runtime fork availability checked
  by `e67de97c`; the memory regression explicitly requests serial execution.
  Static checks pass; peak-memory confirmation needs the next compiler.
- Verify32 (`4d19592d`) emitted all 527 modules, then failed LLVM validation
  after 1116 seconds. The new ordered-map helper had not been seeded through
  the entrypoint's direct bootstrap imports or curated schedule. The pinned
  builder treated its String return as an external integer return.
  `602f456e` adds both graph edges and preflight requirements; mutation controls
  confirm the preflight rejects either missing edge. No candidate came from
  Verify32.
- Verify33 (`602f456e`) discovered all 528 modules, then stopped after 174
  seconds in semantic checking: the pinned builder required unsafe access to
  the new helper's compiler-global owner. `e1218bee` passes the owner explicitly
  from its caller. Current implicit thread-local source semantics and the
  pinned builder's older behavior remain distinct; no annotation was added.
- Verify34 (`e1218bee`) compiled all 528 modules and linked in 1135 seconds,
  then passed hello. Diagnostic compiler SHA256 is
  `0d7ec11b928dc6a9c70ab819b43237d995d70799201193eca3d1f4a34468561a`.
  Acceptance first stopped in the allocator small-budget fixture: imported
  `AllocError` had no exact registered physical layout. `f31761fd` preserves
  actual ClassNode owner/layout metadata across declaration and emission
  phases and resets it with the compilation registry. Static review and ABI
  checks pass; this change needs a newer executable.
- The native nullable owning-handle bridge passed plain, UBSan and ASan at
  `ff9b0f58`, including heap, pool and regional headers, invalid preconditions,
  independent payload survival and exact allocation baselines. JSON parser
  owning extraction is now wired to that bridge; source execution is pending.
- Native continuation validation at `2a594217` exposed a cold Link arena
  baseline in its test. After warming that retained arena, the expanded run
  at `e681dabd` reached a regional destruction-order assertion failure. Its
  oracle incorrectly queued public wrappers rather than private finalizers.
  `f04e7236` corrects that protocol without changing the expected order; plain,
  UBSan and ASan then pass, including cycle, queued-alias, unrelated-region,
  live-parent, Link and exact baseline controls. The run peaked at 211420 KiB
  in its verified 16 GiB cgroup. Compiler phase lowering still needs a fresh
  compiler run.
- Verify35 (`b0bada90`) was intentionally stopped with status 137 before
  compiler construction: the pinned builder skips new reserved-prefix extern
  declarations. This is cancellation, not an OOM result. The runtime capability
  now uses an ordinary C export so the pinned declaration path can emit it.
  The canceled run used a read-back
  verified 16 GiB cgroup with zero swap, 24 tasks and serial workers. It
  includes imported class identity lifetime, native JSON owning extraction,
  ordered cleanup continuations, finite selected-child guards, completed
  prefix field clearing, Data positional constructors/default rollback,
  forwarded result inference and serial frontend AST isolation. Eight existing
  offline archives were copied and hash-checked into the admitted run cache.
  A regional outside-child partial-inline lifetime case remains under
  investigation separately; no complete partial-region claim follows.
- Verify36 is building detached `d3f8532e` with the same verified limits and
  pinned builder. It uses the bootstrap-discoverable runtime export and fails
  closed on convention worker, summary I/O or scratch setup failure. Eight
  existing archives are hash-checked in its admitted isolated cache. Source
  constructor review also found a non-Copy earlier field consumed by a generated
  default; that edge is being repaired separately with negative controls.
- The nullable-view header cohort and ordinary inline Data user-destructors
  are integrated for verification. Data flag frames now include actual
  destructor heap paths, including explicit canonical `drop()` calls. Region
  controls preserve the existing R5 rejection of region-created user-drop
  types and test legal `outside {}` construction. Inherited dynamic cleanup
  is joined for review, with concrete allocation, partial-field and exact
  generic-body demands. A further build is held while the iterative chain
  cleanup is repaired to preserve declaration-order effects through an
  explicit continuation worklist. Nominal type classification after physical
  layout normalization is also under review.
- Canonical class identities now bind to actual registered physical layout
  rows, with ambiguity and missing identity diagnosed rather than lowered to
  fabricated integer fields. A later instance-method correction also selects
  native symbols through proven physical owners. The latter requires a newer
  snapshot than Verify33. Header-only external metadata still needs actual
  owner identity rather than a leaf-name guess.
- The remaining acceptance groups are running independently against Verify31.
  Missing foreign-call unsafe blocks found by the strict stdlib audit have
  been bounded at their Steam, Win32 and UWW wrapper call sites. These source
  changes have static checks only; no migration removal or platform execution
  is claimed.
- The String Result bridge passed plain, UBSan and ASan runs in both String
  modes at `af745222`, including heap, pool and regional headers, independent
  String counts and allocation baselines. These are C contracts; generated
  SHA behavior still requires a new compiler build.
- Native HashMap capacity construction passed plain, UBSan and ASan at
  `a3efa983`. Expanded regional tests then exposed error-envelope allocation
  after speculative bump storage, followed by geometric chunk admission for
  tiny metadata. Source fixes reserve the result envelope first and permit
  an exact-size chunk when preferred growth is denied. The expanded suite
  passed plain, UBSan and ASan at `ec3ff396`, including all four layouts,
  real regional allocation failures and unchanged rollback assertions. Denial
  controls first consume already-reserved chunk tail so the intended new
  allocation actually faces the budget. Generated helper behavior and the
  later coherent 48-byte source declaration still require fresh verification.
- Native Value contracts at `6de0e0bd` passed plain, UBSan and ASan for immediate
  regional destruction, recursive remaining-field cleanup, exact typed validity
  keys, queued-callback suppression, normal cleanup without extra validity
  records, and allocation baselines. Generated whole-local projected transfers
  and full Data user-destructor activation remain unverified.
- Native C runtime container contracts at `9c391bcb` and `f68f7205` passed UBSan
  and ASan, 19,870,567 checks each. The later snapshot also exercises the new
  `seen_sb_free_owned(i64)` entry alongside pointer-based destructor glue.
  Foreign declaration checks reported zero prototype mismatches. An older Seen
  candidate supplied containment provenance only; these are C verification.
- A separate pinned-builder compatibility probe at `f68f7205` stopped on newer
  Vec `Copy` constraint syntax during lexical validation. It did not reach the
  changed StringBuilder or JSON lowering and provides no executable proof.
- Native Value contracts at `1ad39f37` and `2d1d9c63` passed plain execution,
  UBSan and ASan. They exercise region-lived validity with distinct typed
  callback identities and dropped drain suffixes after helper frames return,
  including initialized zero values, consumed prefixes, and allocation counts.
  Generated Data user-destructor activation remains unverified and disabled.
- Native C contracts at `33e5b87d` passed plain, UBSan and ASan for Value layouts,
  coroutine routing, Map/Vec fallibility and String lifetimes. These receipts
  do not establish generated behavior for later snapshots.

All 124 full-closure strict stdlib probes completed for candidates22,23 and24
(104 individual,19 family,one combined), with the old test override unset.
Each run had one passing probe (`collections.vec`) and123 semantic failures,
with no resource failures. Unique positioned diagnostics fell3008→1404→1209.
These reductions expose shared causes; they do not establish successful
migration of additional modules. The24 snapshot predates the JSON tree,
StringBuilder and JsonBuilder repairs listed above.

The full compiler baseline collected all eight matching part receipts and all
273 planned probes:264 individual,eight family,one combined. All failed;
257 reached coded source/strict diagnostics, while16 stopped on import or
wrapper-cycle reachability. These are complete probe records, not273
independent defects. A separate V2 runner uses project-qualified imports and
non-shadowing wrapper names. It has not run on a fresh matching candidate yet.
The earlier34-module batch stopped137 after33 results and remains incomplete;
no entries were removed or unchanged retries made from that resource stop.

Fresh24 keep-going acceptance completed with failures and exposed additional
concrete roots: missing empty
String default arguments shifted a following Bool into the wrong ABI position,
corrupting two regional callback names; concrete Result specialization lost a
caller-defined payload's module identity. Both have source fixes and controls.
The Go package tests initially stopped because their isolated module cache was
empty. An offline rerun at `f68f7205` passed module verification and every package
client test using copies of the exact existing dependency archives. Later
builds receive the same archives in their own isolated artifact directories.
The Arabic control fixture used a reserved binding and is corrected without
changing its expected output. A pinned-builder executable control confirmed that its `unsafe` body executes;
the separately approved frozen-seed refresh remains outstanding.

Value/coroutine/physical inline-owner lowering remains incompletely verified.
Inline Data with user-defined destructors still needs coherent live-state,
overwrite and full temporary cleanup, including legal explicit destruction of
inline fields in ordinary classes. Inherited owning upcasts also need concrete
allocation and destructor identity. Borrowed nullable payloads need distinct
wrapper-header ownership, retained payload and nested-header roots. LIFO defer
effects and consuming nullable extraction now have integrated checks, lowering
and fixtures awaiting a fresh executable compiler. Ordinary unwrap remains a
read-only query. Full nullable
view and user-destructor activation remain gated on their complete contracts.
A strict fresh24 probe accepts a direct regional nested-field transfer, so
regional cleanup validity must outlive the helper's stack frame.

The corpus retains concise inferred sources. Benchmarks require a fresh
compiler,CPU2,at least five samples,strict floating point and Zig ReleaseSafe;
there are no new integrated measurements. Strace installation and native Metal
checks remain owner-dependent. The Arch SPIR-V pin mismatch stays recorded
without changing the pin. Nothing has been pushed, merged to main or published.

## Resumed integration (2026-11-13)

All previously ahead safety branches are integrated. The detached `9f95134f`
compiler built all 527 modules and passed its native hello smoke test. Its
SHA-256 is `3854be762a58a8d506a1f2d450f78508511746aaa193f351cd145abad05b306f`.
Verify-tier acceptance remains in progress; this is not a release certification.

A separate detached snapshot at that same source commit ran 24 strict stdlib
import checks with the global test override unset and only each candidate's
migration prefix enabled. Three modules passed: `platform.darwin.window`,
`ffi.cinterop`, and `simd.dispatch_plan`. Their unchanged sources now leave the
list. One of the other checks used a fixture named `secret.seen`, which shadowed
its `import secret` and correctly triggered a cycle diagnostic. Repeating that
check with an unambiguous fixture name passed; the unchanged `secret` facade
also leaves the list. The remaining count is 723. Twenty candidate checks have
source diagnostics retained for migration. These checks establish semantic acceptance only;
whole-program automatic drop and native regressions still need verification
after the remaining imported modules are migrated.

Followup fixes include Result collection payload detachment, structural generic
type substitution, and consuming filesystem/compute wrapper transfers. They
require a compiler built from their later fixed snapshot before verification.

The next detached compiler, `0d2a25ce` (SHA-256
`d0f1b5e998f22cdf90b63f6677f43d7bfe847b3ebe15a164e5efb55e8fb264f8`),
built successfully and passed smoke. Repeating the 24 strict checks gave 14
passes and 10 failures. Ten additional unchanged modules now leave the list:
`fs.types`, `compute.device_info`, `compute.limits`, `compute.error`, `compute.resource_ranges`, `simd.dot_contract`, `io.buffered`, `json.strict`, `collections.linked_list`, `core.result`. The remaining count after that batch was 713.
Native ownership checks and full acceptance are still pending. Failed checks
include unresolved consuming Result operations and reference roots, which must
be fixed in the compiler rather than annotated away in these modules.

## Procedure

- One merge commit per branch, in dependency order. After every merge that
  touches `compiler_seen/src`, a capped `seen check
  compiler_seen/src/main_compiler.seen` runs with the stage builder.
- Milestone builds go through the shared build queue in a detached snapshot
  worktree (`seen-ms-integration-build`, `seen-ms-integration-buildC`), so
  integration can continue while a build waits for a slot.
- Contract scripts run in one queue ticket through
  `safe_rebuild.sh --regression-script` with
  `.seen/agent-tools/integ/run_contracts.sh` (local helper, not committed).

## Round 1 (2026-11-12)

### Branches merged

| Branch | Merged commit | Round-2 re-merge |
|---|---|---|
| safety/design | b157f5ac | |
| safety/ergonomics | a6b98ac1 | |
| safety/foundation | d95d804c | fb1afe76 |
| safety/runtime | fcb309f9 | |
| safety/perf | 4e387cc8 | |
| safety/ownership | 57336614 | 937235b0 |
| safety/borrow | b550313b | d00d6dd6 |
| safety/inference | a9e92fb8 | 7cd25f7f |
| safety/unsafe | a4237c5b (WIP tip) | f7cfd4dd |
| safety/nulls | 9cb5d790 | 1a1cd678 |
| safety/bounds | 56b675b3 | 31bb9bbc |
| safety/drop | 1479058b | |
| safety/values | ce4ec61f | 852fa02d |
| safety/links | c78377a6 | |
| safety/regions | d5c373cf | 2ba495d2 |
| safety/parser | 1b7a183a (+1) | |
| safety/concise | a1f47ebd | 1bb35875 |
| safety/stdlib | c7f989b9 | a83a8670 |
| safety/corpus | b37d33ff | |
| safety/bench | a64c895c (already in perf) | |
| chore/test-ci-audit | 1f8659a4 | 6d7fd129 |

Milestone tags: `integ-milestone-A` (foundation through bounds, plus the
overlap-panic fix), `integ-milestone-B` (+ drop, values, links, regions),
`integ-milestone-C` (everything; moved to each round's tip).

### Overlaps resolved (one implementation kept)

| Bug fixed more than once | Kept | Dropped |
|---|---|---|
| own:/ref: parameter prefix stripping in codegen | borrow 527c9a0b (also covers ir_type_mapping) | drop 3c37d28d (its test kept) |
| `--help` probe in the safety mode contract | foundation d95d804c | borrow 0b1e6d2e, unsafe 71af193c |
| struct literal into `T?` fields | nulls (FEL-3121 boxing) | drop's boxOptionLiteralFieldState runs only where nulls declined (per-field guard; it double-boxed) |
| region/link runtime vs pool fast path (seen_runtime.c) | both: perf owner-slot HashMap headers outside regions, runtime routing inside; destroy/release through seen_pool_free(map, 48) | runtime/drop `free()` of the header |
| convention reading layer in the reference check | inference accessors (I3) | borrow b8cebf49 bc*ConventionOf |
| caseless struct-literal type names | borrow/parser dd9f7212 | concise 1846e6c5 |
| `seen_borrow_panic_overlap` | runtime (seen_link.c) | borrow's weak copy in seen_runtime.c (redefinition in one translation unit) |
| builtin accessor/store classification | ownership_rules.seen (drop, shared) | borrow's identical copy |
| tests/p2/test_null_safety.seen rewrite | nulls | corpus (stores null in a non-nullable field) |
| release gate "other SEEN_INTERNAL_* switch" check | foundation fb1afe76 | nulls' older section 2b |

### Integration fixes made here (not owned by a single branch)

- `generateMethodCallCoreState`: drop's method-call wrapper calls links'
  link-aware lowering when link lowering is active.
- Exit paths run link pin releases / drop edge work before region frame
  exits.
- Null-object check before the bounds check and before inline index reads
  (bounds' inline path loaded the length of a null array).
- `resultMayBorrowParametersWithReceiver()` is on: borrow F6a and
  inference F6b are both merged.
- Unmigrated list: a module is off when unsafe or stdlib took it off.
  746 entries after round 2.

### Milestone A (quick build of integ-milestone-A)

Compiler built (677 s). Quick Stage-1 acceptance stopped at its first test:
`seen_project_transitive_memory_regression.sh` (FEL-1547/1548), duplicate
symbol `replace` (core.option fallback vs str.string). Fixed by ownership
f83a3657, merged in round 2.

Contracts with the milestone A compiler:

| Contract | Result | Owner / cause |
|---|---|---|
| seen_safety_mode_contract | FAIL | duplicate `replace` (ownership, fixed f83a3657) |
| seen_safety_ownership_contract | FAIL | default_copy.seen: `use of undefined value '@__default'` (ownership; to confirm on the branch) |
| seen_safety_borrow_contract | FAIL | contract greps seen_runtime.c for seen_borrow_panic_overlap; the one definition is in seen_link.c (borrow: look in seen_link.c too) |
| seen_safety_inference_contract | PASS | |
| seen_unsafe_enforcement | PASS | |
| seen_safety_defaults_contract | FAIL | null_index: SIGTRAP instead of the null PANIC (nulls x bounds ordering; integration fix in round 2) |
| seen_float_strict_contract | PASS | |
| seen_bounds_default_contract | FAIL | "fixed-width reads still go through seen_arr_get_element_ptr": stale contract script in the milestone A snapshot; integration HEAD has bounds' corrected grep |
| seen_safety_syntax_contract | FAIL | greps `error[CODE]` but diagnostics are ANSI-coloured (parser; also with the parser's own dev compiler) |
| seen_owned_resource_contract | PASS | |
| seen_runtime_containers_contract | PASS | |
| seen_link_runtime_abi | PASS | |
| seen_safety_migration_release_gate | FAIL (expected) | in the capped scope `git grep` cannot create threads (pids.max=24), so switch findings are lost (foundation) |
| drop/values/links/regions/concise contracts | not in milestone A | |

e2e: the run inside the focused-regression scope was killed (exit 137) when
the e2e runner opened its own 16 GiB memory scope; e2e is run on its own
instead (see milestone C).

### Milestone C (quick build of snapshot ac6d24cc)

Compiler built (738 s). Quick Stage-1 acceptance passed the FEL-1547/1548
graph and Option layout checks, then failed at
seen_safety_mode_contract: seen_std/src/memory/allocation.seen fails the
unsafe rules (E_UNSAFE_REQUIRED at lines 52, 86, 115, 122, 126; module
taken off the list by stdlib only). Owner: unsafe.

Contracts with the milestone C compiler (snapshot predates the null-check
reorder, the drop/inference fix e9f3ef4c and foundation 0df38121):

| Contract | Result | Owner / cause |
|---|---|---|
| seen_safety_mode_contract | FAIL | memory/allocation.seen unsafe (unsafe) |
| seen_safety_ownership_contract | FAIL | partial_move_branch.seen moves a String field; String is a value type (E6) now (ownership: use a class field) |
| seen_safety_borrow_contract | FAIL | still greps seen_runtime.c for the overlap panic (borrow) |
| seen_safety_inference_contract | FAIL (abort) | accessor_results.seen prints 104 then "Seen pool release size class mismatch": inferred borrowed result dropped as an owner (drop) |
| seen_unsafe_enforcement | FAIL | memory/allocation.seen (unsafe) |
| seen_safety_defaults_contract | FAIL | null_index SIGTRAP; fixed by the null-check reorder after this snapshot |
| seen_float_strict_contract | PASS | |
| seen_bounds_default_contract | PASS | |
| seen_auto_drop_contract | PASS | |
| seen_string_value_contract | FAIL | drop_probe.seen calls extern seen_memory_used_bytes outside unsafe (values: @safe on the pointer-free extern) |
| seen_link_contract | PASS | |
| seen_safety_region_contract | FAIL | tests/memory/test_region_baseline.seen calls seen_region_scope_depth / seen_memory_used_bytes outside unsafe (regions) |
| seen_safety_syntax_contract | FAIL | extensions_en: trace of Box_get lacks 'generics=[ T ]' (parser) |
| seen_concise_syntax_contract | PASS | |
| seen_owned_resource_contract | PASS | |
| seen_runtime_containers_contract | PASS | |
| seen_link_runtime_abi | PASS | |
| seen_safety_migration_release_gate | FAIL (expected) | 746 listed modules, list section, SEEN_INTERNAL_MIGRATION_CHECK |

Pass: 8 of 17 (gate excluded).

Safety corpus (old sources, before corpus 31ef2d41): bugs 23 rejected /
2 trapped / 2 undetected, but 11 controls rejected; safe 0 of 10. The
corpus branch's own run of the rewritten sources on this compiler (834b0c03)
measures bugs 21 rejected / 3 trapped / 1 undetected (int_overflow) /
1 NOBUG, 24 of 27 controls passing, safe 2 of 10.

e2e (milestone C compiler, run as its own focused regression under
safe_rebuild): TOTAL 66 passed, 0 failed, 0 skipped (six languages).

### Verify tier

First attempt (tip ec96fa53): stopped in the verify-tier prebuild gates
(15 s), before any compile. `check_codegen_abi_boundaries.py` reported
14 errors, fixed here:

- StatementNode.bindingKind (parser df4036cc) missing from the codegen
  known-struct tables (5 sites): 7b8b16cd.
- Driver locals initialised with a string literal need `: String` (old
  bootstrap may lower them as i64): nulls 1e4ed530 (5), foundation
  37260325 (1), concise e71d51f7/8e290610 (2), links eca3362e (1):
  d8381864.

Second attempt (7b8b16cd, includes round 4): prebuild gates ok (26 s),
verify compile ok (755 s), Stage-1 acceptance failed after 293 s: the
FEL-1547/1548 graph and Option layout contracts passed, then
seen_safety_mode_contract stopped on memory/allocation.seen
(E_UNSAFE_REQUIRED). Fixed by unsafe d66aee18, merged in round 5.

Third attempt (round-5 tip 1d0629a6): prebuild gates ok (26 s), verify
compile ok (757 s), Stage-1 acceptance failed after 360 s:
seen_safety_mode_contract, ownership-rules double free
(OwnedFrontend_release -> FrontendAllocationOwner_release ->
seen_pool_release_owner): observer-based allocation owners free a HashMap's
storage, and perf's owner-slot release frees it again (perf).

Fourth attempt (a039691b, builder seen-integ-oomfix): stopped by the memory
guard's machine-wide available-reserve check (state=reserve_limit, own
cgroup peak 10.4 GB, no OOM events) while 5 builds ran; not a compiler
limit. Attempt 4b (2a0e190a, 3-slot queue): prebuild gates ok, verify
compile ok (1336 s, cgroup peak 11.3 GB), Stage-1 acceptance failed after
790 s: ownership-rules now passes (perf 5ca6cf8d); safety-interfaces
(compiler_seen/tests/safety_stub_interfaces.seen) assigns the mutable
global g_failures outside unsafe (foundation/unsafe).

Attempt 4c (f3c2d5f6 + stub test fix): verify compile ok (1565 s);
acceptance passed safety-interfaces, stopped on the safety-mode fixtures
(Parcel() without its required field, concise E_MISSING_FIELD), fixed in
c741608b. Attempt 5 queued on c741608b with a keep-going acceptance run in
parallel.

### Self-host memory (compiler built by an integrated compiler)

The milestone C compiler compiling compiler_seen/src/main_compiler.seen
(527 modules) was killed at the 16 GiB cap. Trace (mem_used): module
discovery 0.39 GB, declaration scan 1.25 GB, convention inference ok at
1.89 GB (8068 slots), then killed before the first Pass 1b module. Cause:
conventionTableText built the exported table with `text = text + ...`;
the compiler's unmigrated runtime keeps every intermediate String.
Replica of the loop: 16,451,440 kB peak; with a StringBuilder: under 8 MB.
Fixed in ef9ec606 (owner: inference to adopt). The fixed compiler
(builders/seen-integ-oomfix, sha256 6825389b...) compiling the same sources:
module discovery 0.40 GB, declaration scan 1.30 GB, convention inference
1.95 GB (8112 slots), lexical semantic check 1.31 GB, generic aggregate
preparation 7.61 GB (highest recorded); reached Pass 2b 150/527 before
the probe's own 1500 s timeout, no memory kill.

Parent mem_used per phase self-building a039691b (outside the guard,
SEEN_TRACE_BUILD; all three builds succeed):

| Phase | old builder | seen-integ-oomfix (before) | built from f3c2d5f6 (after) |
|---|---|---|---|
| declaration scan | 1.41 GB | 1.30 GB | 1.30 GB |
| convention inference | - | 1.95 GB | 1.96 GB |
| lexical semantic check | 1.41 GB | 1.31 GB | 1.31 GB |
| generic aggregate preparation | 4.99 GB | 7.61 GB | 2.86 GB |
| cache hashing | 5.55 GB | 8.19 GB | 3.45 GB |
| IR generation (527 modules) | 6.04 GB | 8.68 GB | 3.94 GB |
| link (end of build) | 6.24 GB | 8.86 GB | 4.13 GB |
| peak tree RSS (parent + forked worker) | - | 17.79 GB | 8.81 GB |

Generic aggregate preparation runs the codegen declaration pass for every
module in the parent; that pass grew funcBorrowParams and funcParamCountArr
quadratically. 2a0e190a (convention marks in a hash set) and f3c2d5f6
(parameter counts, default arguments, generated definitions) replace them;
Pass 2 stays flat (+0.5 GB over 527 modules). Published builder:
builders/seen-integ-memfix (sha256 eb2abcb6e8e775c2...), built from
f3c2d5f6.

### Release-gate failures at the integration tip (round 2)

Run outside the capped scope:

- 746 modules on the unmigrated list; the list section exists.
- `SEEN_INTERNAL_MIGRATION_CHECK` override (stdlib) in safety_mode.seen.
- `SEEN_INTERNAL_UNSAFE_AUDIT` (unsafe) in lexical_semantic.seen.
- `SEEN_INTERNAL_UNMIGRATED_TESTS` in the runners and contract scripts.
- `SEEN_INTERNAL_SAFETY_DEV` (nulls) and `SEEN_INTERNAL_BOUNDS_CHECKS`
  (bounds): removed by nulls 1a1cd678 and bounds e2d8e65d; no longer
  present.

### Notes

- links b2412fe9 (real layout sizes for classes with vector or 128-bit
  fields; fixes a heap overflow) has been in the integration tree since
  round 1, so milestone C and later builds include it. Watch drop glue,
  value classes and region routing for size/alignment effects.

### Open cross-branch issues (routed by the coordinator)

| Issue | Owner |
|---|---|
| StringBuilder.view() strings under refcounted values | values (852fa02d merged in round 2) |
| drop glue for @linkable classes (free via seen_link_free) | drop |
| nulls/bounds private gates | nulls, bounds (both landed) |
| borrow callee-cache declaredRef, shared builtin list | borrow (both landed) |
| @safe on perf's seen_sb_* externs | unsafe |


## Resume on 2026-11-13

The owner lifted the pause. The shared queue is restored, still with three
slots, the 23 GiB admission threshold and 90-second start spacing. Its existing
build entry can select verify/full with `SEEN_QUEUED_REBUILD_TIER`; the default
remains quick. No main merge or publication is authorized.

All original ahead branches from the handoff are integrated through c32e6ebe.
The unmigrated lists were reconciled by retaining every independent migration:
727 entries remain. The ten temporary stdlib receiver decorators are removed;
receiver conventions must come from inference.

Merge resolutions preserve both reserved-name checks and block lambdas,
implicit generic receiver parameters and prelude injection, and defer cleanup
before link releases, value drops and region exit. The duplicate Option-member
fix is retained once. The own-receiver and StringBuilder view fixtures run
again. Five new driver String locals have explicit ABI types.

Additional integrated fixes through 4ba31686 cover declared generic field names
without rebuilding the entire metadata table per lookup; nested generic return
resolution and typed array-data/fill results; read-only wrapper queries with
trusted declaration provenance and explicit-convention precedence; early return
snapshots and consuming Result propagation; payload detachment before recursive
container cleanup; Win64 aggregate-copy alignment; relocated package-symbol
fixture setup; and stable deterministic bounds diagnostic paths. The added
contracts exercise the production paths and are registered with acceptance/CI.

Evidence is deliberately separated:

- ABI preflight passes after every integration merge.
- Pinned-builder source compatibility checks pass through c32e6ebe. The first
  strict check stopped at the older builder's missing convention-summary
  directory; current source fixes that driver path. Compatibility checks use
  the temporary test default and do not prove new safety behavior.
- Subsequent merge compatibility checks run in fixed detached snapshots under
  `seen-ms-check-*`, using the pinned memfix builder. They do not substitute
  for a compiler rebuilt after the final source commit.
- A fresh detached compiler from 69e64ff7 (SHA-256
  `21f4fb13ce279da63ca608dbe3c8a99f441a4c0d628f57b9e4262c76ce75d594`)
  passes its build, hello smoke and nine native rooted-result/repeated-query
  tests across fast, release/ThinLTO and ASan. Its broad quick acceptance was
  deliberately stopped incomplete. Later propagation fixes are not in it.
- The package-symbol relocation failure is reproduced absent/present source
  context; the fixed fixture passes both cases with the same compiler.
- The old-builder two-builder run completes 42 measured compiles but stops
  before tamper checks on absolute bounds-source paths in native artifacts.
  The production certifier independently rejects authentic signed evidence
  with a changed root. Fresh compiler verification of the path fix remains.

Next is the verify-tier integrated snapshot, keep-going acceptance, then full
bootstrap fixed point. The release gate still fails on the 376-module list and
internal migration/test/audit devices. No release certification is claimed.
strace remains an owner-installed environment prerequisite; the pinned Arch
SPIR-V mismatch and Mac Metal checks retain their handoff classification.

A second strict batch with the same fresh compiler checked 50 additional stdlib modules: five passed and 45 failed. Source hashes still match for `compute.resource_provider`, `io.completion_types`, `accelerator.cuda.error`, `framework.vdom_lite`, and `graphics.shader`; those five entries were removed. The remaining list has 708 entries (592 compiler and 116 stdlib). These are semantic checks; execution and recursive cleanup of the full dependency closures remain pending.

The remaining 61 previously unchecked stdlib entries were then checked with the same fixed compiler and per-module strict override: ten passed and 51 failed. Unchanged passing sources (`fs.path`, `framework.middleware`, `simd.dot_clock`, `time.time`, `process.process`, `platform.linux.evdev`, `security.enclave`, `graphics.gpu`, `framework.hotreload`, `collections.byte_buffer`) were removed. The list now has 698 entries: 592 compiler and 106 stdlib. The complete stdlib candidate inventory has strict diagnostic evidence; dependency closure execution is still pending.

The first compiler-module batch checked 50 small modules with a fresh fixed compiler and strict per-module overrides: 44 passed and six failed. Of the 44 passing sources, 43 hashes still match integration and their entries were removed. `codegen.ir_array_scalar_emit` changed after the snapshot, so its entry is retained for a fresh check. The negative diagnostics in `codegen.gpu.scalar_support_plans` confirm that the override reaches compiler module bodies. The remaining list has 655 entries (549 compiler and 106 stdlib). No fixed-point or native execution claim follows from these semantic checks.

The fresh compiler from `2fc2c0e6` checked eleven targeted stdlib modules: `uww.fixed` and `core.option` passed with unchanged source hashes and were removed. Nine checks failed; several stop in the strict `core.error` dependency because its stored nominal Option argument has not inferred ownership. That batch left 653 entries (549 compiler and 104 stdlib).

The second compiler-module batch checked 100 remaining modules from detached
`e87a2d19` using the compiler built after that snapshot (SHA-256
`47a8830825d2fe5f8a31536ee90a5ca073b772167619973f79f6719dc4f5f429`).
The global test exemption was unset; each target had the strict migration
prefix override. There were 67 passes and 33 failures. All 67 passing source
hashes still matched integration, so their entries were removed. Evidence is
`run.hF5nt4/stdlib-migration-batch.GmBJ45/receipt.json`. The remaining list has
586 entries: 482 compiler modules and 104 stdlib modules. The failures remain
listed. These checks establish semantic coverage, not native dependency
closure, a passing integration verify, or a bootstrap fixed point.

The third compiler batch checked 100 additional modules from detached
`c6fa26a8` with its freshly built compiler (SHA-256
`d7fe8d6694aebe6e22a83e141b854c11bed0d0d3b22b0440e19e969d48774441`).
The global test exemption was unset and each target used only its strict
migration prefix. There were 51 passes and 49 failures. Fifty passing source
hashes still matched integration and their entries were removed;
`codegen.ir_method_fastpath_emit` changed and stays listed. Evidence is
`run.vlZVHH/stdlib-migration-batch.ofJInK/receipt.json`. The remaining list has
536 entries: 432 compiler modules and 104 stdlib modules. This is semantic
check evidence; native execution, full dependency cleanup and bootstrap
certification remain separate requirements.

The fourth compiler batch checked 100 previously unchecked modules from the
same fixed `c6fa26a8` source and compiler, again with the global test exemption
unset and only the target strict prefix forced. Sixty passed and forty failed.
Fifty-six passing source hashes still matched integration and were removed;
`codegen.ir_codegen_type_state`, `codegen.ir_method_builtin_type_infer`,
`codegen.ir_decl_runtime_memory` and `codegen.ir_collection_dispatch` changed
and remain listed. Evidence is
`run.39s9sz/stdlib-migration-batch.LFOmLI/receipt.json`. The remaining list has
480 entries: 376 compiler modules and 104 stdlib modules. The result remains
semantic check evidence, without native or bootstrap certification.

The fifth compiler batch checked 100 further modules from the same fixed
`c6fa26a8` source and compiler under the same strict target rules. Sixty-three
passed and thirty-seven failed. 57 unchanged passing source hashes were
removed; `codegen.ir_assignment_coerce`, `codegen.ir_decl_runtime_primitives`, `codegen.ir_class_constructor_gen`, `codegen.ir_vec_dispatch`, `codegen.ir_class_type_decorators`, `codegen.ir_call_args` changed and remain listed.
Evidence is `run.b5klpJ/stdlib-migration-batch.9pzDu5/receipt.json`.
The remaining list has 423 entries: 319 compiler modules and 104 stdlib
modules. This is semantic check evidence; native execution and bootstrap
certification remain pending.

The sixth compiler batch checked 100 previously unchecked modules from fixed
`c6fa26a8` source and compiler with only each target strict prefix forced.
Fifty-six passed and forty-four failed. 47 unchanged passing source hashes
were removed; `codegen.ir_decl_runtime_collections`, `codegen.ir_method_call_plan`, `codegen.ir_class_method_gen`, `codegen.ir_method_return_type_collections`, `codegen.ir_method_fastpath`, `codegen.ir_module_emit`, `codegen.ir_method_gen`, `codegen.ir_method_array_mutator_emit`, `codegen.ir_method_finalize` changed and remain listed.
Evidence: `run.udpw9D/stdlib-migration-batch.w4ijLJ/receipt.json`.
The remaining list has 376 entries: 272 compiler and 104 stdlib modules.
These are semantic checks; execution and bootstrap certification remain separate.

## Removed stale migration identities (2026-11-13)

Eight list entries named source files already deleted by `981f2221`: five
release modules (`artifact_pins`, `gate0_certification`, `program_artifacts`,
`program_reproducibility`, `reproducibility`) and three testing modules
(`benchmark`, `fuzz`, `leak`). No source or import references remain. Removing
these obsolete identities leaves 368 entries: 264 compiler and 104 stdlib.
This is list reconciliation, not eight newly passing strict checks.

## Strict stdlib audit removals (2026-11-13)

Verify31's diagnostic compiler checked all 124 probes from fixed `8fd876ae`
with the global test exemption unset and the complete `seen_std.src` prefix
forced strict. Five individual modules passed: HashMap, HashSet, Vec, env and
inference span. All five current source hashes match their receipt, so their
entries are removed. Evidence is
`run.oM3xhh/stdlib-migration-full.QXkR2s/receipt.json`. This leaves 363 entries:
264 compiler and 99 stdlib. The two family passes duplicate env/span and do
not count as additional modules. This is semantic migration evidence; complete
acceptance, native behavior and bootstrap certification remain pending.


## Strict stdlib audit with the newer candidate (2026-11-13)

The fresh Verify34 compiler checked all 124 fixed-source stdlib probes from
`e1218bee`: 26 passed and 98 failed. Nineteen individual modules passed; five
were already removed. The remaining fourteen current source hashes match
exactly, so BTreeMap, Secret, SHA-256, fs.file, io.file, stdio, float_format,
Steam, steam_wrapper, Win32, reactor, SIMD IR types, String and UWW mod are
removed from the list. The seven family passes are duplicates. Evidence is
`run.rT8cXd/stdlib-migration-full.vKgexb/receipt.json`, compiler SHA256
`0d7ec11b928dc6a9c70ab819b43237d995d70799201193eca3d1f4a34468561a`.
This leaves 349 entries: 264 compiler and 85 stdlib. These are strict semantic
checks, without native cross-platform or bootstrap certification.


## Integrated compiler and native runtime checks (2026-11-14)

Verify36 at `d3f8532e` compiled all 528 modules, linked, and passed hello-world.
Stage-1 acceptance then stopped because the compiler segfaulted while compiling
the checked allocator OOM fixture. This remains a failed integration gate. The
candidate SHA256 is
`df0810a319e4743a7a564edee8000b57a5ce1d5f651c7d4ecb3d6109d7963575`.
The run used a verified 16 GiB aggregate memory limit, zero swap and 24 tasks.

Native44 at `afedf0bc` passed the expanded regional partial-field and destructor
frame tests under plain execution, UBSan and ASan. Native45 at `94b474ab` passed
the bounded executor lease, native thread adapter, platform and concurrent
allocator tests under the same three configurations. These are native C runtime
checks; the executor source migration and newer compiler changes still need
fresh Seen execution. The temporary migration list remains at 349 entries.

The Verify36 crash was traced to address-of lowering: the final nullable
class field was dereferenced instead of returning its storage slot. The
current lowering now distinguishes intermediate receivers from the final
field. JSON extraction uses a header-only native transfer compatible with
the pinned builder; it leaves the emptied header valid for ordinary cleanup.
Native46 at `5ca4871e` passed both nullable transfer forms and their invalid
preconditions under plain execution, UBSan and ASan.

Native47 at `cc6fe54d` passed executor mutex/condition guard lifetime checks,
including thread identity, busy release and timeout rollback. Native48 at
`ea887cf3` also passed actual Link-allocation rejection, including dedicated
segments and other-thread/retired storage, under all three native profiles.
These changes remain separate from the pending executor source migration.
Verify37 at `cdcf43b5` compiled and linked all 528 modules and passed hello,
then failed acceptance on the small-budget allocator fixture with
`E_TYPE_LAYOUT_IDENTITY` for `AllocError`. Its compiler SHA256 is
`3d61becadbaca3798773f19d3113c0bc4978bc3b70937a8809fa513d365f94fe`.
A serial debugger run confirmed that graph layout replay created duplicate
canonical owners under the last scanned module. Layout replay now retains
its snapshot's exact canonical identity; graph layouts are prepared before
root-first module declarations so imported parent descriptors exist first.
Verify38 at `0eb0fc1e` completed all 528 compiler modules, optimization and
linking in 1242 seconds, then passed hello. Its diagnostic compiler SHA256 is
`1c57244860f806005e14ac99a94136ee346b417957f403608d5970df7ddd3f78`.
Acceptance stopped in `parser_try_catch_fields`: `Lexer.tokenize()` returned a
borrow of its token field to a consuming parser. The source now transfers that
array and leaves an empty field; a repeat-tokenization regression preserves the
first result independently. This source fix awaits the next fresh compiler.
The run used the same verified 16 GiB/24-task containment.

The complete strict stdlib audit with Verify37 ran 98 probes from that fixed
snapshot: 85 individual modules, twelve families and the combined closure.
All 98 failed. No entries were removed; 349 remain (264 compiler, 85 stdlib).
The full compiler audit and keep-going core acceptance are still running.
The remaining failures include source owner transfers and shared compiler
causes; probe counts are not counts of independent defects.

Native49 at `1b2e5fc5` passed the existing-lease lock/view/unlock/wait protocol
under plain execution, UBSan and ASan, including wrong-thread and busy-release
checks. Its verified aggregate scope used 16 GiB, zero swap and 24 tasks.
Scheduler ticket transfer and diagnostic cleanup changes are integrated;
Context, Join and synchronization wrapper migration remains incomplete.

New source fixes after the Verify38 snapshot preserve I/O counter ownership
across a busy close, detach process/JSON payloads before consuming calls,
respect declared methods on nominal user `Array` classes, and retain normalized
`Option<T>` parameter spelling before closed identity publication. The nominal
Array defect was confirmed in Verify37 IR: an eight-byte user class was passed
to the native array deallocator. These later changes have static preflight
coverage and existing executable regressions, but await a compiler rebuilt
from their source. No full acceptance or bootstrap fixed point is certified.


## Latest focused verification (2026-11-14)

The focused Verify38 run passed allocator OOM behavior, the imported-function
and method collision regression, and the complete transitive compiler-memory
regression. The latter compiled the actual 50-module graph in serial mode and
completed its release thin-LTO run within the fixture's 7 GiB bound. This
confirms the earlier canonical layout and serial frontend isolation repairs
for those cases; complete strict compiler closure remains a separate audit.

Four focused gates failed. A layout unit retained a global registry view across
its next reset; its two cases now run in separate function scopes. Copy-parameter
analysis used the reserved keyword `effect` as a local; the binding is renamed.
The queue field-path fixture duplicated a unique node owner; its tail now holds
a generational Link. These three source repairs await fresh verification.
The return-snapshot gate exposed a remaining open-generic receiver ownership
registration gap: inference correctly marks `Result.releaseContainer` as owning,
but code generation omits the receiver owner because its erased class has no
concrete drop kind. A debugger confirmed that exact mismatch. Its fix remains
under review; unknown generic cleanup must continue to fail closed.

Native50 at `8f0f3637` passed bounded executor worker/context capabilities,
actual OS-thread identity, nesting, rollback and forged/wrong-thread controls,
plus platform and concurrent allocator tests, under plain execution, UBSan and
ASan. These are C runtime results. Source Context/Join and synchronization
ownership migration remains incomplete. No entries have been removed from the
349-module temporary list since the previous recorded removal cohort.


## Verification continuation (2026-11-14)

Verify39 is running detached `78173d5a`. Its admitted run is `run.6qzblN`,
with a read-back 16 GiB aggregate limit, zero swap, 24 tasks and serial workers.
It includes terminal cleanup proof for open generic owning receivers, independent
filesystem Path wrappers, exclusive capability retention for named ref results,
nested error-union owner normalization, and Source executor Core/Context leases.
The latter still has separate Join/task transfer and submission-error contract
work outstanding; its presence is not a completed async migration claim.

Native51 at `04fe2953` passed plain execution, UBSan and ASan for exact cleanup
callback authority, same-address reuse during an in-flight finalizer, and the
existing worker/platform/allocator controls. Native52 at `bcb377e8` passed the
new Join binding identity and address-reuse controls under the same profiles.
A later allocation-free canonical Join-destruction transfer is not included in
Native52 and still needs its own verification with the Source Join cohort.

The strict compiler37 audit completed six parts and 25 probes of part six:
230 completed failures, followed by an OOM kill at the complete main-module
check. Its 16 GiB scope was killed with status 137; the system journal records
that result and peak. Part six is incomplete and part seven did not run.
Kernel evidence attributes approximately 15.95 GiB to the isolated convention
worker and 1.14 GiB to its parent. Declaration collection completed, but the
main-module convention summary was not written. The check-path worker's growth
is under investigation; no unchanged retry or higher cap is authorized by this
receipt. The passing 50-module compile-memory test is a different code path.


## Verify50 to Verify52 (2026-11-15)

Verify50 (`faebd318`) compiled in 1117s. Its acceptance stopped after 27
failures in clusters: the compatibility leak, JSON aliasing, hosted
`Option` drop glue, narrow-field ABI, Option/Result fallback names, partial
moves, move-only extern arguments, a link double free and Result contracts.

Verify51 (`b775f084`) compiled in 1170s and passed hello. Keep-going
acceptance recorded 23 failures, then hit the 14400s tier cap during
accelerator gate B (status 124), so gate C and later checks did not run.
Gate A is status 126 because strace is not installed (an environment gap).
Every failure has an owner; most were fixed after the snapshot.

Verify52 (`46aca027`) compiled in 1190s and passed hello. Its built-in
acceptance stopped at the compatibility round-trip leak (a fix is pending
verification). Keep-going acceptance for Verify52 is running. The keep-going
copy keeps every registered check, including the link memory accounting
contract that the Verify51 copy had dropped.

Merged since Verify51: the lexer migration, hosted Option drop glue, runtime
string layout, the `?` leak fix, `T?` wrapper release, generic method
specialization, closure parameter inference, non-ASCII type names, prelude
shadowing, static calls by declaration, `ref x = owner` as a borrow, and the
link unwrap fix. The temporary migration list holds 296 modules.

## Verify52 result and merges after it (2026-11-15)

Verify52 tested 46aca027 with keep-going acceptance (`--group all`, verify
tier, 14400 s cap). It hit the cap (status 124) in
seen_win64_string_abi_contract, so 61 of 148 acceptance scripts never ran.
It recorded 37 failures, including the gate A environment gap (status 126,
no strace). The new ones were async_io_f, gpu_ir_d, fs_close_error,
fs_file_ownership, generic_reprc_abi, return_snapshot,
stdlib_value_migration, generic_field_values, the safety ownership and
region contracts, result_repr_c_literal, repr_c_aggregate_array_push,
class_destruction_accounting, auto_drop and stdlib_module_check_sweep.
sha256_file_ownership and link_contract passed where Verify51 failed.

Gate B failed quickly this time instead of timing out. r5 traced the
slowdown to two causes and fixed both: a link-only convention walk that ran
over every module of an old-style graph (f6a0727e), and a foundation move
check rejection of gpu_ir_clone.seen (bb7dbe9d).

The team was cut from seven agents to three, matching the three build
slots. The retired agents' branches were merged after their handoffs:
- 50bcc0e4: stdmig-a f38b4f17, specialized generic copies infer their own
  parameter conventions.
- 571b8dca: safety/accept-r4 (r7). Conflicts in Result.setOk/setErr and
  __FileError: both sides fixed the same leaks; integration's version kept.
- bdef08e7: safety/accept-r3, native factory owners and user type shadowing.
- f4a4e865: safety/accept-r5; ea685bd3 deletes an accidentally committed
  trace log named `1`.
- e4bb1a99: safety/accept-r6 (r8), owned receiver inference from field
  consumption, nominal Option destructors in effects, cast moves.

Acceptance cannot finish within one 14400 s cap, so Verify53 (10d25402)
runs each acceptance group as its own capped run.

## Verify53 core rerun and Verify54 setup (2026-11-16)

The Verify53 core group (snapshot 10d25402) reran with the standard 16 GiB caps from 20:07 to 00:10. It hit the 4-hour tier cap at the CLI thread admission check, which needs a provisioned TSan SDK manifest. It recorded 33 failures. Most were fixed by merges after 10d25402 (generic conventions, owned receivers, R5 region drops, O7 field moves, Option dispatch). The core tests after that point did not run.

Verify54 snapshots 245d8470e (restarted after the jitObj gate fix; the first attempt at ce8135fdf failed its prebuild gate). Two changes in its keep-going copy (diagnostic only, not in scripts/):
- Core runs as three capped runs (core-a, core-b, core-c), so each fits the 4-hour cap. The test list is unchanged.
- The copy is derived fresh from the current acceptance script. Verify50 to Verify53 had silently dropped seen_narrow_scalar_expression_abi, because each copy came from the previous one. It runs again in Verify54, along with seen_run_jit_thread_local.

The CLI thread admission stop is an environment gap, not a compiler defect. The finite TSan SDK (scripts/install_finite_tsan_sdk.sh) builds against the Ubuntu-pinned LLVM 20.1.2 at /usr/lib/llvm-20. This Arch host has LLVM 23.1.4 and no llvm-20, so SEEN_TSAN_SDK_MANIFEST cannot be provisioned locally. scripts/provision_ci_host.sh provisions it on the CI host. Like the SPIR-V pin, it is left alone and certified on the pinned host.

The Verify53 gpu-emitter rerun ended at 03:54. Gate A stopped at the known strace gap (126). In gate B:
- PTX a, b, c and numeric passed.
- AMDGPU failed with "LLVM library unavailable", the pinned LLVM 20 gap.
- SPIR-V failed with "official executable digest differs", the Ubuntu pin.
- Metal failed with "official executable unavailable", which is checked on the Mac.
- One real failure: metal_b's synchronization_contract.seen:39 was rejected with E_OWNERSHIP_POSSIBLY_MOVED. The loop passes `module` and `options` to a helper that only forwards them to buildGpuArtifact, so they should be borrowed. That inference predates the borrow-default merges after 10d25402. Verify54 rechecks it.

Verify54 build: the compiler built (sha e336e39a) and passed the smoke test. The build's own Stage-1 acceptance failed only on the safety mode contract ("default-borrow-unmigrated was accepted"), which has failed since r1's build 15. Core-a finished with 10 failures:
- Checker, routed to r2:
  - safety mode, borrow (nullable_view_callback_result) and inference (scoped_nested_global_receiver) contracts.
  - stdlib_string_io_cycle: moving `this.value` out of an owned receiver at option.seen:43, 50 and 55.
  - return_snapshot: `Ok` type arguments and unresolved local.
  - fs_file_ownership: unresolved `unwrap()` receiver type.
  - generic_field_values: a compiler test touching the held LocalTypeEnv migration. r2 reports before changing anything.
- Codegen and runtime, routed to r1:
  - fs_close_error: exceptional close retained Seen resources.
  - generic_reprc_abi: fails under ASan.
  - stdlib_value_migration: undefined Result_isErr, Result_unwrap and Result_unwrapErr at link.
- The snapshot predates r2's 147dfe39d merge, so some checker items may already be fixed.

Merged stdmig-a bddd20345 (ccd879d0b):
- 64167d75e boxes a canonically spelled class by its physical row.
- 156b81961 links a caller-owned timestamp pool into the Vulkan command graph.
- The native inventory was regenerated.
- On stdmig-a's b16, gate C runtime_a_vulkan and runtime_h pass. runtime_f now fails on a byte-accounting leak in plain mode. That leak and the async_io_d, io_overlap and stress join-bind failures are stdmig-a's next items.
- Anyone who lands extern changes must rerun scripts/check_native_inventory.py --write.

Verify54 finished at 15:49 (snapshot 245d8470e, compiler e336e39a). Failures per group:

| Group | Failures |
|---|---|
| core-a | 14 |
| core-b | 15 |
| core-c | 15 |
| io-simd | 5 |
| async | 8 |
| regressions | 5 |
| gpu-runtime | 1 (gate C) |
| gpu-emitter | 2 (gates A and B) |

- Every failure was routed to r1 (codegen and runtime), r2/r3 (checker) or stdmig-a (stdlib). Most are already fixed on those branches, and many are merged here since the snapshot.
- New issues opened: FEL-3159 (closures that capture locals) and FEL-3160 (generic classes with drop(), including the missing field glue behind the executor and pool leaks).
- Gate A stopped at the known strace gap (126).
- Gate B's failures are environment gaps only:
  - AMDGPU: LLVM library unavailable (LLVM 20 pin).
  - SPIR-V: official executable digest differs (Ubuntu pin).
  - Metal: official executable unavailable (checked on the Mac).
  - PTX and the GPU IR children pass.
- metal_b's E_OWNERSHIP_POSSIBLY_MOVED in synchronization_contract, seen on Verify53, is gone.
- Gate C failed only on children already owned: runtime_b/e/g by r1, runtime_f by stdmig-a.
- The CLI thread admission stop remains the TSan SDK environment gap.

Shared cause found while routing: SEEN_INTERNAL_UNMIGRATED_TESTS turns automatic drop off for the whole program, so an explicit free() of a migrated stdlib owner runs neither its drop() nor its field glue. Decision: run the affected contracts with the switch unset and migrate their test sources, removing each one from the switch list.

Merged since the snapshot:
- stdmig-a: bddd20345, 8cd053295, 28337522a, 2dea53224, 5f96fd01e, f3ff1f1f9, 4f4612cf1, ca0a6634c, 3a1845abf (check-clean).
- r2: b165e08e4, 00214f52b, 1444200f9 (consuming extraction, marked WIP).
- The Filipino language pack: 3080b7d8b.

r2's context ran out, and r3 continues its checker queue on safety/accept-r2. Verify55 starts once r1's build 22 head is merged.
