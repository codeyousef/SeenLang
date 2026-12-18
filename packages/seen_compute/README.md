# seen/compute

The vendor-neutral GPU runtime core for Seen: devices and contexts
(`seen_compute.device`), discovery and limits, typed errors, operations,
allocators, buffers and buffer regions, staging rings, resource accounting and
fallback policy. It declares no externs and imports no vendor API.

Backends depend on this package, never the reverse. A backend implements
`seen_compute.provider.GpuDeviceProvider` (and returns a
`GpuResourceProviderHandle` for its resources); `GpuDevice.open` accepts any
provider, so a new backend (ROCm, Metal, WebGPU) is added without editing this
package. First-party backends: `seen/vulkan-compute` and `seen/cuda`.

The package requests the `unsafe` capability (typed native handles).
