# Test and CI audit, November 2026

The goal of this audit was to remove tests and CI steps that do not guard real
compiler, runtime, stdlib, bootstrap or release behaviour. Every file under
`tests/` and `scripts/` was opened and classified by what it actually asserts.
Its name was not taken on trust.

Verdicts:

- **KEEP** guards real behaviour and runs somewhere.
- **KEEP-UNRUN** has real assertions but nothing runs it. It is kept, and the
  owner should decide whether to wire it in or drop it.
- **SLOP** was removed.
- **MERGE** was removed because the named keeper covers the same behaviour.
- **TRIM** is kept, but parts of it are ceremony.
- **UNSURE** was left in place with a question for the owner.

Base commit: `9f64d18a`.

## Totals

| Measure | Value |
|---|---|
| Files removed | 514 (257 `.seen`, 103 JSON fixtures, 129 scripts, 13 committed ELF binaries, others) |
| Lines removed | 28,362 (27 added) |
| Scripts removed | 129: 76 under `scripts/`, 53 under `tests/` |
| CI workflow steps removed | 10 upload steps in `.github/workflows/ci.yml` |
| Static checks removed from `ci_required.sh` | 23 executed contracts, 2 benchmark invocations, 1 unittest module, 2 CI-freeze checks; about 60 `py_compile`/`bash -n` entries for removed files |
| Prebuild-gate checks removed (run on every rebuild) | 8 |
| Stage-1 acceptance work removed | 14 compile+run fixtures, 2 `seen test` invocations, 1 grep script (verify tier), 3 dead opt-in branches |

**Estimated CI time saved:** about 6–10 minutes per run, which is modest
next to roughly 1.5 hours of wall clock.

- **Core acceptance leg: about 4–6 minutes.** This covers 14 fixture
  compile+runs and 2 `seen test` invocations. Fixture compiles measured a
  median of 7 s (mean 10 s) on a heavily loaded machine. Each `seen test` run
  compiles and runs a test program.
- **Bootstrap leg: about 2–4 minutes.** This covers 23 oracle contracts, each
  running a seeded fuzz loop, a 35-run benchmark and coverage measurement, plus
  8 prebuild-gate checks that also run on every local rebuild.
- **Upload steps:** the 10 dead steps cost seconds each.

The larger win is maintenance. About 28K fewer lines, and CI edits no longer
have to be mirrored into a frozen Python copy of the workflow.

## Commits

1. **Committed test binaries and dead legacy scripts.** Rust-era bootstrap
   scripts, broken or superseded helpers, and `tests/wasm`.
2. **Hollow, scratch and duplicate `.seen` tests.**
3. **Python oracle contracts, checker benchmarks and grep ceremony.**
4. **Grep-only test scripts.**
5. **CI workflow freeze checks and dead evidence uploads.**
6. **Duplicate acceptance fixtures.**

Every commit message lists exactly what was removed and why.

## Removed (SLOP / MERGE)

### Committed binaries and dead scripts

| Path | Verdict | Reason |
|---|---|---|
| `tests/master_test_suite`, `tests/e2e/test_full_pipeline`, `tests/features/test_module_import`, `tests/memory/{test_memory_basic_safety,test_memory_boundaries,test_memory_safety_runtime,test_region_basic,test_region_simple}`, `tests/oop/{test_class_basics,test_generics_minimal,test_operator_overload,test_sqrt_debug}`, `scripts/seen_ir_lint` | SLOP | Committed ELF build outputs. `seen_ir_verify.sh` rebuilds the lint binary, which is now ignored by git. |
| `scripts/bootstrap_and_migrate.seen`, `bootstrap_from_rust.sh`, `build_complete_system.sh`, `build_seen_runtime.sh`, `remove_rust.sh`, `verify_bootstrap.sh`, `verify_rust_needed.sh`, `r4_release_playbook.sh`, `run_bootstrap_seen_only.sh`, `validate_d2_determinism.sh`, `self_host_llvm.sh`, `run_simple_benchmarks.sh` | SLOP | Rust-era bootstrap and migration. They target `rust_backup/`, cargo or the removed Rust CLI, and are referenced only by each other. |
| `scripts/simulate_bootstrap_success.sh` | SLOP | Fakes a bootstrap by copying a binary. |
| `scripts/build_i18n.fish` | SLOP | Ad-hoc stage-2 build into `/tmp`, superseded by `safe_rebuild.sh`. |
| `scripts/run_baseline_tests.sh` | SLOP | Uses a nonexistent frozen-compiler path. It was the only runner of `misc_root_tests/test_*.seen`. |
| `scripts/nightly_backends.sh` | SLOP | Retired stub that only exits 1. |
| `scripts/run_all_production_benchmarks.sh` | SLOP | Alias of `run_production_benchmarks.sh`. |
| `scripts/run_language_comparison.sh`, `scripts/update_dashboard.sh`, `scripts/perf_compare.sh` | SLOP | Wrong paths. `perf_compare.sh` was used only by the dashboard script. |
| `scripts/perf_bisect.sh` | SLOP | Permanently disabled: always exits 126. |
| `scripts/perf_baseline.toml`, `scripts/perf_baseline_report.json` | SLOP | Cargo-era config and stale output. |
| `scripts/ml_training_pipeline.sh` | SLOP | Older copy of `collect_ml_data.sh`. |
| `scripts/ml_synthetics/class_hierarchy.seen` | SLOP | Not in the synthetic list. |
| `scripts/check_docs_api_reference.py` | SLOP | Docs-wording checker that nothing runs. |
| `tests/wasm/*` (7 files) | SLOP | Runner targets the removed Rust `target-wsl` CLI. |

### Hollow and scratch `.seen` tests

| Path | Verdict | Reason |
|---|---|---|
| `tests/misc_root_tests/test_*.seen` (104), `minimal_bootstrap_test.seen`, `repro.seen`, `simple_test.seen` | SLOP | Print-only probes and hello-worlds. Debug progressions (`test_matrix_*`, `test_field_*`, `test_simple_struct*`, `test_size_progression`, matmul scratch). Demos without assertions (`test_routing`, `test_store`, `test_component`, `test_middleware`, `test_executor`, `test_derive`). `test_tee` and `test_preallocate` print PASS unconditionally. The decorator tests (`unroll`, `prefetch`, `vectorize`, `align_to`, `noinline_cold`, `tail_call`) never inspect output. `test_overflow` never overflows. `test_identity_protection` is misnamed array checks. None is discovered by `seen test`. |
| `tests/misc_root_tests/test_operator_overload.seen` | MERGE: `tests/oop/test_operator_overload.seen` | Cannot fail. |
| `tests/misc_root_tests/test_option_layout.seen` | MERGE: `compiler_seen/tests/nullable_option_codegen.seen` | Same checks, and the keeper runs in acceptance. |
| `tests/p2/*` (19 of 21) | SLOP | Unconditional PASS. `test_sanitizer` adds two ints, `test_null_safety` declares a variable, `test_use_after_move` never moves. |
| `tests/p3/test_*_bindings.seen` (7), `test_wayland_x11.seen` | SLOP | Assert a local constant equals itself. |
| `tests/p3/test_{compile_db,dep_management,feature_flags,wasm_target}.seen` | SLOP | Print PASS only. |
| `tests/p3/test_move_semantics.seen`, `test_copy_move_distinction.seen` | SLOP | No assertion, or a trivial struct copy. |
| `tests/master_test_suite.seen` | SLOP | Hard-codes "10/10 passing" and runs nothing. |
| `tests/async_basic.seen`, `tests/async_runtime.seen` | SLOP | Print results only. |
| `tests/test_comptime_{embed,introspect,loop,params,platform,string}.seen`, `tests/test_simd_{gather,select,shuffle,swizzle}.seen` | SLOP | Print expected values instead of comparing them. |
| `tests/test_simd_value_abi.seen` | MERGE: `tests/inference_simd/vector_values.seen` | Same reductions, and the keeper runs. |
| `tests/test_{gpu_buffer,gpu_region,region_lifetime_ok,region_thread,transmute,variadic_generics,workaround_patterns}.seen` | SLOP | Void `main`, print-only. |
| `tests/codegen/test_{bitfield,c_resource,const_generic,distinct_type,errdefer,move_call,ptr_arith,union_access,unsafe_block,where_clause,dyn_trait}.seen` | SLOP | Print-only. The feature is never asserted. |
| `tests/codegen/test_bug_fixes.seen`, `test_when_game_patterns.seen` | SLOP | Always return 0. |
| `tests/codegen/test_math_special_values.seen` | MERGE: `seen_std/tests/math_basic.seen` | Identical isinf/isnan checks. |
| `tests/gpu/test_*.seen` (11 legacy GLSL probes) | SLOP | Unconditional PASS. The 4 inputs used by `native_target_smoke.sh` are kept. |
| `tests/lang/hello_*.seen` (5) | SLOP | Hello-worlds. French is unsupported, and `e2e_multilang` covers keywords. |
| `tests/macro/*`, `tests/syntax/test_{block_expr,closure}.seen`, `tests/decorators/test_test_decorator.seen` | SLOP | Output never compared. The decorator test checks 2+2==4. |
| `tests/egraph/*` | SLOP | Reimplements rewrite rules locally and never calls the compiler's egraph. |
| `tests/determinism/test_annotations.seen`, `test_decorator_parsing.seen` | SLOP | Print string literals. |
| `tests/determinism/test_*_{accept,reject,ok}.seen`, `test_class_annotated.seen` | MERGE: `tests/fixtures/core-004d/` | Profile accept/reject inputs with no runner. core-004d covers them. |
| `tests/capability/test_capability_tokens.seen` | SLOP | Functions return constants, and the real calls are commented out. |
| `tests/capability/test_capability_errors.seen` | MERGE: `tests/fixtures/current_limitations/capability_*` | Same negatives. |
| `tests/core/test_utf8_simple.seen` | SLOP | Only asserts `length() > 0`. |
| `tests/ffi/test_{cstring,fixed_width,ptr_ops,repr_c}.seen` | SLOP | Expected values appear only in comments. |
| `tests/features/{test_imports_basic,testing/assert}.seen` | SLOP | Tautological `assertEquals(1,1)` shim. |
| `tests/features/{test_enum_full,test_enum_minimal,test_module_import,helper_math}.seen` | MERGE: `e2e_multilang` keyword types / `tests/e2e/test_full_pipeline.seen` | Same checks. |
| `tests/memory/test_region_simple.seen` | SLOP | Prints a feature list. |
| `tests/memory/test_memory_{boundaries,safety_runtime}.seen` | MERGE: `tests/memory/test_memory_basic_safety.seen` | Overlapping Array/String smoke tests. |
| `tests/oop/test_generics_minimal.seen`, `test_sqrt_debug.seen` | SLOP | Unconditional PASS, or debug scratch. |
| `tests/oop/test_inheritance_simple.seen` | MERGE: `tests/oop/test_inheritance.seen` | Same checks. |
| `tests/inference_simd/x86_fixture_support.seen`, `tests/fixtures/nested_struct_test.seen`, `tests/fixtures/var_mutation.seen`, `tests/fixtures/core-004d/CORE-004D_generic_receivers/{float,hash}_support.seen` | SLOP | Orphans that nothing imports or copies. |

### Python oracle contracts and grep ceremony

| Path | Verdict | Reason |
|---|---|---|
| `tests/misc_root_tests/seen_{package_layout,import_graph,global_initialization,production_ir_policy,machine_diagnostic,release_optimization,test_runner,assertions_snapshot,fixture_isolation,typed_errors,error_policy,secret_marker,fuzz_corpus,benchmark_evidence,leak_soak}_contract.sh`, `seen_error_contract.sh` | SLOP | Each runs a Python re-implementation against its own hand-written JSON fixtures, benchmarks that Python, and greps symbol names in source, docs, CHANGELOG and schemas. None of these checkers ever sees real compiler output. The native `.seen` tests that acceptance runs cover the behaviour. |
| Matching `scripts/check_*.py` (16), `tests/misc_root_tests/seen_*_unit.py` (6), `tests/runner/test_*_unit.py` (10), fixtures `tests/fixtures/{test-001b,test-001c,test-001d,err-001a,err-001b,err-001d,p0-secret-001,test-002b,test-002c,test-002d,core-003a,core-003c,core-rel-001,p0-arch-001}/`, JSON halves of `core-003b`, `core-rel-003`, `pkg-layout-001`, `tests/fixtures/soak/test_002{b,c,d}*.seen` | SLOP | Inputs to, and unit tests of, the removed oracles. |
| `tests/misc_root_tests/seen_{byte_slices,byte_storage,byte_streams,byte_adapters,byte_codecs,async_byte_streams}_contract.sh`, `scripts/check_{byte_*,async_byte_streams}.py`, `tests/fixtures/byte/` | SLOP | Same oracle-and-grep pattern, and nothing ran them. The real `seen_std/tests/byte/*.seen` run in acceptance. |
| `tests/misc_root_tests/seen_sync_contract.sh` | SLOP | Only rg over stdlib, docs and CHANGELOG. The `sync-001a..h` native tests run in acceptance. |
| `tests/misc_root_tests/seen_native_boundaries_ledger.sh`, `scripts/check_native_boundaries.py` | SLOP | Schema check of a hand-written doc JSON with no cross-check against source. It was called from 14 scripts. The real source scan is `check_native_inventory.py` (kept). |
| `tests/misc_root_tests/seen_cpu_benchmark_clock_contract.sh` | SLOP | Hard-coded the number of benchmark scripts. |
| `scripts/benchmark_*.py` (23 of 24), `scripts/measure_*_coverage.py` (6), `tests/runner/test_benchmark_statistics_unit.py`, orphaned `happy/benchmark.json` fixtures | SLOP | Benchmarks of the Python checkers, and branch-coverage measurement of their unit tests. `benchmark_owned_resources.py` is kept: `seen_owned_resource_contract.sh` is the template the memory-safety work copies, so it was left untouched. |
| `tests/misc_root_tests/seen_{cli_array_bool_bootstrap,lexer_interface_token_type,pkg_prebuild_operand_resolution,perf_gate_hardening}.sh` | SLOP | Pure rg/grep over compiler and script wording. They ran on every rebuild through the prebuild gates. |
| `tests/misc_root_tests/seen_editor_feature_parity.sh` | SLOP | Substring checks over VS Code extension TypeScript, docs and source (acceptance verify tier). |
| `tests/misc_root_tests/seen_package_artifact_v2_contract.sh`, `seen_specialization_identity_static.sh` | SLOP | Grep of source and schema strings. Never run. |
| `tests/misc_root_tests/seen_large_io_b.sh` | SLOP | Alias of `seen_fs_contract.sh`, which already runs. |

### CI

| Path | Verdict | Reason |
|---|---|---|
| `scripts/check_ci_workflows.py`, `tests/misc_root_tests/seen_ci_workflow_contract.sh`, `tests/fixtures/core-001a/`, WorkflowPolicy half of `tests/runner/test_ci_workflow_policy_unit.py` | SLOP | Re-encoded `ci.yml` and `release.yml` as Python and required exact equality, with a full copy of both workflows as a fixture. Every CI edit had to be made three times. It checked wording, not behaviour. The HostedBudget tests, which run the real `run_ci_required.sh` budget preflight, are kept. |
| `scripts/check_ci_containment.py`, `seen_ci_containment_contract.sh`, `tests/fixtures/core-001b/` | SLOP | Compared a doc JSON to a hard-coded dict and never looked at `ci.yml`. The doc was already stale. The doc itself is kept as documentation. |
| `ci.yml` accelerator-evidence and io-overlap upload steps in the bootstrap, native-arm-inputs, native-arm, native-windows-inputs and required jobs (10 steps) | SLOP | Those files are produced only by the gpu-emitter, gpu-runtime and io-simd acceptance groups, so these steps always uploaded nothing. The acceptance-matrix uploads are kept. |

### Stage-1 acceptance

| Path | Verdict | Reason |
|---|---|---|
| `compiler_seen/examples/{build_instrumentation,release_optimization,test_discovery,test_runner,test_assertions,test_fixture,test_reporters,test_migration}.seen` and `seen_std/examples/{error_contract,typed_errors,error_api_migration,error_policy,synchronization,secret_values}.seen`, with their run_fixture lines | MERGE: paired native test | Each example runs only the happy path that its paired test already asserts, and none is linked from docs. Examples linked from docs still run. |
| ERR-001A and ERR-001B `seen test --filter` blocks | MERGE: TEST-001B/TEST-001F blocks | Same runner and reporter path. Their payloads already run via run_fixture. |
| `SEEN_{ERR_001A,ERR_001B,TEST_001F}_FULL_REPORT` branches | SLOP | Opt-in variables that nothing sets. |

## Kept as is

These were reviewed and kept:

- The e2e suite in all six languages.
- All `seen_stage1_acceptance.sh` scripts except the one removed above. About
  95 scripts do real compile+run work, IR-shape checks, sanitizer runs,
  allocator baselines, negative compile tests that grep error codes, and FEL
  regressions.
- The GPU gates and their 33 child scripts.
- `tests/production_gpu_runtime`, `typed_gpu_compiler`, `inference_simd`,
  `cross_platform_asynchronous_i_o`, `compiler_regressions`, the GPU lowering
  directories and `expanded_gate_0_accelerator_certification`.
- The release-script tests driven by fakes: `test_release_packaging.sh`,
  `seen_release_upload_artifact_scope.sh`, macOS packaging, the Windows ABI
  transform, compiler provenance, the stdlib payload and artifact pins.
- The C ABI tests under sanitizers: sync and executor native ABI, mapped close.
- The CI and release unit tests: candidate transfer, arm64 and Windows inputs,
  ASan admission, TSan SDK, release CI run, draft API.
- The memory-guard and containment tests.
- Every resource-cap script.
- Checkers that validate real output: build instrumentation, test reporters,
  test instrumentation, gate0 evidence, release artifact manifest,
  compatibility manifest, error-API audit.
- All memory-safety fixtures, including `tests/fixtures/p0-own-001` and the
  `seen_owned_resource_contract.sh` template, which was not edited.

## TRIM: kept, but partly ceremony (not edited, to keep merges easy)

| Path | Ceremony part |
|---|---|
| `tests/misc_root_tests/seen_memory_guard_fail_closed.sh` | About 150 greps over guard and safe_rebuild source (roughly lines 341–760). |
| `tests/misc_root_tests/seen_low_task_helper_serialization.sh` | Lines 53–107 grep script wording. |
| `tests/misc_root_tests/seen_production_source_policy_contract.sh` | Only lines ~110–165, which exercise `copy_bootstrap_seen_tree`, are real. The rest is oracle and grep work. |
| `tests/misc_root_tests/seen_compiler_artifact_root.sh` | The prebuild gates run only its static grep half. The real compile half runs nowhere. |
| `tests/misc_root_tests/seen_async_structured_contract.sh` (43–100), `seen_package_client_bridge.sh` (189–249), `seen_p0_accel_gate_b.sh` (118–165 synthesized evidence), `seen_json_large_object_release.sh` (69–72), `seen_open_issue_regressions.sh` (78–79), `seen_rebuild_builder_selection.sh` (~174–200), `seen_cuda_stream_launch_token_contract.sh` (37–53) | Grep lines over source, docs or schema. |
| `seen_test_reporters_contract.sh`, `seen_error_api_migration.sh`, `seen_test_instrumentation_contract.sh`, `seen_gate0_certification_contract.sh`, `seen_bootstrap_reproducibility_contract.sh`, `seen_release_artifact_pins_contract.sh` | Symbol and doc greps and `[ -f ]` existence checks. Their benchmark and coverage lines were removed. |
| `scripts/seen_prebuild_gates.sh` "Stage-1 acceptance wiring" block | Greps the acceptance script for fixture names, which is a test of test registration. |
| `seen_inf_simd_b.sh`, `seen_multithread_executor_contract.sh`, `seen_async_io_e.sh` | The same generic, trait and boolean-literal regression fixtures are compiled in two scripts. A single `compiler_regressions` script would be cleaner. |

## KEEP-UNRUN: real tests that nothing runs (coverage notes)

| Path | What it covers |
|---|---|
| `tests/misc_root_tests/seen_fix_regressions.sh` (2,168 lines), `seen_llvm_failure_probes_linux_x86_64.sh`, `tests/codegen/*` regression inputs, `tests/fixtures/{current_limitations,seen_fixes}/` | The main fixed-bug regression suite. |
| `tests/misc_root_tests/seen_trainer_blocker_regressions.sh` | Eight compile+run regressions. |
| `tests/codegen/test_{char_param_literal,class_method_indexof,class_method_return_receiver,implicit_zero_receiver_methodcall,static_class_return,string_param_literal}_regression.seen`, `test_{cross_module_const,default_params,float64_abi_mapping,float_param_promotion,imported_class_methods_*,literal_set_membership,module_and_array_regressions,string_interpolation_edges,string_literal_escape_codegen,tee_*,void_method_calls}.seen` | Codegen regressions with real assertions and no runner. |
| `tests/misc_root_tests/seen_import_c_*.sh` (9) | `seen import-c`. |
| `tests/misc_root_tests/seen_pkg_*` (7), `seen_package_run_preparation.sh`, `seen_package_map_columns.sh` | Package prebuild, registry, scoped identity, run preparation. |
| `tests/misc_root_tests/test_pgo.sh`, `test_incremental.sh`, `test_sanitizers.sh`, `test_simd_flags_linux_x86_64.sh`, `test_simd_integration_linux_x86_64.sh` (+ `test_simd_codegen.seen`) | CLI PGO, incremental cache, sanitizer flags, SIMD flags. `test_pgo.sh` is now also the BASE-006 probe of the manual `seen_qwen_g0_baseline.sh`. |
| `tests/misc_root_tests/seen_build_modules_struct_arg.sh`, `seen_companion_struct_literal_arg.sh`, `seen_return_class_get_helper.sh`, `seen_string_equality_return_regression.sh`, `seen_unresolved_struct_literal_diagnostic.sh`, `seen_checked_allocation_codegen.sh`, `seen_comptime_fail_closed.sh`, `seen_fix_ir_global_ctors.sh` | Compile+run and IR regressions. |
| `tests/misc_root_tests/seen_artifact_root.sh`, `seen_build_installers_package_client.sh`, `seen_windows_package_client_freshness.sh`, `seen_full_release_stamp.sh`, `seen_toolchain_driver_aliases_linux_x86_64.sh`, `seen_gpu_runtime_wrapper_link.sh`, `seen_vk_readback_shim.sh`, `seen_native_runtime_flags.sh`, `seen_simd_benchmark_metadata.sh`, `seen_program_reproducibility_runtime.sh` | Real behaviour; no runner. |
| `tests/misc_root_tests/seen_qwen_*` (7) and fixtures, `seen_runtime_vulkan_symbols.sh`, `seen_gpu_ptx_hardware.sh`, `seen_gpu_vulkan_hardware.sh`, `seen_p0_accel_gate_d.sh`, `seen_fs_ext4_xfs_certification.sh` | Manual hardware and probe runs. |
| `tests/misc_root_tests/test_{method_name,class_global_func,arena,overflow_panic,syscall_invalid}.seen`, `test_cpu_features.c` | Real assertions with no harness. |
| `tests/test_elseif.seen`, `tests/test_short_circuit.seen`, `tests/async_stdlib.seen`, `tests/core/test_utf8_chars.seen`, `tests/syntax/test_result_try.seen`, `tests/e2e/test_full_pipeline.seen`, `tests/memory/test_region_{basic,safety,strategies}.seen`, `tests/oop/test_{class_basics,generic_classes,inheritance,operator_overload}.seen`, `tests/p2/test_json_{serialize,deserialize}.seen`, `tests/p3/test_{placement,small_vec}.seen` | Real assertions with no runner. |
| `scripts/validate_determinism.sh` | Three-run deterministic compile diff. Its only caller was the retired nightly stub. |

## UNSURE (left in place)

These questions were decided by the owner on 2026-11-12; see
"Follow-up: owner decisions" below for what was done with each.

| Path | Question |
|---|---|
| `compiler_seen/src/release/{reproducibility,artifact_pins,gate0_certification}.seen`, `compiler_seen/src/testing/{instrumentation,fuzz,benchmark,leak}.seen`, `validateUnmodifiedProduction{Ir,Sources}`, `validateMachineDiagnostic`, plus their tests and examples (about 14 acceptance run_fixture entries and `tests/fixtures/soak/core_004{a,b}*`) | Nothing in the compiler imports these modules, and their tests validate fake evidence. Should the dead compiler code and its tests be deleted together? That is a compiler change needing a bootstrap. |
| `tests/misc_root_tests/seen_program_artifacts_contract.sh`, `seen_program_reproducibility_contract.sh`, `scripts/check_program_{artifacts,reproducibility}.py`, `certify_two_builder_programs.py` | These are oracle-style, but they unit-test certifiers of the unrun real reproducibility test. Wire that test into CI, or drop all of them? |
| `scripts/check_bootstrap_reproducibility.py`, `certify_two_builder_bootstrap.py`, `seen_bootstrap_reproducibility_contract.sh` | Is `release_bootstrap_matrix.sh` (documented, but called by nothing) still part of the release process? |
| `scripts/discover_seen_tests.py`, `scripts/check_test_migration.py` and their contracts | These are Python mirrors of native discovery, used only by the legacy `run_all_tests.sh`. Keep `run_all_tests.sh`? |
| `tests/package_registry_contracts.py` (2,832 lines) | Do the Go tests in `tools/seen-pkg` already cover the `contracts/package-registry/v1` fixtures this re-validates? |
| `tests/fixtures/sync/{send-share-invalid,foundation-name-spoof-invalid,parallel-capture-{bare-field,explicit-field,immutable-global,mutable-global}}.seen` | These memory-safety negatives are referenced by nothing; the cases are built inline in `lexical_semantic.seen`. Wire them in or delete them? |
| `tests/fixtures/p0-arch-002/` | Keep the fake source trees for the inventory checker? |
| `tests/misc_root_tests/test_egraph.seen` | It has real union-find checks but uses `EGraph` with no import. Does it compile at all? |
| `scripts/collect_ml_data.sh`, `ml_train.py`, `ml_validate.sh`, `ml_synthetics/*` | They regenerate the tracked `.seen_ml_heuristics` that the compiler reads, but nothing runs or documents them. Keep the ML pipeline? |
| `scripts/bundle_android.sh`, `scripts/package_android_apk.sh` | Android packaging is never run, but Android is still listed as a target. Keep? |
| `scripts/pgo_build.sh`, `scripts/publish_registry.sh`, `scripts/build_perf_gate.sh` | No caller (the last is a documented compatibility alias). Still wanted? |
| `scripts/seen_ir_lint.c`, `scripts/seen_ir_verify.sh` | The lint is disabled in `safe_rebuild.sh` because of false positives, but the IR-validation docs still point at `seen_ir_verify.sh`. Keep tier 2? |
| `seen_compiled_fixture_status.sh` and `seen_compiled_fixture_metadata_linux_x86_64.sh` | Both test the shared fixture harness, in the gpu-runtime group. Merge them into one script in core? |

## Coverage gaps found

Most of these are now covered by the `regressions` acceptance group; the
follow-up section lists what is still failing or untested.

Each of these is important behaviour with no test that runs in CI.

- **Fixed-bug regressions.** `seen_fix_regressions.sh`,
  `seen_trainer_blocker_regressions.sh` and the codegen regression inputs only
  run through a full unfiltered `seen test`, which CI never does.
- **`seen import-c`.** All nine tests are unrun.
- **The package system.** Prebuild artifacts, the local registry, scoped
  identity and `seen run` preparation. Acceptance only runs the package-client
  bridge.
- **CLI PGO, incremental cache and SIMD flags.** Acceptance does one PGO
  cycle.
- **Deterministic output.** No running test compiles twice and compares the
  outputs. `seen_cli_surface.sh` only checks that the flag is in help.
- **Program and two-builder bootstrap reproducibility.** The real tests exist
  but nothing runs them.
- **Language and runtime features.**
  - The `?` try operator, `seen_region.c` region runtime, `@derive(Json)`,
    SmallVec, `constructAt` and the llvm-coroutine `@async` path.
  - `--panic-on-overflow`, the arena API and CPU-feature detection.
  - Each of these has only an unrun test.
- **Decorators.** Nothing checks that decorators take effect in IR (unroll,
  prefetch, vectorize, align, noinline/cold, tail call).
- **`seen test` runner.** Only single-test `--filter` runs are exercised.
  Nothing covers a multi-test run, a failing test's exit code, or `--jobs N>1`.
- **Ownership diagnostics.** `seen_owned_resource_contract.sh` has a real
  compiler block for the p0-own-001 ownership diagnostics, but it only runs
  when `SEEN_OWNERSHIP_COMPILER` is set, and nothing sets it.
- **WASM.** No runnable target test exists.

## Follow-up: owner decisions (2026-11-12)

The owner's rule was to keep only what is really needed, and to test real
behaviour in CI. The decisions were applied in 16 more commits. Together with
the first pass, the totals against `9f64d18a` are now:

- **Files removed:** 627.
- **Lines:** 42,221 removed, 813 added (the new runners and wiring).
- **Scripts removed:** 159.

### What was removed or merged

| Decision | Result |
|---|---|
| Unimported compiler modules | Deleted `release/{reproducibility,artifact_pins,gate0_certification,program_artifacts,program_reproducibility}.seen`, `testing/{fuzz,benchmark,leak}.seen`, `validateUnmodifiedProduction{Ir,Sources}`, and `validateMachineDiagnostic` with its types. Their fake-evidence tests, examples and soak fixtures went with them. `testing/instrumentation.seen` is kept as the payload of the real verify-tier `seen test --profile` coverage and sanitizer runs; its fuzz and benchmark block was removed. `certify_gate0_clean_checkout.sh` now runs its canonical `seen test` with `--filter TEST-001B`. A quick build of the trimmed source compiled in 824 s and passed the smoke test. |
| Program reproducibility | Dropped the two oracle contracts (which ran in `ci_required.sh`, the prebuild gates and release preparation), their unit tests, and the contract fixtures (`core-004g`, the non-corpus parts of `core-004f`). The real two-builder runtime test, `seen_program_reproducibility_runtime.sh`, builds and certifies the corpus, but then fails a later tamper check (root-mutation step), so it is not wired in yet; see "New issues". The determinism test `scripts/validate_determinism.sh` is wired into CI. |
| `release_bootstrap_matrix.sh` | Removed, together with `package_seen_std.sh`, both bootstrap reproducibility checkers, the contract, the unit test and the `core-004a` fixture. |
| Legacy `run_all_tests.sh` | Removed, with `discover_seen_tests.py`, `check_test_migration.py`, their contracts, unit tests and the `test-001a`/`test-001f` fixtures. |
| `package_registry_contracts.py` | Deleted. It never ran the real client. The two fixtures that shipped code reads are verified by the Go tests (`TestFrozenContractFixtureVerifies`, `TestFrozenClientConformanceCases`, `TestFrozenGraphContract`). The two helpers used by the loopback registry fixture moved into `tests/package_registry_fixture.py`. |
| `tests/fixtures/sync` negatives | `seen_sync_capture_fixtures.sh` expects `E_PROPERTY_MUTABLE_FIELD`, `E_PROPERTY_FIELD` (twice) and `E_CAPTURE_FIELD`/`E_CAPTURE_MUTABLE`. The two other files are accepted controls: they compile, run and are checked. |
| `p0-arch-002` | Kept. Its fake source trees are inputs to a unit test of `check_native_inventory.py`, which also scans the real source in CI. They are not fake evidence. |
| `test_egraph.seen` | Deleted. It does not compile. |
| ML heuristics pipeline | Deleted. The compiler still reads the tracked `.seen_ml_heuristics`. |
| `pgo_build.sh`, `publish_registry.sh` | Deleted. `build_perf_gate.sh` is kept because `docs/bootstrap.md` documents it. |
| `seen_ir_verify.sh` | Now runs llvm-as only. `seen_ir_lint.c` is deleted. |
| Fixture-harness guards | Merged into `seen_compiled_fixture_harness_linux_x86_64.sh` and moved to the core group. |
| `seen_production_source_policy_contract.sh` | Reduced to its real part as `seen_bootstrap_source_view.sh` (prebuild gates). |

### New CI coverage: the `regressions` acceptance group

A sixth hosted acceptance job runs only at the verify tier, so the quick tier
and the core leg are unchanged. It runs:

- `seen_fix_regressions.sh` and `seen_trainer_blocker_regressions.sh`.
- `seen_language_regression_corpus.sh`. This covers 35 self-checking programs:
  - 17 codegen regressions;
  - else-if and short-circuit evaluation;
  - llvm-coroutine async;
  - UTF-8 chars;
  - multi-module imports;
  - the `seen_region.c` runtime;
  - OOP;
  - `@derive(Json)`;
  - `constructAt` and SmallVec.

  It also checks Int overflow wrapping and `@syscall` rejection in the
  deterministic profile.
- `seen_sync_capture_fixtures.sh`.
- Eight compile+run regressions and `seen_native_runtime_flags.sh`.
- All 9 import-c tests.
- 7 package-system tests.
- `test_pgo.sh`, `test_incremental.sh`, `test_sanitizers.sh`, the two SIMD
  flag tests and SIMD benchmark metadata.
- Toolchain, GPU-wrapper, Vulkan-shim, artifact-root, installer, package-client
  and release-stamp tests.
- `validate_determinism.sh`.
- The owned-resource contract with `SEEN_OWNERSHIP_COMPILER` set.
- A multi-test `seen test` run, and a deliberately failing ignored test that
  must make `seen test` exit 1.

The CI plumbing was updated in `ci.yml`, `run_ci_required.sh`,
`run_ci_acceptance_group.sh`, `ci_bootstrap_candidate.py`,
`check_release_ci_run.py` and the docs.

The whole group passed end to end at the verify tier against a compiler built
from this branch: `PASS: verify Stage-1 acceptance group regressions`, in
1,003 s on a heavily loaded machine. It runs as its own hosted job, in parallel
with the other groups.

`compiled_fixture_support.sh` now makes read-only package caches removable.
Before this change, the package tests printed PASS and then failed in cleanup.

### New issues (real behaviour that fails or has no test)

Failing tests, kept in the tree but not wired into CI:

- **`--panic-on-overflow` emits invalid IR.** opt reports "instruction expected
  to be numbered '%14' or greater" at the checked add.
  `tests/misc_root_tests/test_overflow_panic.seen` reproduces it.
- **The `?` try operator gives the wrong result.**
  `tests/syntax/test_result_try.seen` compiles but exits 1.
- **Generic class fields go wrong.** `tests/oop/test_generic_classes.seen`
  passes 8/10; the Pair second value and Pair swap are wrong.
- **The TEE stub round trip aborts at run time.**
  `tests/codegen/test_tee_stub_roundtrip.seen` exits 134.
- **`seen_package_map_columns.sh` crashes** (core dump) after its fuzz phase.
- **`seen_pkg_prebuild_artifact_symbols.sh` behaves differently by
  environment.** It passes standalone but fails inside the stage-1
  acceptance environment.
- **`seen_program_reproducibility_runtime.sh` fails a tamper check.** Its
  two-builder build and certification succeed, then the root-mutation
  negative check fails.
- **FEL-3133:** the coverage plus UBSan instrumented binary crashes
  (CORE-REL-002).

Gaps with no real test at all:

- No test checks that decorators (unroll, prefetch, vectorize, align,
  noinline/cold, tail call) take effect in IR.
- No runnable WASM target test.
- Android packaging (`bundle_android.sh`, `package_android_apk.sh`) is never
  run, although Android is a listed target.
- Byte-identical deterministic native output (compile twice and compare
  binaries) has no test outside the failing two-builder runtime test.
  `validate_determinism.sh` only compares diagnostics.
- Nothing checks the archive limits in the Go client (`DefaultLimits()`)
  against `contracts/package-registry/v1/fixtures/archive-policy-v1.json`.
- `seen test --jobs N>1` is rejected by design (exit 2), so it has no
  happy-path test.

## Tests that rely on the unmigrated-test switch (measured 2026-11-12)

The release gate forbids `SEEN_INTERNAL_UNMIGRATED_TESTS`, but the integration
runners default it to `1`. This section measures which tests fail with the
switch forced to `0`.

**Setup:**

- **Compiler:** integration build `builders/seen-integ-oomfix` (sha256
  `6825389b…`, built from `ef9ec606`).
- **Source:** `ef9ec606`.

**What was run:**

- **(A)** `seen check` on all 1,542 test, example and fixture sources, with
  the switch off. Each failure was re-checked with the switch on.
- **(B)** Every stage-1 acceptance script (112) and every run_fixture
  program (65), with the switch off. Failures were re-run with it on.
- The multilingual e2e suite, with the switch off.

The per-test list, with error codes, is
`docs/testing/unmigrated-switch-failures-2026-11.tsv`. Only failures that
appear when the switch is turned off are listed. Failures that also happen with
the switch on are pre-existing and are not counted.

| Surface | Fail only with switch off | Pass | Fail either way |
|---|---|---|---|
| Sources, `seen check` | 620 (+1 that exceeded the 16 GiB job cap) | 546 | 375 |
| Acceptance scripts | 42 | 37 | 33 |
| run_fixture programs | 30 | 29 | 6 |
| e2e | 11 tests (`test_keywords_types` in all 6 languages, `test_keywords_parse` in 5), all `E_MISSING_FIELD` | | |

Classification of the 693 switch-dependent items. The rules are applied per
error message; the `primary` column in the TSV holds the result:

| Group | Items | Meaning |
|---|---|---|
| Slop to delete | 0 | Everything the audit rules mark as slop was already removed. Integration merged the first audit pass, and nothing else here is hollow. |
| Checker gap (route to owners; do not rewrite tests) | 394 | Correct code rejected. The main causes are listed after this table. |
| Test code must migrate (genuine rule violations) | 240 | The test itself breaks a rule. Needs per-test review, because some Copy-type and return-convention cases are still mixed in. |
| Legitimately needs `unsafe` | 49 | The only errors are `E_UNSAFE_REQUIRED`: raw-pointer indexing, reading or assigning a mutable non-synchronised global, or calling an extern function. A shared mutable test global could instead become an immutable or synchronised global. |
| Runtime behaviour change, no compile error | 10 | Scripts and one fixture that compile but fail with drop mode on: IR-shape assertions, aborts (134), sanitizer runs. They need individual review. |

The checker gaps, by cause:

- **`unwrap()`, `unwrapErr()`, `isErr()`, `isOkay()` and `isSome()`** are
  treated as consuming the Result or Option. This accounts for about 450 of
  the use-after-move errors.
- **Fluent builder methods** (JSON builder `key`, `intProp`, `startObject`,
  and so on) consume their receiver.
- **`E_OWNERSHIP_TYPE_UNRESOLVED`** fires on code that compiles, about 300
  errors.
- **"no directory for convention summaries"** is a driver failure that occurs
  whenever a test imports compiler modules (81 files).
- **Unannotated parameters that are mutated** (`E_BORROW_IMMUTABLE`). The
  planned convention inference should infer `ref` for these.
- **Copy scalars treated as borrows.** Returning or storing a Copy scalar that
  was read through a borrow raises `E_BORROW_ESCAPES`.
- **Fresh call results.** Moving a call result such as `lexer.tokenize()` is
  treated as moving out of a container.
- **Memory blow-up.** The strict check of
  `tests/compiler_regressions/fel_1538_safetensors_reader.seen` exceeded
  16 GiB.

The defaults stay in the runners because this list is not empty.

## Verification

- **Syntax:** `bash -n` and `py_compile` pass for every added or modified
  script.
- **References:** every path referenced by `ci.yml`, `release.yml`,
  `run_ci_required.sh`, `ci_required.sh`, `run_ci_acceptance_group.sh`,
  `seen_stage1_acceptance.sh`, `seen_prebuild_gates.sh` and
  `certify_gate0_clean_checkout.sh` exists. No tracked file outside
  `CHANGELOG.md` refers to a removed file.
- **Static `ci_required.sh` portion:** the `bash -n`/`py_compile` lists, the
  unittests and 27 of 28 executed contracts pass locally without a compiler.
  The remaining one, `seen_mapped_close_ownership.sh`, refuses to run outside
  the CI containment scope, which is expected locally. The kept contracts that
  were edited also pass when run directly.
- **Quick build and quick acceptance**
  (`serial_quick_build.sh quick`, builder `seen-fel3112-dev`):
  - The compiler built in 568 s and passed the hello-world smoke test.
  - Quick acceptance (group `all`) then hit its hard-coded 1,800 s limit while
    in the io-simd group, with machine load average about 20. Every script it
    reached passed.
  - Older quick runs in the main checkout finished in 1,216–1,494 s, but they
    were on less loaded machines and had smaller suites, so they are not a
    like-for-like baseline.
- **Core group with a longer limit** (focused regression run of
  `seen_stage1_acceptance.sh --tier quick --group core`, same compiler):
  - All core scripts and 71 fixtures passed, as did the TEST-001B/TEST-001F
    runner checks, the invalid-`--jobs` check and the CORE-REL-002
    instrumented compile. This took 2,359 s under load.
  - It then stopped when the CORE-REL-002 binary (built with `--coverage
    --sanitize undefined`) crashed: UBSan SEGV in
    `initializeValueProfRuntimeRecord` (seen_tee_common.c).
  - The crash is unrelated to this audit. The block, its fixture, the compiler
    source, the runtime and the stdlib are byte-identical to the base commit.
    It is a pre-existing defect and is worth its own issue.
  - Steps after it (CORE-REL-003 PGO/LTO, external package, about 12 compiler
    unit fixtures, three scripts) were not reached in this run. None of them
    was changed by the audit.
