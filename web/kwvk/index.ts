// SPDX-License-Identifier: MIT
// Browser WebGPU host for the Vulkan-over-WebGPU protocol.
import { VkRenderer, vkDeviceDescriptor } from "./vk-host.ts";
import { loadNagaShaderTranslator } from "./shader-translator.ts";

export async function createVkWebGpu(canvas: HTMLCanvasElement, shaders?: any, log = console.error) {
    const shaderTranslator = shaders ?? await loadNagaShaderTranslator();
    if (!("gpu" in navigator)) throw new Error("WebGPU is unavailable in this browser");
    const adapter = await (navigator as any).gpu.requestAdapter({ powerPreference: "high-performance" });
    if (!adapter) throw new Error("No WebGPU adapter is available");
    const device = await adapter.requestDevice(vkDeviceDescriptor(adapter));
    const context = canvas.getContext("2d");
    if (!context) throw new Error("Could not create a 2D canvas context");

    let renderer: VkRenderer;
    renderer = new VkRenderer({
        device,
        adapter,
        shaders: shaderTranslator,
        log,
        external: false,
        onPresent(info) {
            const bitmap = renderer.image(info.connection, info.image);
            if (!bitmap) return;
            if (canvas.width !== info.width) canvas.width = info.width;
            if (canvas.height !== info.height) canvas.height = info.height;
            context.drawImage(bitmap, 0, 0, info.width, info.height);
            bitmap.close();
        },
    });

    return {
        renderer,
        connect: (send: (bytes: Uint8Array) => void, close?: () => void) => renderer.connect(send, close),
        attachEmscriptenModule(module: any) {
            const connection = renderer.connect(
                (bytes) => {
                    const ptr = module._malloc(bytes.length);
                    module.HEAPU8.set(bytes, ptr);
                    module._webvk_on_reply(ptr, bytes.length);
                    module._free(ptr);
                },
                () => {
                    const message = new TextEncoder().encode("WebGPU Vulkan connection closed");
                    const ptr = module._malloc(message.length + 1);
                    module.HEAPU8.set(message, ptr);
                    module.HEAPU8[ptr + message.length] = 0;
                    module._webvk_on_lost(ptr);
                    module._free(ptr);
                },
            );
            (globalThis as any).__projectdodoVkConnection = connection;
            return connection;
        },
        lost: renderer.lost,
        dispose() {
            delete (globalThis as any).__projectdodoVkConnection;
            device.destroy?.();
        },
    };
}
