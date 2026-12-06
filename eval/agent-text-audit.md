# Agent text audit (steps 1-2)

Scope: root instruction files read every session (`CLAUDE.md`, `AGENTS.md`).
Internal docs (80 files, ~990 KB) and the user-level `seen*` skills (~336 KB,
present in every condition) are inventoried but not classified yet.

## CLAUDE.md (gitignored, main checkout only; 7.9 KB → 2.7 KB proposal in `eval/CLAUDE.proposed.md`)

| Claim | Label | Evidence / action |
|---|---|---|
| 62K+ lines, 50+ modules | stale | 206K lines, 560 modules. Deleted. |
| Keywords in 6 languages | stale | 7 (`fil` added). Deleted. |
| E2E suite has 66 tests | stale | 77 `.seen` files. Deleted. |
| `llvm_ir_gen.seen` ~14K lines, largest file | stale | 244 lines; `main_compiler.seen` is 21K. Deleted. |
| `tests/ffi/` directory | stale | Does not exist. Deleted. |
| Pipeline diagram, key files list, runtime/stdlib locations, cache dirs | restates | Visible from the tree and `--help`. Deleted. |
| Refactored compilers cannot cold-compile | stale | Quick builds use a candidate stage builder. Deleted. |
| `extern fun __foo()` with empty body is skipped | stale + enforceable | Codegen skips *non*-extern `fun __foo() {}` (`ir_function_gen.seen:303`). Now a lint. |
| New `SeenTokenType` variants must be in the ordinal map | enforceable | Map moved to `ir_seen_token_types.seen`. Now a lint. |
| Do not call `.getTokenType()` in the parser | enforceable | Now a lint. |
| SSA order, `declare` dedup, `trunc i64 to i1` | enforceable | Already caught by `seen_ir_verify.sh` / LLVM verifier. Deleted. |
| `"{identifier"` interpolation "bug" | restates | It is the interpolation syntax, not a bug. Deleted. |
| Build tiers, memory caps, no concurrent compiles, cache rules | judgment | Kept (safety). |
| Artifact-wrapper commands, IR validation, trace env vars, COMPILE-ONLY | judgment | Kept, condensed to one example. |
| Two-phase new modules, `reset()` rule | judgment | Kept. |
| invariant.load, SeenArray headers, isNaN `fast`, cross-module GEP, parser lookahead | judgment | Kept; candidates for tests later. |

## AGENTS.md

| Claim | Label | Note |
|---|---|---|
| No blocked tool names in publish-facing text | judgment | Kept. |
| No co-author trailers unless asked | judgment | Kept. **Violated** by recent agent commits on `candidate/8`: the harness asks for a trailer, this file says not to. |
| Builds need a memory limit; prefer capped serial paths | enforceable (partly) | `safe_rebuild.sh` already refuses to run without verified containment. Prose kept as a reminder for other build entry points. |
| Three-platform release rule | judgment | Kept. |
| Keep generated output in ignored paths | judgment | Kept. |

## Checks added

`scripts/lint/agent_rules.py`, run from `scripts/ci_required.sh`. Each rule
was shown to fail on a planted violation, then reverted:

- a new enum variant without its ordinal (also catches shifted ordinals);
- `.getTokenType()` in parser code (doc comments ignored);
- a runtime-provided `fun __name() {}` with no `declare` (extern functions are
  correctly not flagged).

## Not done

- Step 3 (blinded ablation, 3 conditions × 3 replicates) needs nine agents that
  compile Seen; it waits until no safe-rebuild or acceptance run is active.
- `CLAUDE.md` is gitignored, so worktree sessions never see it. The proposal
  replaces the live copy only when the user says so.
