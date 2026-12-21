// SPDX-License-Identifier: MIT
// Browser WebGPU host for the Vulkan-over-WebGPU protocol.
import { VkRenderer, vkDeviceDescriptor } from "./vk-host.ts";

export async function createVkWebGpu(canvas: HTMLCanvasElement, shaders: any, log = console.error) {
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
        shaders,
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
        lost: renderer.lost,
        dispose() {
            device.destroy?.();
        },
    };
}
