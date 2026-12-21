// SPDX-License-Identifier: MIT
// Loads the upstream Naga SPIR-V frontend/WGSL backend compiled to WebAssembly.
type NagaExports = {
    memory: WebAssembly.Memory;
    alloc_input(length: number): number;
    free_input(pointer: number, length: number): void;
    free_result(pointer: number, length: number): void;
    translate(spvPointer: number, spvLength: number, optsPointer: number, optsLength: number): bigint;
};

function bytesOf(value: ArrayBuffer | ArrayBufferView): Uint8Array {
    if (value instanceof ArrayBuffer) return new Uint8Array(value);
    return new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
}

export async function loadNagaShaderTranslator(url: string | URL = new URL("./shader.wasm", import.meta.url)) {
    const response = await fetch(url);
    if (!response.ok) throw new Error(`could not load Naga shader translator: HTTP ${response.status}`);
    const { instance } = await WebAssembly.instantiate(await response.arrayBuffer(), {});
    const wasm = instance.exports as unknown as NagaExports;
    if (!wasm.memory || !wasm.alloc_input || !wasm.translate) throw new Error("invalid Naga shader translator module");

    return {
        translate(code: ArrayBuffer | ArrayBufferView, options: unknown) {
            const spirv = bytesOf(code);
            const opts = new TextEncoder().encode(JSON.stringify(options ?? {}));
            const spvPointer = wasm.alloc_input(spirv.byteLength);
            const optsPointer = wasm.alloc_input(opts.byteLength);
            if (!spvPointer || !optsPointer) throw new Error("Naga shader translator could not allocate input buffers");
            try {
                let heap = new Uint8Array(wasm.memory.buffer);
                heap.set(spirv, spvPointer);
                heap.set(opts, optsPointer);
                const packed = wasm.translate(spvPointer, spirv.byteLength, optsPointer, opts.byteLength);
                const resultPointer = Number((packed >> 32n) & 0xffffffffn);
                const resultLength = Number(packed & 0xffffffffn);
                if (!resultPointer || !resultLength) throw new Error("Naga shader translator returned an empty result");
                const resultBytes = new Uint8Array(wasm.memory.buffer, resultPointer, resultLength).slice();
                wasm.free_result(resultPointer, resultLength);
                const result = JSON.parse(new TextDecoder().decode(resultBytes));
                if (result.error) throw new Error(result.error);
                return result;
            } finally {
                wasm.free_input(spvPointer, spirv.byteLength);
                wasm.free_input(optsPointer, opts.byteLength);
            }
        },
    };
}
