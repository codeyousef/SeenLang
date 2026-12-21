/**
 * Seen WebAssembly Runtime Host (Node.js & Browser)
 *
 * Provides the `env` import object expected by Seen programs compiled with
 * `--target wasm32` (`seen_runtime_wasm.c` + `seen/platform-web` WebGPU bridge).
 *
 * CLI usage (Node.js):
 *   node seen_runtime/seen_wasm_runtime.js <program.wasm>
 */

"use strict";

function createSeenWasmImports(getMemory, options = {}) {
    const decoder = new TextDecoder("utf-8");
    const onWrite = options.onWrite || ((text, newline) => {
        if (typeof process !== "undefined" && process.stdout) {
            process.stdout.write(newline ? text + "\n" : text);
        } else {
            console.log(text);
        }
    });
    const onAbort = options.onAbort || ((msg) => {
        throw new Error(`Seen WASM abort: ${msg}`);
    });

    const readUtf8 = (ptr, len) => {
        const mem = getMemory();
        if (!mem || !ptr || len <= 0) return "";
        return decoder.decode(new Uint8Array(mem.buffer, ptr >>> 0, len >>> 0));
    };

    // Handle table for WebGPU host objects (browser or mock host)
    const handles = new Map();
    let nextHandle = 1;
    const allocHandle = (obj) => {
        const id = nextHandle++;
        handles.set(id, obj);
        return BigInt(id);
    };

    return {
        env: {
            seen_wasm_write(ptr, len, newline) {
                onWrite(readUtf8(ptr, len), newline !== 0);
            },
            seen_wasm_abort(ptr, len) {
                onAbort(readUtf8(ptr, len));
            },
            // WebGPU host bridge (usable with browser navigator.gpu or custom adapter)
            seen_wgpu_request_adapter(powerPref) {
                return allocHandle({ kind: "adapter", powerPref });
            },
            seen_wgpu_adapter_request_device(adapter) {
                return allocHandle({ kind: "device", adapter });
            },
            seen_wgpu_device_destroy(device) {
                handles.delete(Number(device));
            },
            seen_wgpu_device_create_buffer(device, size, usage) {
                return allocHandle({ kind: "buffer", device, size: Number(size), usage: Number(usage), data: new Uint8Array(Number(size)) });
            },
            seen_wgpu_buffer_write(buffer, dataPtr, size) {
                const entry = handles.get(Number(buffer));
                const mem = getMemory();
                if (entry && mem && entry.data) {
                    const n = Math.min(Number(size), entry.data.length);
                    entry.data.set(new Uint8Array(mem.buffer, Number(dataPtr) >>> 0, n));
                }
            },
            seen_wgpu_buffer_read(buffer, destPtr, size) {
                const entry = handles.get(Number(buffer));
                const mem = getMemory();
                if (entry && mem && entry.data) {
                    const n = Math.min(Number(size), entry.data.length);
                    new Uint8Array(mem.buffer, Number(destPtr) >>> 0, n).set(entry.data.subarray(0, n));
                }
            },
            seen_wgpu_buffer_destroy(buffer) {
                handles.delete(Number(buffer));
            },
            seen_wgpu_device_create_shader(device, codeLen, codePtr) {
                return allocHandle({ kind: "shader", device, code: readUtf8(codePtr, Number(codeLen)) });
            },
            seen_wgpu_device_create_pipeline_layout(device, bglCount) {
                return allocHandle({ kind: "pipeline_layout", device, bglCount: Number(bglCount) });
            },
            seen_wgpu_device_create_render_pipeline(device, shader, layout) {
                return allocHandle({ kind: "render_pipeline", device, shader, layout });
            },
            seen_wgpu_device_create_compute_pipeline(device, shader, layout) {
                return allocHandle({ kind: "compute_pipeline", device, shader, layout });
            },
            seen_wgpu_device_create_command_encoder(device) {
                return allocHandle({ kind: "encoder", device, commands: [] });
            },
            seen_wgpu_encoder_begin_compute_pass(encoder) {
                return allocHandle({ kind: "compute_pass", encoder });
            },
            seen_wgpu_pass_end(_pass) {},
            seen_wgpu_encoder_finish(encoder) {
                return allocHandle({ kind: "command_buffer", encoder });
            },
            seen_wgpu_queue_submit(_device, _cmdBuffer) {}
        }
    };
}

async function instantiateSeenWasm(bytes, options = {}) {
    let memory = null;
    const imports = createSeenWasmImports(() => memory, options);
    const { instance } = await WebAssembly.instantiate(bytes, imports);
    memory = instance.exports.memory || null;
    return instance;
}

if (typeof module !== "undefined" && module.exports) {
    module.exports = { createSeenWasmImports, instantiateSeenWasm };
}

if (typeof require !== "undefined" && require.main === module) {
    const fs = require("fs");
    const wasmPath = process.argv[2];
    if (!wasmPath) {
        console.error("Usage: node seen_wasm_runtime.js <program.wasm>");
        process.exit(1);
    }
    const bytes = fs.readFileSync(wasmPath);
    instantiateSeenWasm(bytes)
        .then((instance) => {
            if (typeof instance.exports.main === "function") {
                const rc = instance.exports.main(0, 0);
                process.exit(typeof rc === "bigint" ? Number(rc) : (rc || 0));
            } else {
                console.error("WASM module exports no main() function");
                process.exit(1);
            }
        })
        .catch((err) => {
            console.error(err);
            process.exit(1);
        });
}
