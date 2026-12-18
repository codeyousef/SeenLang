# seen/vulkan-compute

The Vulkan backend for `seen/compute`: instance and device discovery, memory,
mappings, transfers, staging, timelines, streams, compute pipelines and their
on-disk cache, command graphs and timestamps. It calls the Vulkan loader
directly (`vk*`), so a program that runs it adds the loader to its manifest:

```toml
[native.dependencies]
vulkan = {}
```

CPU-only consumers that use only the ABI and metadata types link no loader.
The package requests the `ffi`, `unsafe` and `file` capabilities.
