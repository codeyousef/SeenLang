# CLAUDE.md

Seen is a self-hosted systems language: the compiler in `compiler_seen/src`
compiles itself through LLVM. Keywords come from `languages/<lang>/*.toml`;
adding a language needs no compiler rebuild. See also `AGENTS.md`.

## Building safely

- Rebuild only with `./scripts/safe_rebuild.sh --tier quick|verify|full`,
  at the lowest tier the change justifies and under the memory caps in
  `docs/bootstrap.md`. A quick build writes `compiler_seen/target/seen-dev`;
  only verify/full produce release outputs.
- Never run another compilation while `safe_rebuild.sh` is running: the shared
  `.seen_cache/` makes stage 3 link the wrong objects.
- Never compile the whole compiler without a timeout and a memory limit.
- Use `--no-cache` for an isolated compile. Use `--clean-cache` only for a
  deliberate cold rebuild; do not delete shared caches by hand.

## Compiling and testing one program

The CLI is `seen compile <source> [output]` (`build` is unsupported). Run
checkout compilers through the artifact wrapper so scratch files stay in
ignored paths; the first argument is any scope name:

```bash
scripts/run_with_project_artifacts.sh focused -- \
  compiler_seen/target/seen compile tests/codegen/test_foo.seen \
  .seen/agent-tools/test_foo --fast
```

- `--emit-module-ir-dir DIR --stop-after-ir`, then
  `./scripts/seen_ir_verify.sh DIR/*.ll`, validates IR without linking.
- `SEEN_TRACE_PARSER=1` / `SEEN_TRACE_CODEGEN=1` trace the frontend and codegen.
- A test whose first 3 lines contain `// COMPILE-ONLY` is compiled, not run.
- Full multilingual suite: `bash tests/e2e_multilang/run_all_e2e.sh`.

## Bootstrap

- `bootstrap/stage1_frozen` is the SHA-256-verified seed. A new module takes
  two bootstrap phases: add a stub, rebuild, update the frozen seed, then add
  the real implementation.
- Do not remove the `reset()` of `generatedFunctions`/`generatedClasses`; it
  causes "undefined reference" link errors.

## Codegen judgment

- `!invariant.load` is only for immutable module constants, never array data
  pointers: data changes on push and resize.
- Do not stack-allocate `SeenArray` headers; escaping pointers crash.
- `isNaN`/`isInfinite` comparisons must not carry `fast` (it implies `nnan`).
- A cross-module `getelementptr %ClassName` fails when the type lives in
  another module; zero-initialize with `memset` instead.
- In `parsePrimary()`, literal checks come before keyword checks; compound
  bitwise assignments (`&=`, `|=`) need lookahead so `parseBitwise()` does not
  consume the operator.

Token ordinals, parser token access and runtime-provided `fun __name() {}`
declarations are checked by `scripts/lint/agent_rules.py` (run in CI).
