# seen/inference

Inference foundations for Seen: bit-exact scalar storage (`Float16`,
`BFloat16`, `Float8E4M3`, `Float8E5M2`), checked tensor geometry arithmetic,
typed and packed spans (`seen_inference.span`), quantized block formats and the
IQ3_XXS codebook, and SIMD-accelerated quantized decode and memory operations
built on the standard library's `simd` dispatch.

The standard library's `simd` modules do not depend on this package; this
package depends on them. Its contracts, corpora and benchmarks live in
`tests/inference_simd` and run in the `io-simd` acceptance group.

The package requests the `unsafe` capability (packed byte views).
