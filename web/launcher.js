import CreateProjectDodo from "./acnh-web.mjs";
import { createVkWebGpu } from "./kwvk.js";

const canvas = document.querySelector("#screen");
const folderInput = document.querySelector("#game-folder");
const launchButton = document.querySelector("#launch");
const statusNode = document.querySelector("#status");
const logNode = document.querySelector("#log");
const DATA_ROOT = "/projectdodo-data";

let launching = false;
let saveSyncStarted = false;

function status(message) {
    statusNode.textContent = message;
}

function log(message) {
    const line = String(message ?? "");
    logNode.textContent += line + "\n";
    if (logNode.textContent.length > 24000) logNode.textContent = logNode.textContent.slice(-18000);
    logNode.scrollTop = logNode.scrollHeight;
    console.log("[ProjectDodo]", line);
}

function checkBrowser() {
    if (!window.isSecureContext) throw new Error("This page must be served from HTTPS or localhost; file:// is not supported.");
    if (!window.crossOriginIsolated || typeof SharedArrayBuffer === "undefined")
        throw new Error("Threading is unavailable. Serve the site with Cross-Origin-Opener-Policy: same-origin and Cross-Origin-Embedder-Policy: require-corp headers.");
    if (!navigator.gpu) throw new Error("WebGPU is unavailable in this browser or device. Use a WebGPU-capable Chromium browser.");
}

function relativeFilePath(file, rootName) {
    const raw = file.webkitRelativePath;
    if (!raw) throw new Error("The browser did not provide directory-relative file paths.");
    const parts = raw.split("/");
    if (parts[0] !== rootName) throw new Error("The selected files do not belong to one folder.");
    return parts.slice(1).join("/");
}

function includePreparedFile(path) {
    const parts = path.split("/");
    if (!path || path.startsWith("/") || parts.includes("..")) return false;
    if (parts[0] === "gen") return false; // generated C++ sources are not runtime assets
    if (parts[0] === "game" && parts[1] !== "web-wasm32") return false; // skip native desktop libraries
    return true;
}

function syncFilesystem(FS, populate) {
    return new Promise((resolve, reject) => {
        FS.syncfs(populate, error => error ? reject(error) : resolve());
    });
}

async function importPreparedFolder(runtime, selectedFiles) {
    const FS = runtime.FS;
    const firstPath = selectedFiles[0].webkitRelativePath;
    if (!firstPath || !firstPath.includes("/"))
        throw new Error("Use the folder picker to select the private/acnh directory, not individual files.");
    const rootName = firstPath.split("/")[0];
    const entries = selectedFiles
        .map(file => ({ file, path: relativeFilePath(file, rootName) }))
        .filter(entry => includePreparedFile(entry.path));

    const paths = new Set(entries.map(entry => entry.path));
    for (const required of ["analysis/main.bin", "analysis/sdk.bin", "game/web-wasm32/libacnh_game.so"]) {
        if (!paths.has(required)) throw new Error("Missing " + required + ". Select the prepared private/acnh folder and build its Emscripten game module.");
    }
    const hasRomfs = paths.has("romfs.pak") ||
        [...paths].some(path => path.startsWith("romfs/") || path.startsWith("extract/romfs/"));
    if (!hasRomfs)
        throw new Error("The selected folder has no romfs.pak, romfs/, or extract/romfs/ files.");

    FS.mkdirTree(DATA_ROOT);
    const userRoot = DATA_ROOT + "/user";
    FS.mkdirTree(userRoot);
    let persistentSaves = false;
    if (typeof runtime.mountProjectDodoIDBFS === "function") {
        try {
            await new Promise((resolve, reject) => {
                runtime.mountProjectDodoIDBFS(userRoot, true, error => error ? reject(error) : resolve());
            });
            persistentSaves = true;
            log("Save storage: IndexedDB is mounted.");
        } catch (error) {
            log("Save storage could not be restored from IndexedDB: " + error);
        }
    } else {
        log("Save storage: IndexedDB filesystem is unavailable; saves will be temporary.");
    }

    const totalBytes = entries.reduce((sum, entry) => sum + entry.file.size, 0);
    let copiedBytes = 0;
    let copiedFiles = 0;
    for (const { file, path } of entries) {
        const destination = DATA_ROOT + "/" + path;
        const slash = destination.lastIndexOf("/");
        FS.mkdirTree(destination.slice(0, slash));
        if (persistentSaves && path.startsWith("user/") && FS.analyzePath(destination).exists) {
            copiedFiles++;
            copiedBytes += file.size;
            continue; // keep the browser's existing save instead of replacing it with the imported copy
        }
        const bytes = new Uint8Array(await file.arrayBuffer());
        FS.writeFile(destination, bytes);
        copiedFiles++;
        copiedBytes += file.size;
        if (copiedFiles % 40 === 0 || copiedBytes === totalBytes) {
            const percent = totalBytes ? Math.floor(copiedBytes * 100 / totalBytes) : 100;
            status("Importing game files: " + percent + "% (" + copiedFiles + "/" + entries.length + ")");
            await new Promise(resolve => requestAnimationFrame(resolve));
        }
    }

    if (persistentSaves) {
        await syncFilesystem(FS, false);
        if (!saveSyncStarted) {
            saveSyncStarted = true;
            let syncing = false;
            window.setInterval(() => {
                if (syncing) return;
                syncing = true;
                FS.syncfs(false, error => {
                    syncing = false;
                    if (error) log("Save sync failed: " + error);
                });
            }, 15000);
            window.addEventListener("beforeunload", () => {
                FS.syncfs(false, error => { if (error) console.error(error); });
            });
        }
    }
    log("Imported " + copiedFiles + " files (" + (totalBytes / (1024 * 1024)).toFixed(1) + " MiB).");
}

folderInput.addEventListener("change", () => {
    launchButton.disabled = launching || !folderInput.files?.length;
    if (folderInput.files?.length) status(folderInput.files.length + " files selected.");
});

launchButton.addEventListener("click", async () => {
    if (launching) return;
    launching = true;
    launchButton.disabled = true;
    folderInput.disabled = true;
    let webgpuHost;
    try {
        checkBrowser();
        if (!folderInput.files?.length) throw new Error("Select the prepared game folder first.");
        status("Starting WebGPU renderer…");
        webgpuHost = await createVkWebGpu(canvas, undefined, log);

        status("Starting WebAssembly runtime…");
        const runtime = await CreateProjectDodo({
            canvas,
            noInitialRun: true,
            print: log,
            printErr: message => log("ERROR: " + message),
            locateFile: (path, prefix) => new URL(path, prefix || import.meta.url).href
        });

        status("Importing prepared game files…");
        await importPreparedFolder(runtime, Array.from(folderInput.files));

        webgpuHost.attachEmscriptenModule(runtime);
        status("Launching game. The first startup can take a while…");
        log("Calling the ProjectDodo game entry point.");
        runtime.callMain([DATA_ROOT]);
    } catch (error) {
        status("Launch failed: " + (error?.message || error));
        log(error?.stack || error);
        webgpuHost?.dispose?.();
        launching = false;
        folderInput.disabled = false;
        launchButton.disabled = !folderInput.files?.length;
    }
});

try {
    checkBrowser();
    status("Browser supports WebGPU and shared-memory WebAssembly. Select your prepared game folder.");
} catch (error) {
    status(error.message);
    launchButton.disabled = true;
}
