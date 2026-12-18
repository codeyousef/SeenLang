# seen/cuda

The CUDA backend for `seen/compute`: streams, events, allocations and pinned
host memory (`seen_cuda.mod`), typed CUDA status (`seen_cuda.error`), pinned
staging, device-to-device transfer and peer access. It calls the bundled
`seen_cuda` runtime and `libcudart`; a program opts in explicitly, and the
compiler never discovers a CUDA SDK on its own:

```toml
[native.dependencies]
seen_cuda = { bundled = true }
```

The package requests the `ffi` and `unsafe` capabilities.
