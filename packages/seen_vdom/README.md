# seen/vdom

Deterministic UI building blocks: a virtual DOM with keyed diffing and patching
(`seen_vdom.vdom`, `VDOMEngine`), component registries, a simple task executor, middleware stacks, path routing with UTF-8-correct
pattern matching, and state stores with time travel.

```seen
import seen_vdom.vdom.{VDOMEngine, createEmptyElement}

let engine = VDOMEngine.new()
engine.mount(createEmptyElement("div"))
let patches = engine.update(createEmptyElement("section"))
```

The package requests the `unsafe` capability.
