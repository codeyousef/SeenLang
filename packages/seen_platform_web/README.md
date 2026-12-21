# seen/platform-web

WebAssembly (`wasm32-unknown-unknown`) and WebGPU host bindings for Seen.

## Usage

Compile a Seen program targeting `wasm32`:

```bash
seen build src/main.seen out.wasm --target wasm32
node seen_runtime/seen_wasm_runtime.js out.wasm
```
