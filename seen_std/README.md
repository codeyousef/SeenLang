# seen_std

The Seen standard library, written in Seen. Sources live in `src/`, grouped by
family (`core`, `collections`, `str`, `io`, `fs`, `async`, `sync`, `memory`,
`simd`, `inference`, and others). `Seen.modules.lock` records the module hashes.

Import a module by its path under `src/`, for example:

```seen
import collections.hash_map.{HashMap}
import str.string.{StringBuilder}
```

- [API reference](../docs/api-reference/index.md)
- [Full module index](../docs/api-reference/stdlib-modules.md)
