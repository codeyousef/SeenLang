# Bootstrap System

The Linux-contained cross-host build and signed publication sequence is in
[Three-platform release procedure](releasing-three-platforms.md). Do not infer
that a native macOS build has the Linux hard-scope controls described below.

Seen is self-hosted: a known-good Seen compiler builds the next compiler, then
that compiler builds the compiler again. The rebuild is accepted only when the
new stages verify correctly.

## Stages

1. **Stage 1**: frozen bootstrap compiler.
2. **Stage 2**: current source compiled by Stage 1.
3. **Stage 3**: current source compiled by Stage 2.
4. **Verification**: Stage 2 and Stage 3 outputs must match the expected
   fixed-point checks used by `scripts/safe_rebuild.sh`.

## Key Files

| File | Purpose |
|------|---------|
| `bootstrap/stage1_frozen` | Known-good bootstrap compiler |
| `bootstrap/stage1_frozen.sha256` | Integrity hash for the frozen compiler |
| `compiler_seen/target/seen` | Verified compiler output |
| `target/release/seen` | Release copy of the verified compiler |
| `scripts/safe_rebuild.sh` | Guarded staged rebuild |
| `scripts/seen_prebuild_gates.sh` | Early source/IR prebuild gates |
| `scripts/fix_ir.py` | Frozen Stage-1 IR compatibility adapter; never a production compiler path |

## Safe Rebuild

The temporary bootstrap source view is byte-identical to the checkout. It can
replace the live compatibility manifest with the immutable manifest paired to
the frozen compiler and can provide a symlink-free package layout, but it does
not edit Seen source. Every copied source file is checked with `cmp`; a mismatch
fails the rebuild. Production source rewriting and documentation-body stripping
are forbidden.

The frozen seed retains its immutable v2 compatibility manifest even after a
seed refresh. `safe_rebuild.sh` clears the frozen-compatibility marker from the
caller and restores it only for the exact hash-pinned Stage-1 invocation. That
invocation uses the v2 object-cache namespace; the Stage-2 compiler it produces
and every ordinary compiler command use the live v3 namespace. The guarded
invocation receives the already-built, version-matched package helper because
the refreshed seed enforces the same package-client coupling as production.
Stage 2 is then bound to the live checkout root for its Stage-3 build, so its
v3 compatibility validation cannot accidentally reuse the seed's v2 manifest.

`scripts/safe_rebuild.sh` has three tiers:

| Tier | Purpose | Output |
|------|---------|--------|
| `--tier quick` | Cache-enabled developer rebuild with smoke checks only. | `compiler_seen/target/seen-dev` |
| `--tier verify` | Cache-enabled production rebuild with prebuild gates, smoke checks, and targeted compiler checks before install. | `compiler_seen/target/seen` and `target/release/seen` |
| `--tier full` | Cold staged bootstrap verification requiring byte-identical Stage 2 and Stage 3, their smokes, and canonical acceptance. This is still the no-argument default. | `compiler_seen/target/seen`, `target/release/seen`, and a full-release stamp |

### Hard-containment contract

Do not run a compiler, rebuild, package-helper build, optimizer, linker, or
build-capable test without an aggregate kernel-enforced memory boundary around
the whole process tree. A per-process `ulimit` is only a secondary defense: it
does not stop many children from exhausting the host together.

On Linux, a supported rebuild must create one transient user-systemd scope
around the entire post-namespace rebuild and read back all of these controls
before starting any compiler or helper build:

- `memory.max` is a positive value no greater than the requested aggregate cap;
- `memory.swap.max` is exactly `0`;
- `pids.max` is a positive value no greater than the requested `TasksMax`.

The automatic aggregate cap is the minimum of 60% of total memory and currently
available memory after retaining a 10%-of-total system reserve. The main
compiler VMEM and allocation limits equal that live-derived cap; a caller may
request a smaller value but never a larger one. The optimizer's secondary
per-process limit is the minimum of 10% of total memory, half the aggregate
cap, and 2 GiB.
New scope admission rounds aggregate and compiler VMEM ceilings down to whole
host kernel pages before exporting allocation budgets. Caller-supplied limits
remain upper bounds; the allocator budget is clamped to the admitted main limit,
and no limit is rounded upward to make a receipt pass. Existing scopes retain
their actual kernel limits and are verified rather than rewritten.
Build tiers size `SEEN_JOBS`/`SEEN_OPT_JOBS` from the verified aggregate cap:
one serial build (`SEEN_REBUILD_BASE_PEAK_KB`, default 13 GiB) plus
`SEEN_REBUILD_JOB_PEAK_KB` (default 1.5 GiB; 5 workers measured 14.1 GiB against a 12.3 GiB serial peak) per further worker, at most half
the CPUs, and the scope task ceiling grows by 24-task groups (at most four) to
admit them. Regression scripts default to one worker. `TasksMax` stays 24 per
workload. `ulimit -v` and the userspace RSS observer run inside that
scope as early-warning and per-process defenses; neither replaces the cgroup.

### Parallel Stage-1 acceptance groups

`scripts/seen_stage1_acceptance.sh --group all --parallel N` (or
`SEEN_ACCEPTANCE_PARALLEL=N`, or `auto`) runs independent acceptance groups
concurrently. The default stays serial. Parallel groups share the **same**
verified aggregate cgroup: no cgroup is created, `memory.max` is not raised,
and `memory.swap.max` stays `0`. The total memory of all groups combined
therefore stays within the one aggregate cap (for example 16 GiB), so a
parallel run cannot take memory from other work on the host.

- N is reduced to `floor((memory.max - margin) / budget)` and to
  `floor(pids.max / 24)`. Below two, the run is serial.
- Admission: a group starts only when the scope's unreclaimable memory
  (`anon + shmem + kernel + file_dirty + file_writeback` from `memory.stat`)
  plus one group budget fits below `memory.max` minus the margin. The first
  group always starts when nothing else is running.
- Pressure relief: `SEEN_ACCEPTANCE_GROUP_BUDGET_KB` (default 5 GiB) is the
  memory reserved when a group is admitted, not a kill limit; one test may
  need more. If the scope's unreclaimable memory comes within half the margin
  of `memory.max` while more than one group runs, the most recently started
  group is stopped and requeued to run alone after the others, so every group
  still completes. `SEEN_ACCEPTANCE_ADMISSION_MARGIN_KB` (default 1 GiB) sets
  the admission headroom.
- Each group runs in its own private artifact namespace and writes its own log
  below `.seen/agent-tools/stage1-acceptance-logs/<run>/`. The parent runs the
  shared preamble once, waits for every group, prints a per-group summary and
  tails the log of each failed group.
- One GPU step at a time: every step that opens a GPU device or driver (CUDA,
  Vulkan or HIP runtime execution, `nvidia-smi` probes, GPU readback shims,
  accelerator gates) holds `.seen/agent-tools/stage1-acceptance-locks/gpu.lock`,
  so parallel groups never add GPU load beyond a serial run. Compile-only
  emitter and GPU-IR contract steps do not take it. `gpu-emitter` and
  `gpu-runtime` additionally never run at the same time.
- `pids.max` of 24 holds only one group. `safe_rebuild.sh --regression-script`
  alone scales the scope's task ceiling to 24 per group (at most four groups)
  when `SEEN_ACCEPTANCE_PARALLEL` is set. Each workload still sees the 24-task
  per-workload cap; the build tiers are unchanged. Entries whose evidence
  certifies the serial 24-task envelope (I/O-overlap evidence, the TSan SDK
  admission and FEL-3140 reproducibility) are deferred in such a scope, and
  the run ends INCOMPLETE (exit 3). Run them in a 24-task scope.
- Acceptance compiles share `SEEN_OBJECT_CACHE_DIR`
  (`.seen/agent-tools/acceptance-object-cache` by default, overridable with
  `SEEN_ACCEPTANCE_OBJECT_CACHE_DIR`), in serial and parallel mode alike.
  Entries older than 14 days are pruned when a run starts. `safe_rebuild.sh`
  unsets `SEEN_OBJECT_CACHE_DIR`, so compiler self-builds never use it.

Optional host compatibility runners must fit inside the same task ceiling.
The Wine-backed atomic-I/O fixture disables Wine desktop, service, and menu
processes that are unrelated to its Win32 file-API contract, executes the
Windows binary three times, and waits for `wineserver` before cleanup. Do not
raise `pids.max` or hide an installed compatibility runner to make that test
pass.

If the user systemd manager, cgroup v2 controls, or limit read-back is
unavailable, the rebuild must fail before compiler work begins. Polling-only
containment and an unverified environment marker are not supported fallbacks.
This section defines the required policy; the read-back reported by each run is
the evidence that the particular checkout and host enforced it.

Current 0.23.0 source rebuilds also require Go 1.26 or newer to build the
version-matched `seen-pkg` helper. Set `SEEN_GO` when that executable is not the
default `go` on `PATH`. Published binary releases already include the helper
beside the compiler and do not require Go.

Use the guarded rebuild entry point and spell the tier explicitly:

```bash
SEEN_LOW_MEMORY=1 \
SEEN_JOBS=1 \
SEEN_OPT_JOBS=1 \
./scripts/safe_rebuild.sh --tier quick
```

The command is permitted to continue only after it reports the read-back
verified `MemoryMax`, zero swap allowance, and task limit. Do not wrap it in an
ad hoc `ulimit` block and mistake that for aggregate containment.

The verify/full paths run their required prebuild gates inside the same hard
scope before expensive compiler work. Do not disable them for a routine
rebuild.

Hosted provisioning installs the namespace prerequisites before compiler probes.
`scripts/verify_ci_native_host_inputs.sh` runs the LLVM dialect, instrumentation
link, ARM libc object and conditional frozen SDL3 loader-bridge checks through
the verified platform runner, with a 2 GiB ceiling, zero swap, serial workers and
at most 24 tasks. Compiler temporaries and compatibility output remain in ignored
project-local directories. The bridge is allowed only for seeds with an unused
SDL3 loader dependency and no imported SDL symbols; these checks do not claim
ARM execution, GPU execution or bootstrap certification.

Required hosted CI uses the same boundary through `scripts/run_ci_required.sh`.
Its explicit phases are `--phase bootstrap`, `--phase acceptance --group GROUP`,
and `--phase finalize`; the default invocation remains the complete local gate.
Hosted bootstrap receives 7,200 seconds, each of the four independent acceptance
groups receives 11,700 seconds, and finalization receives 1,800 seconds. Their
longest dependency path remains 20,700 seconds. Local full acceptance retains its
14,400-second timeout.

Every machine derives its own current-memory cap and re-verifies its real hard
scope, zero swap, serial compiler/LLVM limits, and 24-task ceiling. Only the
source/tree/baseline/hash-bound Stage3 candidate and success receipts cross jobs;
scope-bound serializer handles do not. The candidate is not installed or certified
until finalization has verified **all four** receipts and installed Gate 0 checks.
Candidate archives are safely unpacked by `scripts/ci_bootstrap_candidate.py`,
not blindly extracted. The versioned execution and containment contract is
`docs/architecture/ci-containment.json`; unsupported hosts fail closed.

The inner gate must successfully run
`scripts/run_in_hard_memory_scope.sh --verify-only` before required checks
proceed. Finalization retains the clean-checkout certification, canonical Seen
test, fuzz smoke and deterministic package checks required by
`seen-gate0-certification-v1`; staged transport does not waive certification.

All rebuild scratch files default to the Git-ignored
`.seen/agent-tools/safe-rebuild/` directory in the checkout. Set
`SEEN_ARTIFACT_ROOT` to choose a different location, but it must still be an
ignored directory inside the repository and must not traverse symbolic links.
Validate the location and frozen-bootstrap mapping without starting a build:

```bash
./scripts/safe_rebuild.sh --artifact-preflight
```

The frozen compiler predates the artifact-root setting and uses absolute
temporary paths internally. On Linux, `safe_rebuild.sh` uses Bubblewrap to map
those paths onto its project-local per-run directory, then enters the transient
scope without losing that mount namespace. The host temporary filesystem is
not written. The script fails closed if either the private mapping or the hard
scope is unavailable. `SEEN_ALLOW_SYSTEM_TMP=1` is an explicit compatibility
escape hatch for other hosts, and must not be set when project-local artifacts
are a requirement.

`scripts/run_with_project_artifacts.sh` preserves command arguments, creates a
unique ignored directory under `.seen/agent-tools/<scope>/`, sets `TMPDIR` and
`SEEN_ARTIFACT_ROOT`, and maps that directory onto `/tmp` only inside the
command's private Linux mount namespace. It cleans the unique directory after
the command. Add
`--keep-on-failure` after the scope to retain a failed run for inspection. It
fails closed when Bubblewrap or the private mapping is unavailable.

Artifact isolation is not memory containment. Until a standalone entry point
can place a direct compiler, prebuild, performance, or package-helper command in
the same read-back-verified scope, do not invoke those build-capable paths
directly or use the artifact wrapper as a substitute. Drive them through the
appropriate `safe_rebuild.sh` tier instead.

For verification or a cold fixed-point rebuild, replace the final tier with
`--tier verify` or `--tier full` while retaining low-memory mode and the serial
worker settings. Always spell the tier explicitly in automation, even though no
argument currently means `full`.
`SEEN_SKIP_LOW_MEMORY_SHORTCUT=1` deliberately disables a protective shortcut;
do not set it for routine work.

```bash
./scripts/safe_rebuild.sh --help
```

No equally hard rebuild scope is currently documented for macOS or for Linux
sessions without a working user systemd manager and writable cgroup v2
controls. Rebuilds on those hosts must fail closed until an equivalent,
read-back-verified aggregate boundary is implemented.

`--clean-cache` explicitly removes `.seen_cache/` and the rebuild's isolated IR,
ThinLTO, and generated-test object caches. Quick and verify tiers do not clear
useful caches during normal rebuilds.

## Build Telemetry

Set `SEEN_TRACE_BUILD=<path>` to write JSONL build events. `SEEN_BUILD_TRACE`
is accepted as a compatibility alias.

Add `SEEN_TRACE_BUILD=.seen/agent-tools/seen-build.jsonl` to the guarded rebuild
invocation above; do not start a second rebuild just to collect telemetry.

The scripts also print a concise timing summary. `scripts/perf_gate.sh` records
and compares performance baselines, and `scripts/build_perf_gate.sh` remains a
compatibility wrapper for the build suite. Both are build-capable entry points;
do not run them standalone until they provide the same whole-command verified
scope. A per-benchmark userspace guard does not satisfy this requirement.

Schema-v2 baselines are stored under
`target/seen-build/perf-baselines/<suite>/`. Build traces include guard
state/status and peak RSS fields for guarded commands. Regression failures
include the suite or benchmark name, threshold, observed value, and next action.
Compiler module cache keys also include the active compiler binary hash, so a
warm quick/verify rebuild keeps valid objects only when they were produced by a
compatible compiler.

Benchmark suites use the verified `compiler_seen/target/seen` binary by
default. Set `SEEN_BENCH_USE_DEV=1` when the intent is to measure the current
quick-tier `compiler_seen/target/seen-dev` output instead. Production benchmark
scripts preserve warm caches unless `SEEN_BENCH_COLD_CACHE=1` is set.

## Worker Budgets

Rebuild workers are bounded by memory, not fixed at one: a requested
`SEEN_JOBS`/`SEEN_OPT_JOBS` above the memory/CPU budget is clamped to it, and
the cgroup cap with zero swap stays the hard bound. A candidate builder is usable only when capability discovery
proves that it supports both `--jobs` and `--opt-jobs`, supports `--no-fork`, or
is placed behind an explicit serializer that bounds its descendants. Passing a
flag to a permissive legacy CLI is not proof that the flag was honored.

Quick and verify tiers choose a trusted, capability-proven builder before doing
frozen-bootstrap startup/hash checks or creating the bootstrap source overlay.
A frozen or legacy builder that advertises none of the bounded-worker controls
must be rejected instead of being used as an automatic fallback. Quick/verify
smoke compiles use a signature-keyed cache, but the smoke executable is still
run every time.

## Prebuild Gates

The prebuild gate catches failures that used to appear late in Stage 2/Stage 3:

- compiler-codegen ABI boundary drift
- missing imported/seeded compiler modules
- compiler import cycles
- frozen Stage-1 IR compatibility patterns handled only by the explicit
  bootstrap adapter
- byte-identical bootstrap source view enforcement
- unmodified current-compiler IR verification before optimizer/object use
- stale package/runtime artifact assumptions

The verify and full rebuild tiers run the gate inside their aggregate hard
scope. Do not run `scripts/seen_prebuild_gates.sh` directly until it has a
standalone entry point with the same read-back-verified containment.

Compiler self-build discovery uses a curated module list rather than recursively
including every standard-library import. A new standard-library implementation
dependency reachable from the compiler must appear in both the entry module's
bootstrap imports and its curated list. This includes `json.float_format` and
`math.math` for JSON numeric serialization. Frozen builders inspect the entry
imports before applying their embedded list; omitting a dependency can therefore
produce valid module IR but fail the final link. Verify such changes with an
actual guarded compiler build and executable CLI smoke, not source-presence pins.

## Package Artifacts During Bootstrap

Package prebuild artifacts contain:

- `Seen.pkg.toml`
- `objects.tsv`
- `interface.index.tsv`
- interface/source files under the artifact root
- prebuilt object files

During dependent builds, the compiler loads declarations from the artifact
interface/index, links listed objects, and skips code generation for modules
provided by the artifact.

## Smoke Checks

Quick, verify, and full tiers compile and execute their required smoke fixtures
inside the rebuild's aggregate hard scope. Do not repeat the smoke with a direct
compiler invocation outside that scope. Before replacing a system-wide binary,
require the verify/full smoke evidence from the fresh compiler.

## Updating a System Binary

Only copy a compiler into a PATH location after Stage 2/Stage 3 verification and
smoke tests pass. Then compare hashes:

```bash
sha256sum compiler_seen/target/seen target/release/seen "$(command -v seen)"
```

## Emergency Recovery

If the working compiler is broken, use the frozen compiler and the guarded
rebuild script instead of invoking the frozen compiler directly or retrying
uncapped builds:

```bash
./scripts/safe_rebuild.sh --tier full
```

Recovery output is only a bootstrap builder candidate. The full tier uses it to
cold-build two subsequent stages from the real checkout with the same flags and
matched package client. Both stages must pass admission and smoke checks and be
byte-identical before canonical acceptance or installation. A successful recovery
build and hello-world smoke alone cannot certify a full rebuild. A mismatch is a
terminal failure on every platform; it does not authorize installing Stage 3 or
refreshing the pinned seed. Initial frozen selection and hash verification remain
unchanged.

If a rebuild fails, inspect the first concrete failing log/artifact and fix that
cause before retrying.

## Related

- [Compiler Architecture](compiler-architecture.md)
- [Known Limitations](known-limitations.md)
