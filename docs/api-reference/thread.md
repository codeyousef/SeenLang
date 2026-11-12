# Threads

Modules: `thread/affinity`, `thread/mod`

Thread modules expose affinity helpers and thread wrappers. Worker pools live in
`async/pools`; see [Async](async.md).

| Module | Purpose |
|--------|---------|
| `thread/affinity` | `CpuAffinity` with `setThreadAffinity(core_id)` and `getNumCores()` |
| `thread/mod` | `Thread`, `sleep(durationMs)`, and `yieldNow()` |
