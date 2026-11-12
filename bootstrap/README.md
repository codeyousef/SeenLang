# Bootstrap Compiler

This directory contains the frozen bootstrap compiler for the Seen language.

## Files

- `stage1_frozen` - Verified working self-hosted Seen compiler (Linux x86_64)
- `stage1_frozen.sha256` - SHA256 hash for verification
- `stage1_frozen.seen-pkg-source.tar.gz` - Source snapshot for the exact
  version-coupled package client used by frozen bootstrap compilers
- `stage1_frozen.seen-pkg-source.sha256` - SHA256 hash for that source snapshot
- `stage1_frozen_v3` / `stage1_frozen_v3.sha256` - Linux x86-64-v3 build of the
  frozen compiler and its hash
- `stage1_frozen.compatibility-manifest.json` / `.sha256` - Immutable
  compatibility manifest paired with the frozen compiler
- `stage1_frozen_macos_arm64` - Verified working self-hosted Seen compiler (macOS ARM64/Apple Silicon)
- `stage1_frozen_macos_arm64.sha256` - SHA256 hash for macOS ARM64 verification
- `macos_opt_wrapper.py` - LLVM IR fixup wrapper for macOS bootstrap (fixes ABI mismatches)
- `source_commit.txt` - Git commit from which this binary was built

## Usage

### Compiling Programs

```bash
./bootstrap/stage1_frozen compile source.seen output
```

### Rebuilding the Compiler

Rebuild the compiler only through `scripts/safe_rebuild.sh`, with an explicit
tier and the memory caps described in [docs/bootstrap.md](../docs/bootstrap.md):

```bash
./scripts/safe_rebuild.sh --tier quick    # compiler_seen/target/seen-dev
./scripts/safe_rebuild.sh --tier verify   # compiler_seen/target/seen
./scripts/safe_rebuild.sh --tier full     # cold Stage 1/2/3 verification (default)
```

Do not compile `compiler_seen/src/main_compiler.seen` by hand without those
caps. A full compiler build can exhaust host memory.

### Verifying the Frozen Compiler

```bash
sha256sum -c bootstrap/stage1_frozen.sha256
```

## Bootstrap Verification

This compiler achieves bootstrap at stage2 == stage3:
- Built from the current HEAD sources
- Produces identical binaries when recompiling itself
- Verified using `./scripts/safe_rebuild.sh --tier full`

## Current Features

This version includes:
- Full two-pass memory-optimized compilation
- Determinism checking with `--profile deterministic`
- `setPanicOnOverflow` method for overflow checking
- LLVM IR generation with forward declarations for all known methods

## Updating the Frozen Compiler

Only update when:
1. You have a verified working compiler that passes bootstrap
2. The new compiler is tested thoroughly
3. You have verified the new compiler can rebuild from scratch

To update:

```bash
# 1. Build and verify new compiler achieves fixed-point
./scripts/safe_rebuild.sh --tier full

# 2. If successful, update frozen compiler
cp compiler_seen/target/seen bootstrap/stage1_frozen
sha256sum bootstrap/stage1_frozen > bootstrap/stage1_frozen.sha256
git rev-parse --short HEAD > bootstrap/source_commit.txt

# 3. Commit
git add bootstrap/
git commit -m "Update frozen bootstrap compiler"
```

Archive `tools/seen-pkg` from the same source commit with deterministic gzip
metadata and refresh `stage1_frozen.seen-pkg-source.sha256` at the same time.
The rebuild deliberately rejects a frozen compiler paired with a package client
from a different Seen version.

## Adding New Methods (Bootstrap-Safe Pattern)

When adding new methods to core classes like `LLVMIRGenerator`:

1. **Step 1**: Add the method definition and a forward declaration in `llvm_ir_gen.seen`
   - Add the method to the class
   - Add `declare void @ClassName_methodName(...)` to the hardcoded declarations list
   - Do NOT call the method yet

2. **Step 2**: Run a verified rebuild and update the frozen compiler
   ```bash
   ./scripts/safe_rebuild.sh --tier full
   cp compiler_seen/target/seen bootstrap/stage1_frozen
   sha256sum bootstrap/stage1_frozen > bootstrap/stage1_frozen.sha256
   ```

3. **Step 3**: Now you can add calls to the method
   - The frozen compiler now knows about the method
   - Add calls in other files

4. **Step 4**: Run `./scripts/safe_rebuild.sh --tier full` again to verify

## Architecture Notes

The frozen compiler supports multiple platforms:
- **Linux x86_64**: `stage1_frozen` (primary, also `stage1_frozen_v3` for x86-64-v3)
- **macOS ARM64**: `stage1_frozen_macos_arm64` (Apple Silicon)

On macOS, the bootstrap uses an LLVM IR fixup wrapper (`macos_opt_wrapper.py`) that transparently fixes codegen ABI mismatches before LLVM `opt` processes the `.ll` files. This includes:
- Deduplicating declare statements
- Fixing cross-module function parameter count/type mismatches
- Promoting `internal global` to `global` for cross-module referenced symbols
- Fixing `%SeenString` type mismatches in call sites
- Resolving missing cross-module function declarations

## Emergency Recovery

If bootstrap is broken, inspect the first failing module or log before
retrying. `scripts/safe_rebuild.sh --tier full` already starts from the frozen
compiler. Follow the recovery and containment rules in
[docs/bootstrap.md](../docs/bootstrap.md) instead of running
`bootstrap/stage1_frozen` on the compiler sources by hand.
