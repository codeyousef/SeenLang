## Notes and interpretation

The current harness requires a fresh explicitly selected Seen compiler, CPU 2,
at least five samples, matching checksums, and strict floating point for Seen,
Rust, C++ and Zig. Zig uses ReleaseSafe. Minimum and median times, compiler
versions/hash, source commit and machine load accompany each result.

No performance conclusion about the integrated memory-safety implementation is
established until that fixed candidate has completed these measurements.
The historical report and `language_comparison_notes_before_memory_safety.md`
record earlier compiler behavior and must not be quoted as current results.
In particular, the old unflagged Seen column was the same compiler without
explicit bounds checks, not an independently built historical baseline.

The supplementary C++ fast-math column permits different floating-point
transformations and is excluded from the four-language parity claim. C++ uses
GCC; Seen, Rust and Zig use LLVM. Allocation strategies and standard collection
implementations differ and should be reported alongside timing and memory.
