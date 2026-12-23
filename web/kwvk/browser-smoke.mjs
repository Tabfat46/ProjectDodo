import { chromium } from "playwright";
import { readFile } from "node:fs/promises";

const browser = await chromium.launch({
    headless: true,
    args: [
        "--no-sandbox",
        "--disable-dev-shm-usage",
        "--enable-unsafe-webgpu",
        "--enable-features=Vulkan",
        "--use-angle=swiftshader"
    ]
});

try {
    const page = await browser.newPage();
    const pageErrors = [];
    page.on("pageerror", error => pageErrors.push(error.message));
    await page.goto("http://127.0.0.1:8000/", { waitUntil: "domcontentloaded" });

    const environment = await page.evaluate(() => ({
        isolated: crossOriginIsolated,
        sharedArrayBuffer: typeof SharedArrayBuffer !== "undefined",
        webgpu: !!navigator.gpu
    }));
    if (!environment.isolated || !environment.sharedArrayBuffer) {
        throw new Error("Browser did not enable cross-origin isolation and SharedArrayBuffer: " + JSON.stringify(environment));
    }

    const sideModuleBase64 = (await readFile(process.env.PROJECTDODO_SIDE_MODULE_PATH || "/tmp/module-smoke.so")).toString("base64");
    const dynamicModuleResult = await page.evaluate(async sideModuleBase64 => {
        const { default: CreateModuleSmoke } = await import("./module-smoke.mjs");
        const module = await CreateModuleSmoke({ noInitialRun: true, print: () => {}, printErr: console.error });
        const sideModule = Uint8Array.from(atob(sideModuleBase64), character => character.charCodeAt(0));
        module.FS.writeFile("/module-smoke.so", sideModule);
        module.callMain(["/module-smoke.so"]);
        for (let attempt = 0; attempt < 100; attempt++) {
            const state = module._module_smoke_status();
            if (state !== 0) {
                const pointer = module._module_smoke_error();
                const bytes = [];
                if (pointer) {
                    for (let offset = pointer; module.HEAPU8[offset] !== 0; offset++) bytes.push(module.HEAPU8[offset]);
                }
                return { status: state, error: new TextDecoder().decode(new Uint8Array(bytes)) };
            }
            await new Promise(resolve => setTimeout(resolve, 50));
        }
        return { status: 0, error: "timed out waiting for emscripten_dlopen callback" };
    }, sideModuleBase64);
    if (dynamicModuleResult.status !== 1) {
        throw new Error("Emscripten side-module loading failed; status=" + dynamicModuleResult.status +
            "; dlerror=" + dynamicModuleResult.error);
    }

    const runtimeResult = await page.evaluate(async () => {
        const { default: CreateProjectDodo } = await import("./acnh-web.mjs");
        const runtime = await CreateProjectDodo({
            canvas: document.querySelector("#screen"),
            noInitialRun: true,
            print: () => {},
            printErr: message => console.error(message)
        });
        if (typeof runtime.mountProjectDodoIDBFS !== "function") {
            throw new Error("The Emscripten module did not expose the IDBFS mount helper.");
        }

        const FS = runtime.FS;
        const mount = populate => new Promise((resolve, reject) => {
            runtime.mountProjectDodoIDBFS("/browser-smoke-user", populate, error => error ? reject(error) : resolve());
        });
        FS.mkdirTree("/browser-smoke-user");
        await mount(true);
        FS.writeFile("/browser-smoke-user/persistence-check.txt", new TextEncoder().encode("ProjectDodo-IDBFS-ok"));
        await new Promise((resolve, reject) => FS.syncfs(false, error => error ? reject(error) : resolve()));

        FS.unmount("/browser-smoke-user");
        FS.mkdirTree("/browser-smoke-user");
        await mount(true);
        const restored = FS.readFile("/browser-smoke-user/persistence-check.txt", { encoding: "utf8" });
        if (restored !== "ProjectDodo-IDBFS-ok") {
            throw new Error("IndexedDB save did not survive an unmount/remount cycle.");
        }
        return { wasmBytes: runtime.HEAPU8?.byteLength ?? 0, restored };
    });

    if (!environment.webgpu) {
        throw new Error("Chromium did not expose navigator.gpu; the browser runtime requires WebGPU.");
    }
    const webgpuResult = await page.evaluate(async () => {
        const adapter = await navigator.gpu.requestAdapter();
        if (!adapter) throw new Error("WebGPU is exposed but Chromium returned no adapter.");
        const { createVkWebGpu } = await import("./kwvk.js");
        const host = await createVkWebGpu(document.querySelector("#screen"), undefined, () => {});
        host.dispose();
        return "renderer-ready";
    });
    if (webgpuResult !== "renderer-ready") {
        throw new Error("The WebGPU Vulkan host renderer did not initialize: " + webgpuResult);
    }

    if (pageErrors.length) throw new Error("Browser page errors: " + pageErrors.join("; "));
    console.log("Browser WebAssembly startup and dynamic side-module loading passed:", JSON.stringify({ environment, dynamicModuleStatus: dynamicModuleResult.status, runtimeResult, webgpuResult }));
} finally {
    await browser.close();
}
