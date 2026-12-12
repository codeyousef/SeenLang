# Programs that fail `seen check` in both switch modes (2026-12)

The 2026-12 switch inventory (`unmigrated-switch-failures-2026-12.tsv`, commit
60f3aa668) found 360 programs that fail `seen check` both with and without
`SEEN_INTERNAL_UNMIGRATED_TESTS`. Its classifier counted them as "not
switch-related" before it applied its expected-error test, so the bucket mixed
intentional fixtures, modules that are not programs, programs checked without
their context, and real failures. This file classifies all 360.

## Method

- List: rebuilt from the inventory scan results (`fail_either_way` in the
  inventory's `final.py`); it reproduces exactly 360 paths.
- Re-check: `seen check` with every rule on (`env -u
  SEEN_INTERNAL_UNMIGRATED_TESTS`) using builder `seen-int2` (integration
  a5f9729c6) on branch `fix/triage`, each in its own 8 GiB (16 GiB for
  `compiler_seen/tests`) systemd scope.
- Context: non-English sources re-checked with `--language`; files without
  `main` traced through their importers to a program; script-staged sources
  re-checked in the layout their script builds (Vulkan native project, package
  copies, `--deterministic` project, `--feature`).
- Coverage: each expected-error file was matched to the script that runs it
  and to the code (or message) that script requires, or to the fixture's own
  `expect` header read by a directory-driven contract script.

## Counts

| Class | Count |
|---|---:|
| (a) expected-error fixture, covered by a script expecting that failure | 151 |
| (b) orphan or duplicate, deleted | 4 |
| (b) not run by any script, kept on purpose | 2 |
| (c) library module of a multi-file test (no `main`); checked through its importer | 136 |
| (c) non-English source: passes with its `--language` | 32 |
| (c) needs other context (package/project layout, `--feature`, `seen gpu emit`, generated project) | 27 |
| now passes with the current builder | 2 |
| (d) referenced and genuinely failing: test bug | 4 |
| (d) referenced and genuinely failing: compiler bug | 1 |
| (d) referenced and failing: blocked on compiler-module migration | 1 |
| **Total** | **360** |

Corrected inventory totals: the 151 class-(a) files belong with the
expected-error fixtures (512 + 151 = 663 reject as intended); 197 more check
clean in their context or are modules rather than programs (136 + 32 + 27 +
2); 6 are not run by any script (4 deleted, 2 kept). Only 6 are real
failures (class d): 2 test bugs fixed, 2 test expectations open, 1 compiler
bug with a repro, and 1 blocked on compiler-module migration.

The reverse mistake also existed: the classifier's name heuristic (`reject`,
`invalid`) counted four positive programs that fail only with the switch off
as expected-error fixtures. They are now rows in the switch inventory:
`tests/fixtures/async/process_arguments_invalid.seen` (MIGRATE, compiled and
run by `seen_async_streams_process_dns_contract.sh`),
`tests/gpu_artifacts/text_rejection_contract.seen`,
`tests/typed_gpu_compiler/ir_rejection_contract.seen` and
`ir_rejection_fuzz.seen` (BLOCKED: they import compiler modules).

## Actions

- Deleted (5ad03d203): `examples/error_demo.seen` (unreferenced; its only
  live content duplicates `safety-syntax/invalid/missing_main.seen`) and
  `examples/hello_world/{tests/basic_tests,tests/advanced_tests,benches/performance_tests}.seen`
  (pre-Seen `func` syntax since the initial release, no runner, no references).
- Kept unrun on purpose: `examples/registry-smoke/src/registry_smoke.seen`
  (byte-exact immutable registry publish fixture) and
  `tests/safety_corpus/seen_explicit/doubly_linked_list/main.seen` (line-count
  input of `conciseness.py`, like the corpus `legacy.seen` files).
- Test fixes: FEL-68 static-new regression (013bd7c2c),
  `explicit_option_store_reuse` (52efd36a0).
- Fixed (fix/soundness): the two CORE-004D `typed_receivers` negatives now
  call a real `Array<String>.contains`, so `--deterministic` still reports
  core.004d.unresolved-call (see the table).

## Compiler and stdlib bugs found

Repros are in `.seen/agent-tools/bugs/`:

| Repro | Finding |
|---|---|
| `comptime_target_binding_unknown.seen` | lexical_semantic reports E_BINDING_UNKNOWN for the comptime `target` intrinsic in check and compile; breaks `tests/codegen/test_comptime_target_predicates.seen` (native_target_smoke.sh, test_riscv64_qemu.sh). FIXED (fix/soundness): comptime if/assert conditions resolve `target`; needs a rebuild. |
| `borrow_result_of_callee_temporary_header.seen` | memory safety: check accepts `fun f(...) r: borrow T? { return x.lookup() }`; the nullable header is released on return, the caller reads None and ASan reports use-after-poison. FIXED (fix/soundness): E_BORROW_RETURN_ROOT for a header the callee owns; needs a rebuild. |
| `gpu_emit_call_graph_null_deref.seen` | regression in seen-int2 (wip86 is fine): `seen gpu emit` on any kernel panics with a null dereference at `compiler_seen/src/codegen/gpu_ir_call_graph.seen:62`; blocks every script that emits kernels. |
| `convention_inference_probe_perf.md` | the probe takes 470 s on wip86 (the inventory's INFRA row was its 300 s cap); the second convention solve takes 137 s although 480/523 modules are unchanged. On seen-int2 it stops at `compiler_seen/src/codegen/ir_struct_layout_state.seen:46` (E_BORROW_CONFLICT on `ir_codegen_state::structNames`), which also blocks `compiler_seen/tests/foreign_scalar_abi.seen`. |
| `mig-baseline/repros/string_own_extern_last_use_retained.seen` (existing) | still present in seen-int2: a String passed at its last use to an `own` extern is not moved; it keeps `tests/production_gpu_runtime/vulkan_pipeline_contract.seen` (as migrated on mig/tests-gpu-pending) above its allocation baseline. FIXED (fix/codegen-design): local type resolution marks a call argument naming a local at its last use (no later read, not loop-carried, captured, deferred, reassigned or aliased); an owning String parameter takes the local's count. Fixture `tests/fixtures/string-value/last_use_owning_argument.seen` (seen_string_value_contract.sh); needs a rebuild. |
| trait default methods (fix/codegen-design) | a trait method body was emitted into a discarded nested buffer with its parameters bound in the caller's tables; implementors had no method, vtable slot or direct call (E_UNKNOWN_METHOD). FIXED: the parser instantiates each default for every `impl Trait for Target` of the trait's module that does not write it. A trait declared in another module still gives its implementors no default (E_UNKNOWN_METHOD / E_DYN_IMPLEMENTATION). Fixture `tests/codegen/test_trait_default_methods.seen` (seen_dyn_trait_void_contract.sh); needs a rebuild. |
| dyn argument box with a String result (fix/codegen-design) | the 16-byte {data, vtable} box of a borrowed `dyn Trait` argument was released only for scalar results; a String-returning call leaked it. FIXED with the trait default fixture; needs a rebuild. |
| `getOrDefault(k, T{..})` default (fix/codegen-design) | the fresh default was never owned (no drop, ~40 B per call). FIXED: a hidden slot of `let x = map.getOrDefault(k, T{..})` owns it until x's scope ends; in an expression statement, `if` condition or `return` it is the statement's temporary; after an assignment or nested in a let initializer it stays unowned as before. Fixture `tests/fixtures/native-hashmap-ownership/get_or_default_temporary.seen` (seen_native_hashmap_codegen_contract.sh); needs a rebuild. |
| uring_contract / uring_linux lifetime baseline (fix/codegen-design) | `LinuxUringQueue.publishCancellation` freed the pending cancellation field storage-only through its borrowed receiver (inside unsafe) before reassigning it, leaking the Option payload box (24 B per cancellation). FIXED in `seen_std/src/io/linux_uring.seen`: the field is reassigned and its old Option dropped whole. Both pass in fast and ASan with seen-int3. |

## Per-file decisions

| File | Class | Codes (rules on) | Decision |
|---|---|---|---|
| `tests/fixtures/async/escaping_task_context.seen` | A | E_PROPERTY_FIELD E_TYPE_BOUND | script expects the emitted code: seen_task_context_policy_contract.sh:84 E_TYPE_BOUND |
| `tests/fixtures/async/unsafe_io_job.seen` | A | E_BINDING_UNKNOWN E_TYPE_BOUND | script expects the emitted code: seen_async_reactor_contract.sh:78 E_TYPE_BOUND |
| `tests/fixtures/async/unsafe_job.seen` | A | E_TYPE_BOUND | script expects the emitted code: seen_multithread_executor_contract.sh:173 E_TYPE_BOUND |
| `tests/fixtures/async/unsafe_owned_job.seen` | A | E_TYPE_BOUND | script expects the emitted code: seen_multithread_executor_contract.sh:176 E_TYPE_BOUND |
| `tests/fixtures/async/unsafe_pool.seen` | A | E_TYPE_BOUND | script expects the emitted code: seen_cpu_blocking_pools_contract.sh:73 E_TYPE_BOUND |
| `tests/fixtures/async/unsafe_queue.seen` | A | E_TYPE_BOUND | script expects the emitted code: seen_async_synchronization_contract.sh:76 E_TYPE_BOUND |
| `tests/fixtures/codegen-accept/invalid/unknown_field.seen` | A | E_UNKNOWN_FIELD | script expects the emitted code: seen_auto_drop_contract.sh:241 E_UNKNOWN_FIELD |
| `tests/fixtures/codegen-accept/invalid/unknown_field_write.seen` | A | E_UNKNOWN_FIELD | script expects the emitted code: seen_auto_drop_contract.sh:241 E_UNKNOWN_FIELD |
| `tests/fixtures/compiled-fixture-policy/compile_error_rejected.seen` | A | E_BINDING_UNKNOWN | seen_compiled_fixture_harness_linux_x86_64.sh expects a failed compile naming unknown_fixture_status_symbol |
| `tests/fixtures/concise-syntax/invalid/builder_argument.seen` | A | E_ARRAY_BUILDER_POSITION | script expects the emitted code: seen_concise_syntax_contract.sh:221 E_ARRAY_BUILDER_POSITION |
| `tests/fixtures/concise-syntax/invalid/builder_no_index.seen` | A | E_ARRAY_BUILDER_INDEX E_BINDING_UNKNOWN | script expects the emitted code: seen_concise_syntax_contract.sh:223 E_ARRAY_BUILDER_INDEX |
| `tests/fixtures/concise-syntax/invalid/builder_no_value.seen` | A | E_ARRAY_BUILDER_VALUE E_BINDING_UNKNOWN | script expects the emitted code: seen_concise_syntax_contract.sh:224 E_ARRAY_BUILDER_VALUE |
| `tests/fixtures/concise-syntax/invalid/builder_two_sizes.seen` | A | E_ARRAY_BUILDER_SIZE E_BINDING_UNKNOWN | script expects the emitted code: seen_concise_syntax_contract.sh:225 E_ARRAY_BUILDER_SIZE |
| `tests/fixtures/concise-syntax/invalid/builder_untyped.seen` | A | E_ARRAY_BUILDER_TYPE E_BINDING_UNKNOWN | script expects the emitted code: seen_concise_syntax_contract.sh:222 E_ARRAY_BUILDER_TYPE |
| `tests/fixtures/concise-syntax/invalid/compound_in_lambda.seen` | A | E_COMPOUND_TARGET | script expects the emitted code: seen_concise_syntax_contract.sh:242 E_COMPOUND_TARGET |
| `tests/fixtures/concise-syntax/invalid/data_mutable_field.seen` | A | E_DATA_MUTABLE_FIELD | script expects the emitted code: seen_concise_syntax_contract.sh:206 E_DATA_MUTABLE_FIELD |
| `tests/fixtures/concise-syntax/invalid/default_reads_later_field.seen` | A | E_DEFAULT_FIELD_ORDER | script expects the emitted code: seen_concise_syntax_contract.sh:240 E_DEFAULT_FIELD_ORDER \| seen_concise_syntax_contract.sh:245 E_DEFAULT_FIELD_ORDER |
| `tests/fixtures/concise-syntax/invalid/duplicate_field.seen` | A | E_DUPLICATE_FIELD | script expects the emitted code: seen_concise_syntax_contract.sh:226 E_DUPLICATE_FIELD |
| `tests/fixtures/concise-syntax/invalid/duplicate_named_argument.seen` | A | E_DUPLICATE_ARGUMENT | script expects the emitted code: seen_concise_syntax_contract.sh:239 E_DUPLICATE_ARGUMENT |
| `tests/fixtures/concise-syntax/invalid/inherited_missing_field.seen` | A | E_MISSING_FIELD | script expects the emitted code: seen_concise_syntax_contract.sh:241 E_MISSING_FIELD |
| `tests/fixtures/concise-syntax/invalid/missing_field_cross_module.seen` | A | E_MISSING_FIELD | script expects the emitted code: seen_concise_syntax_contract.sh:229 E_MISSING_FIELD |
| `tests/fixtures/concise-syntax/invalid/missing_field_literal.seen` | A | E_MISSING_FIELD | script expects the emitted code: seen_concise_syntax_contract.sh:227 E_MISSING_FIELD |
| `tests/fixtures/concise-syntax/invalid/missing_field_positional.seen` | A | E_MISSING_FIELD | script expects the emitted code: seen_concise_syntax_contract.sh:228 E_MISSING_FIELD |
| `tests/fixtures/concise-syntax/invalid/positional_after_named.seen` | A | E_CONSTRUCTOR_ARGUMENT | script expects the emitted code: seen_concise_syntax_contract.sh:237 E_CONSTRUCTOR_ARGUMENT |
| `tests/fixtures/concise-syntax/invalid/static_mutable.seen` | A | E_STATIC_MUTABLE | script expects the emitted code: seen_concise_syntax_contract.sh:218 E_STATIC_MUTABLE |
| `tests/fixtures/concise-syntax/invalid/static_runtime_initializer.seen` | A | E_STATIC_CONSTANT_INITIALIZER | script expects the emitted code: seen_concise_syntax_contract.sh:217 E_STATIC_CONSTANT_INITIALIZER |
| `tests/fixtures/concise-syntax/invalid/too_many_arguments.seen` | A | E_CONSTRUCTOR_ARGUMENT | script expects the emitted code: seen_concise_syntax_contract.sh:238 E_CONSTRUCTOR_ARGUMENT |
| `tests/fixtures/concise-syntax/invalid/unknown_chain_root.seen` | A | E_BINDING_UNKNOWN | script expects the emitted code: seen_concise_syntax_contract.sh:236 E_BINDING_UNKNOWN |
| `tests/fixtures/concise-syntax/invalid/unknown_method_bound.seen` | A | E_UNKNOWN_METHOD | script expects the emitted code: seen_concise_syntax_contract.sh:235 E_UNKNOWN_METHOD |
| `tests/fixtures/concise-syntax/invalid/unknown_method_class.seen` | A | E_UNKNOWN_METHOD | script expects the emitted code: seen_concise_syntax_contract.sh:233 E_UNKNOWN_METHOD |
| `tests/fixtures/concise-syntax/invalid/unknown_method_inherited.seen` | A | E_UNKNOWN_METHOD | script expects the emitted code: seen_concise_syntax_contract.sh:234 E_UNKNOWN_METHOD |
| `tests/fixtures/concise-syntax/invalid/unknown_named_argument.seen` | A | E_UNKNOWN_FIELD | script expects the emitted code: seen_concise_syntax_contract.sh:232 E_UNKNOWN_FIELD |
| `tests/fixtures/current_limitations/capability_imported_effect_alias_entry.seen` | A | E005 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/capability_imported_effect_missing_entry.seen` | A | E005 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/capability_missing_effect.seen` | A | E005 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/effect_method_wrong.seen` | A | E005 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/sealed_alias_entry.seen` | A | E007 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/sealed_cross_module_entry.seen` | A | E007 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/send_annotation_imported_invalid_entry.seen` | A | E_PROPERTY_FIELD | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/send_annotation_invalid_field.seen` | A | E_PROPERTY_FIELD | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/send_conditional_generic_invalid.seen` | A | E_TYPE_BOUND | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/send_conditional_generic_pointer_invalid.seen` | A | E_PROPERTY_FIELD | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/share_annotation_imported_invalid_entry.seen` | A | E_PROPERTY_FIELD | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/share_annotation_invalid_field.seen` | A | E_PROPERTY_FIELD | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/unresolved_free_call.seen` | A | E009 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/current_limitations/when_enum_non_exhaustive.seen` | A | E008 | seen_fix_regressions.sh run_check_failure_case pattern matches |
| `tests/fixtures/default-constant-arguments/mutable_constant.seen` | A | E_DEFAULT_NOT_CONSTANT | seen_default_constant_arguments_contract.sh expects E_DEFAULT_NOT_CONSTANT |
| `tests/fixtures/default-constant-arguments/unsupported_char_constant.seen` | A | E_DEFAULT_NOT_CONSTANT | seen_default_constant_arguments_contract.sh expects E_DEFAULT_NOT_CONSTANT |
| `tests/fixtures/default-constant-arguments/unsupported_constant_initializer.seen` | A | E_DEFAULT_NOT_CONSTANT | seen_default_constant_arguments_contract.sh expects E_DEFAULT_NOT_CONSTANT |
| `tests/fixtures/default-constant-arguments/unsupported_expression.seen` | A | E_DEFAULT_NOT_CONSTANT | seen_default_constant_arguments_contract.sh expects E_DEFAULT_NOT_CONSTANT |
| `tests/fixtures/fel-1535/parameter_call_defaults.seen` | A | E_DEFAULT_NOT_CONSTANT | seen_unimported_extension_contract.sh expects >= 2 E_DEFAULT_NOT_CONSTANT (2 emitted) |
| `tests/fixtures/fel-1535/unimported_extension.seen` | A | E009 | seen_unimported_extension_contract.sh expects E009 unresolved function `lines` (check and compile) |
| `tests/fixtures/fel-1535/wrong_argument.seen` | A | E015 | seen_unimported_extension_contract.sh expects rejection (E015 argument type) |
| `tests/fixtures/fel-1535/wrong_receiver.seen` | A | E_UNKNOWN_METHOD | script expects the emitted code: seen_unimported_extension_contract.sh:73 E_UNKNOWN_METHOD |
| `tests/fixtures/lexer-literals/two-scalars.seen` | A | E_LEXER | script expects the emitted code: seen_lexer_literal_errors.sh:25 E_LEXER \| seen_lexer_literal_errors.sh:26 E_LEXER \| seen_lexer_literal_errors.sh:27 E_LE |
| `tests/fixtures/result-string-unwrap/unknown_method.seen` | A | E_UNKNOWN_METHOD | seen_result_string_unwrap_contract.sh expects E_UNKNOWN_METHOD 'String' has no method 'isErr' in both switch modes |
| `tests/fixtures/safety-borrow/invalid/escapes_borrow_field.seen` | A | E_BORROW_ESCAPES E_TYPE_UNKNOWN | directory contract script; fixture header code is emitted |
| `tests/fixtures/safety-borrow/languages/ref_function_borrow_type_ja.seen` | A | E003 | expected-error fixture in --language ja; emits E_BORROW_IMMUTABLE, matching its header/script |
| `tests/fixtures/safety-link/invalid/link_field_binding.seen` | A | E_LINK_FIELD_BINDING | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_field_return.seen` | A | E_LINK_FIELD_BINDING | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_field_store.seen` | A | E_LINK_FIELD_BINDING E_NULLABLE_UNCHECKED | directory contract script; fixture header code is emitted |
| `tests/fixtures/safety-link/invalid/link_free_through_link.seen` | A | E_LINK_NOT_OWNER | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_generic_without_bound.seen` | A | E_LINK_TARGET | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_internal_builtin.seen` | A | E_LINK_INTERNAL | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_parallel_capture.seen` | A | E_LINK_SEND | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_parallel_capture_object.seen` | A | E_LINK_SEND | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_send_field.seen` | A | E_LINK_SEND | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_send_linkable_class.seen` | A | E_LINK_SEND | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_target_builtin.seen` | A | E_LINK_TARGET | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_target_enum.seen` | A | E_LINK_TARGET | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_target_trait.seen` | A | E_LINK_TARGET | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-link/invalid/link_target_value_class.seen` | A | E_LINK_TARGET | directory contract script (seen_link_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-mode/invalid/move_moves.seen` | A | E_OWNERSHIP_USE_AFTER_MOVE | script expects the emitted code: seen_safety_mode_contract.sh:125 E_OWNERSHIP_USE_AFTER_MOVE |
| `tests/fixtures/safety-mode/invalid/own_moves.seen` | A | E_OWNERSHIP_USE_AFTER_MOVE | script expects the emitted code: seen_safety_mode_contract.sh:125 E_OWNERSHIP_USE_AFTER_MOVE |
| `tests/fixtures/safety-own/invalid/partial_move_whole_used_ar.seen` | A | E003 | expected-error fixture in --language ar; emits E_OWNERSHIP_USE_AFTER_MOVE, matching its header/script |
| `tests/fixtures/safety-own/invalid/take_computed_place.seen` | A | E_OWNERSHIP_TAKE_PLACE | directory contract script (seen_safety_ownership_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-own/unresolved/replace_three_arguments.seen` | A | E009 | seen_safety_ownership_contract.sh expects E009 for look-alike take/replace calls |
| `tests/fixtures/safety-own/unresolved/take_two_arguments.seen` | A | E009 | seen_safety_ownership_contract.sh expects E009 for look-alike take/replace calls |
| `tests/fixtures/safety-region/invalid/escape_parallel_for.seen` | A | E_CAPTURE_SHARE E_REGION_ESCAPE | directory contract script; fixture header code is emitted |
| `tests/fixtures/safety-region/invalid/escape_throw.seen` | A | E_REGION_ESCAPE E_THROW_UNSUPPORTED | directory contract script; fixture header code is emitted |
| `tests/fixtures/safety-syntax/invalid/convention_twice.seen` | A | E_SYNTAX_CONVENTION | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/for_ref_missing_in.seen` | A | E_SYNTAX_FOR_REF | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/for_ref_missing_in_ar.seen` | A | E003 | expected-error fixture in --language ar; emits E_SYNTAX_FOR_REF, matching its header/script |
| `tests/fixtures/safety-syntax/invalid/missing_main.seen` | A | E003 | seen_safety_syntax_contract.sh: // expect: E003 |
| `tests/fixtures/safety-syntax/invalid/receiver_not_first.seen` | A | E_SYNTAX_RECEIVER | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/receiver_twice.seen` | A | E_SYNTAX_RECEIVER | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/ref_binding_literal.seen` | A | E_SYNTAX_REF_BINDING | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/ref_binding_literal_ar.seen` | A | E003 | expected-error fixture in --language ar; emits E_SYNTAX_REF_BINDING, matching its header/script |
| `tests/fixtures/safety-syntax/invalid/ref_binding_literal_ja.seen` | A | E003 | expected-error fixture in --language ja; emits E_SYNTAX_REF_BINDING, matching its header/script |
| `tests/fixtures/safety-syntax/invalid/ref_binding_literal_zh.seen` | A | E003 | expected-error fixture in --language zh; emits E_SYNTAX_REF_BINDING, matching its header/script |
| `tests/fixtures/safety-syntax/invalid/ref_binding_missing_initializer.seen` | A | E_SYNTAX_REF_BINDING | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/ref_binding_typed_missing_initializer.seen` | A | E_SYNTAX_REF_BINDING | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/reserved_name_ar.seen` | A | E003 | expected-error fixture in --language ar; emits E_SYNTAX_RESERVED_NAME, matching its header/script |
| `tests/fixtures/safety-syntax/invalid/reserved_name_block_lambda.seen` | A | E_SYNTAX_RESERVED_NAME | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/reserved_name_lambda.seen` | A | E_SYNTAX_RESERVED_NAME | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/reserved_name_match.seen` | A | E_SYNTAX_RESERVED_NAME | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/reserved_name_param.seen` | A | E_SYNTAX_RESERVED_NAME | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-syntax/invalid/return_convention_own.seen` | A | E_SYNTAX_RETURN_CONVENTION | directory contract script (seen_safety_syntax_contract.sh); the fixture's expect header code is emitted |
| `tests/fixtures/safety-unsafe/invalid/safe_pointer_extern.seen` | A | E_UNSAFE_SAFE_DECLARATION | seen_unsafe_enforcement.sh expects E_UNSAFE_SAFE_DECLARATION |
| `tests/fixtures/safety-unsafe/invalid/safe_seen_function.seen` | A | E_UNSAFE_SAFE_DECLARATION | seen_unsafe_enforcement.sh expects E_UNSAFE_SAFE_DECLARATION "only a foreign" |
| `tests/fixtures/sync/foundation-name-spoof-invalid.seen` | A | E_PROPERTY_FIELD | script expects the emitted code: seen_sync_capture_fixtures.sh:48 E_PROPERTY_FIELD |
| `tests/fixtures/sync/legacy-sync-invalid.seen` | A | E_PROPERTY_LEGACY | seen_parallel_for_codegen_regression.sh expect_check_failure (code matches) |
| `tests/fixtures/sync/parallel-capture-bare-field.seen` | A | E_CAPTURE_FIELD | script expects the emitted code: seen_sync_capture_fixtures.sh:49 E_CAPTURE_FIELD |
| `tests/fixtures/sync/parallel-capture-call-unshareable.seen` | A | E_CAPTURE_SHARE | script expects the emitted code: seen_sync_capture_fixtures.sh:51 E_CAPTURE_SHARE \| seen_sync_capture_fixtures.sh:55 E_CAPTURE_SHARE |
| `tests/fixtures/sync/parallel-capture-mutable-global.seen` | A | E_CAPTURE_MUTABLE | script expects the emitted code: seen_sync_capture_fixtures.sh:50 E_CAPTURE_MUTABLE |
| `tests/fixtures/sync/parallel-capture-mutable.seen` | A | E_CAPTURE_MUTABLE | seen_parallel_for_codegen_regression.sh expect_check_failure (code matches) |
| `tests/fixtures/sync/parallel-capture-unshareable.seen` | A | E_CAPTURE_SHARE | seen_parallel_for_codegen_regression.sh expect_check_failure (code matches) |
| `tests/fixtures/sync/send-share-invalid.seen` | A | E_PROPERTY_FIELD E_PROPERTY_MUTABLE_FIELD | script expects the emitted code: seen_sync_capture_fixtures.sh:47 E_PROPERTY_FIELD,E_PROPERTY_MUTABLE_FIELD |
| `tests/fixtures/sync/share-generic-bound-invalid.seen` | A | E_TYPE_BOUND | seen_parallel_for_codegen_regression.sh expect_check_failure (code matches) |
| `tests/fixtures/unsupported-throw/main.seen` | A | E_THROW_UNSUPPORTED | seen_unsupported_throw_diagnostic.sh expects E_THROW_UNSUPPORTED (check and compile) |
| `tests/fixtures/unsupported-throw/spanish.seen` | A | E003 | seen_unsupported_throw_diagnostic.sh (es) expects E_THROW_UNSUPPORTED; checked with --language es |
| `tests/inference_simd/bad_arity.seen` | A | E_SIMD_ARITY | script expects the emitted code: seen_inf_simd_a.sh:58 E_SIMD_ARITY \| seen_inf_simd_a.sh:60 E_SIMD_ARITY |
| `tests/inference_simd/bad_arm_arity.seen` | A | E_OWNERSHIP_TYPE_UNRESOLVED E_SIMD_ARITY | script expects the emitted code: seen_inf_simd_c.sh:27 E_SIMD_ARITY |
| `tests/inference_simd/bad_lane.seen` | A | E_SIMD_LANE | script expects the emitted code: seen_inf_simd_a.sh:58 E_SIMD_LANE \| seen_inf_simd_a.sh:62 E_SIMD_LANE |
| `tests/inference_simd/bad_mask.seen` | A | E_SIMD_MASK | script expects the emitted code: seen_inf_simd_a.sh:58 E_SIMD_MASK \| seen_inf_simd_a.sh:61 E_SIMD_MASK |
| `tests/inference_simd/bad_operation_arity.seen` | A | E_OWNERSHIP_TYPE_UNRESOLVED E_SIMD_ARITY | script expects the emitted code: seen_inf_simd_d.sh:37 E_SIMD_ARITY \| seen_inf_simd_d.sh:39 E_SIMD_ARITY |
| `tests/inference_simd/bad_operation_lane.seen` | A | E_SIMD_LANE | script expects the emitted code: seen_inf_simd_d.sh:37 E_SIMD_LANE \| seen_inf_simd_d.sh:40 E_SIMD_LANE |
| `tests/inference_simd/bad_operation_name.seen` | A | E_OWNERSHIP_TYPE_UNRESOLVED E_SIMD_OPERATION | script expects the emitted code: seen_inf_simd_d.sh:37 E_SIMD_OPERATION \| seen_inf_simd_d.sh:41 E_SIMD_OPERATION |
| `tests/inference_simd/bad_shuffle_dynamic.seen` | A | E_SIMD_INDEX | script expects the emitted code: seen_inf_simd_d.sh:42 E_SIMD_INDEX |
| `tests/inference_simd/bad_shuffle_index.seen` | A | E_SIMD_INDEX | script expects the emitted code: seen_inf_simd_d.sh:42 E_SIMD_INDEX |
| `tests/inference_simd/bad_x86_dot.seen` | A | E_SIMD_LANE | script expects the emitted code: seen_inf_simd_b.sh:41 E_SIMD_LANE \| seen_inf_simd_b.sh:43 E_SIMD_LANE |
| `tests/inference_simd/bad_x86_target.seen` | A | E_SIMD_TARGET | script expects the emitted code: seen_inf_simd_b.sh:41 E_SIMD_TARGET |
| `tests/production_gpu_runtime/allocator_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/buffer_region_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/buffer_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/context_lease_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/context_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/cuda_staging_share_rejected.seen` | A | E_LINK_SEND | seen_gpu_cuda_staging.sh expects E_LINK_SEND |
| `tests/production_gpu_runtime/device_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/staging_ring_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/staging_slice_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/vulkan_mapping_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/vulkan_staging_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/vulkan_stream_share_rejected.seen` | A | E_TYPE_BOUND | gpu runtime scripts (a/b/c/d, vulkan_mapping/staging) expect E_TYPE_BOUND |
| `tests/production_gpu_runtime/vulkan_transfer_share_rejected.seen` | A | E_TYPE_BOUND | seen_gpu_vulkan_transfer.sh expects E_TYPE_BOUND |
| `tests/safety_corpus/bugs/data_race/main.seen` | A | E_CAPTURE_MUTABLE | safety_corpus/run_corpus.sh: compile-rejected rows in results.tsv (same code) |
| `tests/safety_corpus/bugs/send_non_thread_safe/main.seen` | A | E_CAPTURE_SHARE | safety_corpus/run_corpus.sh: compile-rejected rows in results.tsv (same code) |
| `tests/safety_corpus/bugs/uninit_field/main.seen` | A | E_MISSING_FIELD | safety_corpus/run_corpus.sh: compile-rejected rows in results.tsv (same code) |
| `tests/safety_corpus/bugs/use_after_move_annotated/main.seen` | A | E_OWNERSHIP_USE_AFTER_MOVE | safety_corpus/run_corpus.sh: compile-rejected rows in results.tsv (same code) |
| `tests/safety_corpus/bugs/use_after_move_branch/main.seen` | A | E_OWNERSHIP_POSSIBLY_MOVED | safety_corpus/run_corpus.sh: compile-rejected rows in results.tsv (same code) |
| `tests/typed_gpu_compiler/frontend_bad_width.seen` | A | E_GPU_RESOURCE | seen_gpu_ir_a.sh expect_rejected (code matches) |
| `tests/typed_gpu_compiler/frontend_bad_workgroup.seen` | A | E_GPU_WORKGROUP | seen_gpu_ir_a.sh expect_rejected (code matches) |
| `tests/typed_gpu_compiler/frontend_class_method.seen` | A | E_GPU_SIGNATURE | seen_gpu_ir_a.sh expect_rejected (code matches) |
| `tests/typed_gpu_compiler/frontend_fragment_unsupported.seen` | A | E_GPU_SIGNATURE | seen_gpu_ir_a.sh expect_rejected E_GPU_SIGNATURE (compile) |
| `tests/typed_gpu_compiler/frontend_readonly_write.seen` | A | E_GPU_ACCESS | seen_gpu_ir_a.sh expect_rejected (code matches) |
| `tests/typed_gpu_compiler/frontend_vertex_unsupported.seen` | A | E_GPU_SIGNATURE | seen_gpu_ir_a.sh expect_rejected E_GPU_SIGNATURE (compile) |
| `tests/typed_gpu_compiler/frontend_writeonly_read.seen` | A | E_GPU_ACCESS | seen_gpu_ir_a.sh expect_rejected (code matches) |
| `tests/typed_gpu_compiler/precision_cpu_rejected.seen` | A | E009 | seen_gpu_ir_c.sh expects E009 |
| `tests/typed_gpu_compiler/precision_unknown_call.seen` | A | E_GPU_UNSUPPORTED | seen_gpu_ir_c.sh expects E_GPU_UNSUPPORTED |
| `tests/typed_gpu_compiler/rejection_graphics.seen` | A | E_GPU_SIGNATURE | seen_gpu_ir_e.sh gpu reflect expects E_GPU_SIGNATURE |
| `tests/typed_gpu_compiler/rejection_host.seen` | A | E_GPU_UNSUPPORTED | script expects the emitted code: seen_gpu_ir_a.sh:45 E_GPU_UNSUPPORTED \| seen_gpu_ptx_a.sh:54 E_GPU_UNSUPPORTED \| seen_gpu_spirv_a.sh:41 E_GPU_UNSUPPORTE |
| `examples/error_demo.seen` | B-del | E003 | DELETED (5ad03d203): orphan: no script or doc references it; its only live content is a file without main, duplicating tests/fixtures/safety-syntax/invalid/missing_main.seen (E003) |
| `examples/hello_world/benches/performance_tests.seen` | B-del | E003 | DELETED (5ad03d203): orphan since the initial release: pre-Seen `func` syntax, no Seen.toml/test runner, no script or doc references |
| `examples/hello_world/tests/advanced_tests.seen` | B-del | E003 | DELETED (5ad03d203): orphan since the initial release: pre-Seen `func` syntax, no Seen.toml/test runner, no script or doc references |
| `examples/hello_world/tests/basic_tests.seen` | B-del | E003 | DELETED (5ad03d203): orphan since the initial release: pre-Seen `func` syntax, no Seen.toml/test runner, no script or doc references |
| `examples/registry-smoke/src/registry_smoke.seen` | B-keep | E003 | byte-exact immutable registry publish fixture (README); source is never compiled; must not be edited |
| `tests/safety_corpus/seen_explicit/doubly_linked_list/main.seen` | B-keep | E_OWNERSHIP_TYPE_UNRESOLVED E_TYPE_UNKNOWN | line-count input of safety_corpus/conciseness.py only (like legacy.seen); never compiled. Uses a Pool<> type that does not exist; its safe/ counterpart is itself compile-rejected in results.tsv (E_NULLABLE_UNCHECKED), so it stays a measurement file |
| `compiler_seen/tests/native_builder_owner_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `compiler_seen/tests/native_map_owner_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `seen_std/tests/async/cpu_stress_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `seen_std/tests/async/dns_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `seen_std/tests/async/dns_wire_corpus_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `seen_std/tests/async/io_stress_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `seen_std/tests/async/stress_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/codegen/test_imported_class_methods_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/compiler_regressions/dyn_method_modules/consumer.seen` | C-lib | E003 | library module; checked through tests/compiler_regressions/dyn_method_arguments.seen=TSV:GAP |
| `tests/compiler_regressions/dyn_method_modules/free_names.seen` | C-lib | E003 | library module; checked through tests/compiler_regressions/dyn_method_arguments.seen=TSV:GAP |
| `tests/compiler_regressions/dyn_method_modules/protocol.seen` | C-lib | E003 | library module; checked through tests/compiler_regressions/dyn_method_arguments.seen=TSV:GAP |
| `tests/compiler_regressions/dyn_method_modules/provider.seen` | C-lib | E003 | library module; checked through tests/compiler_regressions/dyn_method_arguments.seen=TSV:GAP |
| `tests/cross_platform_asynchronous_i_o/contract_scenarios.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/cross_platform_asynchronous_i_o/fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/cross_platform_asynchronous_i_o/iocp_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/cross_platform_asynchronous_i_o/queue_invariants.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/cross_platform_asynchronous_i_o/uring_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/cross_platform_asynchronous_i_o/worker_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/expanded_gate_0_accelerator_certification/cuda_foundation/src/driver.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/expanded_gate_0_accelerator_certification/cuda_foundation/src/reflection.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/async/generic_borrow_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/async/imported_job.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/async/move_job_witness_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/borrow-method-results/method_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/codegen-accept/generic_extern_lib.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/concise-syntax/happy/concise_lib.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/concise-syntax/happy/prelude_shadow_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/concise-syntax/happy/static_constants_lib.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/concise-syntax/invalid/missing_field_lib.seen` | C-lib | E003 | library module; checked through tests/fixtures/concise-syntax/invalid/missing_field_cross_module.seen=fail360 |
| `tests/fixtures/core-003b/happy/runtime/alpha.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-003b/happy/runtime/leaf.seen` | C-lib | E003 | library module; checked through tests/fixtures/core-003b/happy/runtime/app.seen=pass |
| `tests/fixtures/core-004d/CORE-004D_alias_method/support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_alias_result/support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_annotation_boundary/boundary.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_effect_path/leaf.seen` | C-lib | E003 | library module; checked through tests/fixtures/core-004d/CORE-004D_effect_path/main.seen=pass |
| `tests/fixtures/core-004d/CORE-004D_effect_path/middle.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_generic_receivers/caller_types.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_generic_receivers/class_repair_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_generic_receivers/structural_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_generic_receivers/support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_graph_happy/pure_dep.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_import_reject/imported_noise.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_mode_parity/parity_dep.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004d/CORE-004D_typed_receivers/support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-004f/corpus/multi-module/src/value.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/core-rel-003/happy/helper.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/current_limitations/capability_imported_effect_dep.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/current_limitations/sealed_alias_base.seen` | C-lib | E003 | library module; checked through tests/fixtures/current_limitations/sealed_alias_entry.seen=fail360 |
| `tests/fixtures/current_limitations/sealed_cross_module_base.seen` | C-lib | E003 | library module; checked through tests/fixtures/current_limitations/sealed_cross_module_entry.seen=fail360 |
| `tests/fixtures/current_limitations/send_annotation_imported_invalid_dep.seen` | C-lib | E003 | library module; checked through tests/fixtures/current_limitations/send_annotation_imported_invalid_entry.seen=fail360 |
| `tests/fixtures/current_limitations/share_annotation_imported_invalid_dep.seen` | C-lib | E003 | library module; checked through tests/fixtures/current_limitations/share_annotation_imported_invalid_entry.seen=fail360 |
| `tests/fixtures/default-constant-arguments/imported_defaults.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1535/array_collision_library.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1535/extension_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1544-1549/float_cast_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1550/scalar_provider.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1554-1555/result_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1570/aggregate_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1571/pointer_cast_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1572/aggregate_argument_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1573/result_literal_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1574/aggregate_field_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1575/nested_aggregate_address_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1577/shift_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1578/default_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1583/model.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1583/view.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1585/aggregate_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/fel-1586/option_payload_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/generic-class-drop/guard.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/generic-field-values/context-argument/buckets.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/generic-field-values/transitive/buffer.seen` | C-lib | E003 | library module; checked through tests/fixtures/generic-field-values/transitive/main.seen=pass |
| `tests/fixtures/generic-field-values/transitive/factory.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/narrow-scalar-abi/narrow_scalar_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/native-hashmap-ownership/split/factory.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/option-consuming-extraction/function_borrow_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/option-consuming-extraction/nullable_signature_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/option-free-layout/option_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/reprc-generic-abi/prebuilt/producer/src/value.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/reprc-generic-abi/span_probe.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/result-string-unwrap/support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/result_generic_payload_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-borrow/modules/a4_bank.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/copy_bounds/library.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/copy_callbacks/library.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/copy_layout/library.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/cross_module/shop.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/dynamic_traits/contracts.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/global_getters/left.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/global_getters/right.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-infer/terminal/helpers.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-link/invalid/identities/left.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-link/invalid/identities/right.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-own/crossmodule/widget.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/safety-own/raw-owner-instance/parker.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/c13_engine_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/c13_imported_game_engine_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/c13_imported_generic_store_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/c13_imported_helper_global_state_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/c13_keyboard_types_module.seen` | C-lib | E003 | library module; checked through tests/fixtures/seen_fixes/c13_cross_module_engine_entry.seen=pass |
| `tests/fixtures/seen_fixes/c13_module_const_local_bind_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/c13_module_level_class_state_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/c13_module_level_game_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/d15_empty_class_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/d15_function_only_module.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/package_local_duplicate_const_a.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/seen_fixes/package_local_duplicate_const_b.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/test-002a/failure-probe/helper.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/test-002a/package_map_columns/support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/fixtures/test-002a/pgo-cross/helper.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/gpu_scalar_words/packed_numeric_goldens.seen` | C-lib | E003 | library module; checked through tests/gpu_scalar_words/amdgpu_numeric_contract.seen=TSV:BLOCKED tests/gpu_scalar_words/metal_numeric_contract.seen=TSV:BLOCKED tests/gpu_scalar_words/ptx_numeric_contract.seen=TSV:BLOCKED tests/gpu_scalar_words/spirv_numeric_contract.seen=TSV:BLOCKED |
| `tests/gpu_scalar_words/ptx_scalar_witness.seen` | C-lib | E003 | library module; checked through tests/gpu_scalar_words/ptx_numeric_contract.seen=TSV:BLOCKED |
| `tests/gpu_scalar_words/spirv_scalar_witness.seen` | C-lib | E003 | library module; checked through tests/gpu_scalar_words/spirv_numeric_contract.seen=TSV:BLOCKED |
| `tests/gpu_scalar_words/word_bits.seen` | C-lib | E003 | library module; checked through tests/gpu_scalar_words/ptx_numeric_contract.seen=TSV:BLOCKED tests/gpu_scalar_words/spirv_numeric_contract.seen=TSV:BLOCKED |
| `tests/inference_simd/benchmark_statistics.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/inference_simd/bounds_fixture_support.seen` | C-lib | E003 | library module; checked through tests/inference_simd/bounds_proof_contract.seen=TSV:BLOCKED tests/inference_simd/bounds_proof_fuzz.seen=TSV:BLOCKED |
| `tests/inference_simd/dot_benchmark_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/inference_simd/dot_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/inference_simd/iq3_xxs_golden.seen` | C-lib | E003 | library module; checked through tests/inference_simd/quantized_benchmark.seen=TSV:MIGRATED tests/inference_simd/quantized_corpus.seen=TSV:MIGRATED tests/inference_simd/quantized_metadata_fuzz.seen=TSV:MIGRATED |
| `tests/inference_simd/quantized_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/production_gpu_runtime/async_soak_fixture_support.seen` | C-lib | E003 | library module; checked through tests/production_gpu_runtime/async_stress_soak_contract.seen=fail360 |
| `tests/production_gpu_runtime/buffer_region_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/production_gpu_runtime/device_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/production_gpu_runtime/provider_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/production_gpu_runtime/resource_assertions.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/production_gpu_runtime/resource_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/production_gpu_runtime/staging_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/production_gpu_runtime/vulkan_fixture_support.seen` | C-lib | E003 | library module; checked through tests/production_gpu_runtime/vulkan_properties_contract.seen=TSV:MIGRATE tests/production_gpu_runtime/vulkan_properties_fuzz.seen=TSV:MIGRATE |
| `tests/production_gpu_runtime/vulkan_mapping_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/spir_v_vulkan_lowering/spirv_contract_support.seen` | C-lib | E003 | library module; checked through tests/spir_v_vulkan_lowering/capabilities_contract.seen=TSV:BLOCKED tests/spir_v_vulkan_lowering/emitter_contract.seen=TSV:BLOCKED tests/spir_v_vulkan_lowering/packed_contract.seen=TSV:BLOCKED tests/spir_v_vulkan_lowering/splat_contract.seen=TSV:BLOCKED |
| `tests/typed_gpu_compiler/ir_fixture_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/typed_gpu_compiler/ir_lowering_support.seen` | C-lib | E003 | library module; its importing program checks clean |
| `tests/typed_gpu_compiler/ir_precision_support.seen` | C-lib | E003 | library module; checked through tests/typed_gpu_compiler/ir_precision_contract.seen=TSV:BLOCKED tests/typed_gpu_compiler/ir_precision_fuzz.seen=TSV:BLOCKED |
| `tests/typed_gpu_compiler/ir_rejection_support.seen` | C-lib | E003 | library module; checked through tests/typed_gpu_compiler/ir_rejection_contract.seen=fail tests/typed_gpu_compiler/ir_rejection_fuzz.seen=fail |
| `tests/typed_gpu_compiler/ir_scalar_machine.seen` | C-lib | E003 | library module; checked through tests/typed_gpu_compiler/ir_precision_contract.seen=TSV:BLOCKED tests/typed_gpu_compiler/ir_rejection_contract.seen=fail tests/typed_gpu_compiler/ir_rejection_fuzz.seen=fail tests/typed_gpu_compiler/ir_scalar_contract.seen=TSV:BLOCKED |
| `tests/typed_gpu_compiler/ir_scalar_state.seen` | C-lib | E003 | library module; checked through tests/typed_gpu_compiler/ir_precision_contract.seen=TSV:BLOCKED tests/typed_gpu_compiler/ir_rejection_contract.seen=fail tests/typed_gpu_compiler/ir_rejection_fuzz.seen=fail tests/typed_gpu_compiler/ir_scalar_contract.seen=TSV:BLOCKED |
| `examples/hello_world/hello_arabic.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/concise-syntax/happy/arabic_concise.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/concise-syntax/happy/arabic_defer.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/concise-syntax/happy/arabic_prelude.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/concise-syntax/happy/arabic_prelude_assert.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/concise-syntax/happy/arabic_prelude_shadow.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/concise-syntax/happy/arabic_static_constants.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/fel-3121/strict/field_paths_es.seen` | C-lang | - | passes with --language es |
| `tests/fixtures/safety-borrow/languages/async_future_es.seen` | C-lang | - | `función main`: passes with --language es |
| `tests/fixtures/safety-borrow/languages/coalesce_drop_flag_ja.seen` | C-lang | - | passes with --language ja |
| `tests/fixtures/safety-borrow/languages/extension_receiver_root_ar.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/safety-borrow/languages/mutating_callback_ja.seen` | C-lang | - | passes with --language ja |
| `tests/fixtures/safety-infer/happy/arabic_method_where.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/safety-infer/happy/arabic_rules.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/safety-own/happy/consuming_partial_moves_ar.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/safety-own/happy/early_return_ar.seen` | C-lang | - | passes with --language ar |
| `tests/fixtures/string-value/test_string_value_es.seen` | C-lang | - | passes with --language es |
| `tests/memory/test_link_list_ar.seen` | C-lang | - | passes with --language ar |
| `tests/syntax/extensions/extensions_ar.seen` | C-lang | - | passes with --language ar |
| `tests/syntax/extensions/extensions_es.seen` | C-lang | - | passes with --language es |
| `tests/syntax/extensions/extensions_ja.seen` | C-lang | - | passes with --language ja |
| `tests/syntax/extensions/extensions_ru.seen` | C-lang | - | passes with --language ru |
| `tests/syntax/extensions/extensions_zh.seen` | C-lang | - | passes with --language zh |
| `tests/syntax/if_let/if_let_ar.seen` | C-lang | - | passes with --language ar |
| `tests/syntax/nonlatin/struct_null_ar.seen` | C-lang | - | passes with --language ar |
| `tests/syntax/nonlatin/struct_null_ja.seen` | C-lang | - | passes with --language ja |
| `tests/syntax/nonlatin/struct_null_zh.seen` | C-lang | - | passes with --language zh |
| `tests/syntax/safety/safety_syntax_ar.seen` | C-lang | - | passes with --language ar |
| `tests/syntax/safety/safety_syntax_es.seen` | C-lang | - | passes with --language es |
| `tests/syntax/safety/safety_syntax_ja.seen` | C-lang | - | passes with --language ja |
| `tests/syntax/safety/safety_syntax_ru.seen` | C-lang | - | passes with --language ru |
| `tests/syntax/safety/safety_syntax_zh.seen` | C-lang | - | passes with --language zh |
| `tests/codegen/test_cfg_feature.seen` | C-ctx | E009 | needs --feature loud (compile only; check has no --feature): compiles and prints "probe 1"; without the feature the E009 is the intended diagnostic (seen_language_regression_corpus.sh) |
| `tests/cuda_ptx_lowering/cooperative_bf16.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/cuda_ptx_lowering/cooperative_happy.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/fixtures/core-004d/CORE-004D_generic_receivers/cross_package_class_repairs.seen` | C-ctx | E005 | seen_core_004d_determinism_graph.sh copies it into consumer/provider packages; E005 only because the provider dir does not exist in place |
| `tests/fixtures/core-004d/CORE-004D_package_reject/provider/src/noise.seen` | C-ctx | E003 | package source module; checked through the package its script stages |
| `tests/fixtures/core-004f/corpus/locked-package/package/src/mod.seen` | C-ctx | E003 | package source module; checked through the package its script stages |
| `tests/fixtures/external_package/src/mod.seen` | C-ctx | E003 | package source module; checked through the package its script stages |
| `tests/fixtures/p0-arch-002/happy/compiler_seen/src/codegen/interfaces.seen` | C-ctx | E003 | fake compiler/stdlib tree for seen_native_inventory_gate.sh; not a program |
| `tests/fixtures/p0-arch-002/happy/compiler_seen/src/main_compiler.seen` | C-ctx | E003 | fake compiler/stdlib tree for seen_native_inventory_gate.sh; not a program |
| `tests/fixtures/p0-arch-002/happy/seen_std/src/io.seen` | C-ctx | E003 | fake compiler/stdlib tree for seen_native_inventory_gate.sh; not a program |
| `tests/fixtures/p0-arch-002/invalid/compiler_seen/src/codegen/interfaces.seen` | C-ctx | E003 | fake compiler/stdlib tree for seen_native_inventory_gate.sh; not a program |
| `tests/fixtures/p0-arch-002/invalid/compiler_seen/src/main_compiler.seen` | C-ctx | E003 | fake compiler/stdlib tree for seen_native_inventory_gate.sh; not a program |
| `tests/fixtures/p0-arch-002/invalid/seen_std/src/io.seen` | C-ctx | E003 | fake compiler/stdlib tree for seen_native_inventory_gate.sh; not a program |
| `tests/fixtures/reprc-generic-abi/prebuilt/consumer/src/main.seen` | C-ctx | - | consumer of a prebuilt package that its script builds first (abi_records artifact); not checkable in place |
| `tests/gpu_artifacts/vector_splat.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/hip_amdgpu_lowering/atomic_happy.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/hip_amdgpu_lowering/cooperative_happy.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/hip_amdgpu_lowering/layout_edges.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/hip_amdgpu_lowering/scalar_differential.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/hip_amdgpu_lowering/subgroup_happy.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/metal_msl_metallib_lowering/atomic_edges.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/metal_msl_metallib_lowering/atomic_ordered.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/metal_msl_metallib_lowering/atomic_relaxed.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/metal_msl_metallib_lowering/semantic_edges.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/metal_msl_metallib_lowering/synchronization_happy.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `tests/production_gpu_runtime/async_stress_soak_contract.seen` | C-ctx | E005 | compiled inside the generated vulkan-native-project with the stress support modules (run_async_stress_soak.sh); checks clean there |
| `tests/production_gpu_runtime/vulkan_foundation_kernel.seen` | C-ctx | E003 | GPU kernel source with no main; scripts run `seen gpu emit` on it |
| `compiler_seen/tests/future_type_identity.seen` | C-pass | - | passes check with the current builder (fixed since the scan) |
| `tests/codegen/test_string_interpolation_edges.seen` | C-pass | - | passes check with the current builder (fixed since the scan) |
| `tests/codegen/test_fel68_static_new_handle_regression.seen` | D-test | E_BINDING_UNKNOWN E_OWNERSHIP_TYPE_UNRESOLVED | FIXED (013bd7c2c): seen_fix_regressions.sh compiles it expecting success, but it called .new() on an undeclared class (E_BINDING_UNKNOWN in every mode). The class now lives in an imported module; check is clean and both IR assertions hold. |
| `tests/fixtures/core-004d/CORE-004D_typed_receivers/split_unresolved.seen` | D-test | E_OWNERSHIP_TYPE_UNRESOLVED E_UNKNOWN_METHOD | FIXED (fix/soundness): rewritten to call the real Array<String>.contains; checked with seen-int2, reports core.004d.unresolved-call with declaration/effect-path/help notes. |
| `tests/fixtures/core-004d/CORE-004D_typed_receivers/unresolved.seen` | D-test | E_UNKNOWN_METHOD | FIXED (fix/soundness): rewritten to call the real Array<String>.contains; checked with seen-int2, reports core.004d.unresolved-call with declaration/effect-path/help notes. |
| `tests/fixtures/safety-infer/invalid/explicit_option_store_reuse.seen` | D-test | E009 | FIXED (52efd36a0): own-driver fixture; full check stopped at `Int(code.value)` (E009) before the intended E_OWNERSHIP_USE_AFTER_MOVE. Now `as Int`; check reports exactly the EXPECT code. |
| `tests/codegen/test_comptime_target_predicates.seen` | D-compiler | E_BINDING_UNKNOWN | lexical_semantic reports E_BINDING_UNKNOWN for the comptime `target` intrinsic (check and compile); repro bugs/comptime_target_binding_unknown.seen; breaks native_target_smoke.sh (macOS/iOS) and test_riscv64_qemu.sh FIXED (fix/soundness), needs a rebuild. |
| `compiler_seen/tests/foreign_scalar_abi.seen` | D-blocked | - | compiler_seen test: fails on compiler modules still being migrated (E_BORROW_CONFLICT on ir_codegen_state globals); owned by the compiler migration tracks |
