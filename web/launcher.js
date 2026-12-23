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

const ACNH_TITLE_ID = "01006F8002326000";
const SAVE_PATH = DATA_ROOT + "/user/device_save";
const saveImportInput = document.querySelector("#save-import");
const saveExportButton = document.querySelector("#save-export");
let activeRuntime = null;

function crc32(bytes) {
    let crc = 0xFFFFFFFF;
    for (const byte of bytes) {
        crc ^= byte;
        for (let bit = 0; bit < 8; bit++) crc = (crc >>> 1) ^ (crc & 1 ? 0xEDB88320 : 0);
    }
    return (crc ^ 0xFFFFFFFF) >>> 0;
}

function zipDosDateTime(date = new Date()) {
    return {
        time: (date.getHours() << 11) | (date.getMinutes() << 5) | Math.floor(date.getSeconds() / 2),
        date: ((Math.max(1980, date.getFullYear()) - 1980) << 9) | ((date.getMonth() + 1) << 5) | date.getDate()
    };
}

function makeStoredZip(files) {
    const encoder = new TextEncoder();
    const local = [], central = [];
    let offset = 0;
    const stamp = zipDosDateTime();
    for (const file of files) {
        const name = encoder.encode(ACNH_TITLE_ID + "/" + file.path);
        const data = file.bytes;
        if (name.length > 65535 || data.length > 0xFFFFFFFF || offset > 0xFFFFFFFF)
            throw new Error("The save is too large for a standard ZIP archive.");
        const crc = crc32(data);
        const head = new Uint8Array(30 + name.length);
        const h = new DataView(head.buffer);
        h.setUint32(0, 0x04034B50, true); h.setUint16(4, 20, true);
        h.setUint16(6, 0x0800, true); h.setUint16(8, 0, true);
        h.setUint16(10, stamp.time, true); h.setUint16(12, stamp.date, true);
        h.setUint32(14, crc, true); h.setUint32(18, data.length, true); h.setUint32(22, data.length, true);
        h.setUint16(26, name.length, true); h.setUint16(28, 0, true); head.set(name, 30);
        local.push(head, data);
        const entry = new Uint8Array(46 + name.length);
        const d = new DataView(entry.buffer);
        d.setUint32(0, 0x02014B50, true); d.setUint16(4, 20, true); d.setUint16(6, 20, true);
        d.setUint16(8, 0x0800, true); d.setUint16(10, 0, true);
        d.setUint16(12, stamp.time, true); d.setUint16(14, stamp.date, true);
        d.setUint32(16, crc, true); d.setUint32(20, data.length, true); d.setUint32(24, data.length, true);
        d.setUint16(28, name.length, true); d.setUint16(30, 0, true); d.setUint16(32, 0, true);
        d.setUint16(34, 0, true); d.setUint16(36, 0, true); d.setUint32(38, 0, true);
        d.setUint32(42, offset, true); entry.set(name, 46); central.push(entry);
        offset += head.length + data.length;
    }
    const centralSize = central.reduce((n, part) => n + part.length, 0);
    if (files.length > 65535 || offset + centralSize > 0xFFFFFFFF)
        throw new Error("The save is too large for a standard ZIP archive.");
    const end = new Uint8Array(22);
    const e = new DataView(end.buffer);
    e.setUint32(0, 0x06054B50, true); e.setUint16(8, files.length, true);
    e.setUint16(10, files.length, true); e.setUint32(12, centralSize, true);
    e.setUint32(16, offset, true); e.setUint16(20, 0, true);
    return new Blob([...local, ...central, end], { type: "application/zip" });
}

async function readZip(file) {
    const bytes = new Uint8Array(await file.arrayBuffer());
    if (bytes.length < 22) throw new Error("That file is too small to be a valid ZIP archive.");
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const min = Math.max(0, bytes.length - 65557);
    let end = -1;
    for (let p = bytes.length - 22; p >= min; p--) {
        if (view.getUint32(p, true) === 0x06054B50) { end = p; break; }
    }
    if (end < 0) throw new Error("That file is not a valid ZIP archive.");
    const count = view.getUint16(end + 10, true);
    const centralSize = view.getUint32(end + 12, true);
    const centralOffset = view.getUint32(end + 16, true);
    if (centralOffset + centralSize > bytes.length) throw new Error("The ZIP directory is damaged.");
    const decoder = new TextDecoder("utf-8", { fatal: true });
    const files = [];
    let p = centralOffset, total = 0;
    for (let i = 0; i < count; i++) {
        if (p + 46 > bytes.length || view.getUint32(p, true) !== 0x02014B50)
            throw new Error("The ZIP directory is damaged.");
        const flags = view.getUint16(p + 8, true), method = view.getUint16(p + 10, true);
        const crc = view.getUint32(p + 16, true), compressedSize = view.getUint32(p + 20, true);
        const plainSize = view.getUint32(p + 24, true), nameLen = view.getUint16(p + 28, true);
        const extraLen = view.getUint16(p + 30, true), commentLen = view.getUint16(p + 32, true);
        const localOffset = view.getUint32(p + 42, true);
        if (flags & 1) throw new Error("Encrypted ZIP files are not supported.");
        const name = decoder.decode(bytes.subarray(p + 46, p + 46 + nameLen));
        p += 46 + nameLen + extraLen + commentLen;
        if (name.endsWith("/")) continue;
        let path = name;
        if (path.startsWith(ACNH_TITLE_ID + "/")) path = path.slice(ACNH_TITLE_ID.length + 1);
        if (!path || path.startsWith("/") || path.includes("\\") || path.includes(":") ||
            path.split("/").some(part => !part || part === "." || part === ".."))
            throw new Error("The ZIP contains an unsafe file path.");
        if (plainSize > 256 * 1024 * 1024 || (total += plainSize) > 512 * 1024 * 1024)
            throw new Error("The save archive is unexpectedly large.");
        if (localOffset + 30 > bytes.length || view.getUint32(localOffset, true) !== 0x04034B50)
            throw new Error("The ZIP contains a damaged file entry.");
        const localNameLen = view.getUint16(localOffset + 26, true);
        const localExtraLen = view.getUint16(localOffset + 28, true);
        const dataStart = localOffset + 30 + localNameLen + localExtraLen;
        const compressed = bytes.subarray(dataStart, dataStart + compressedSize);
        if (dataStart + compressedSize > bytes.length) throw new Error("The ZIP contains a truncated file.");
        let plain;
        if (method === 0) plain = compressed.slice();
        else if (method === 8 && typeof DecompressionStream !== "undefined") {
            const stream = new Blob([compressed]).stream().pipeThrough(new DecompressionStream("deflate-raw"));
            plain = new Uint8Array(await new Response(stream).arrayBuffer());
        } else throw new Error("This ZIP uses an unsupported compression method.");
        if (plain.length !== plainSize || crc32(plain) !== crc)
            throw new Error("A save file failed its ZIP integrity check.");
        files.push({ path, bytes: plain });
    }
    if (!files.some(file => file.path === "main.dat")) {
        const roots = new Set(files.map(file => file.path.split("/")[0]));
        if (roots.size === 1 && files.every(file => file.path.includes("/"))) {
            const wrapper = [...roots][0] + "/";
            for (const file of files) file.path = file.path.slice(wrapper.length);
        }
    }
    const paths = new Set(files.map(file => file.path));
    for (const required of ["main.dat", "mainHeader.dat", "Villager0/personal.dat"])
        if (!paths.has(required)) throw new Error("This ZIP does not contain a complete Animal Crossing save (missing " + required + ").");
    if (paths.size !== files.length) throw new Error("The ZIP contains duplicate file paths.");
    return files;
}

function walkSaveFiles(FS, root, relative = "") {
    const result = [];
    for (const name of FS.readdir(root + (relative ? "/" + relative : ""))) {
        if (name === "." || name === "..") continue;
        const rel = relative ? relative + "/" + name : name;
        const full = root + "/" + rel;
        const stat = FS.lstat(full);
        if (FS.isLink(stat.mode)) throw new Error("The save contains a symbolic link; export stopped for safety.");
        if (FS.isDir(stat.mode)) result.push(...walkSaveFiles(FS, root, rel));
        else if (FS.isFile(stat.mode)) result.push({ path: rel, bytes: FS.readFile(full) });
    }
    return result;
}

async function exportSave(runtime) {
    const FS = runtime.FS;
    await syncFilesystem(FS, false);
    if (!FS.analyzePath(SAVE_PATH).exists) throw new Error("No Animal Crossing save exists in this browser yet.");
    const files = walkSaveFiles(FS, SAVE_PATH);
    for (const required of ["main.dat", "mainHeader.dat", "Villager0/personal.dat"])
        if (!files.some(file => file.path === required)) throw new Error("The current save is incomplete; export was stopped.");
    const blob = makeStoredZip(files);
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = "ProjectDodo-ACNH-Eden-" + new Date().toISOString().slice(0, 10) + ".zip";
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 30000);
    log("Exported " + files.length + " save files in an Eden-compatible ZIP.");
}

async function importSave(runtime, file) {
    const files = await readZip(file);
    const FS = runtime.FS;
    const userRoot = DATA_ROOT + "/user";
    const staging = userRoot + "/device_save.import";
    const backupRoot = userRoot + "/replaced";
    FS.mkdirTree(backupRoot);
    if (FS.analyzePath(staging).exists) throw new Error("A previous save import is unfinished; reload the page before trying again.");
    FS.mkdirTree(staging);
    for (const item of files) {
        const destination = staging + "/" + item.path;
        FS.mkdirTree(destination.slice(0, destination.lastIndexOf("/")));
        FS.writeFile(destination, item.bytes);
    }
    const backup = backupRoot + "/eden-import-" + Date.now();
    let movedOld = false;
    if (FS.analyzePath(SAVE_PATH).exists) {
        FS.rename(SAVE_PATH, backup);
        movedOld = true;
    }
    try {
        FS.rename(staging, SAVE_PATH);
    } catch (error) {
        if (movedOld) FS.rename(backup, SAVE_PATH);
        throw error;
    }
    await syncFilesystem(FS, false);
    log("Imported " + files.length + " save files. The previous browser save was kept at " + backup + ".");
}

saveExportButton.addEventListener("click", async () => {
    if (!activeRuntime) return;
    if (!window.confirm("Make sure Animal Crossing has finished saving before exporting. Continue?")) return;
    saveExportButton.disabled = true;
    try {
        status("Preparing save export…");
        await exportSave(activeRuntime);
        status("Save exported. Import the ZIP in Eden's save-data tools or copy its contents into Eden's Save Data Location.");
    } catch (error) {
        status("Save export failed: " + (error?.message || error));
        log(error?.stack || error);
    } finally {
        saveExportButton.disabled = !activeRuntime;
    }
});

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

        if (saveImportInput.files?.length) {
            status("Checking and importing the selected save ZIP…");
            await importSave(runtime, saveImportInput.files[0]);
        }

        webgpuHost.attachEmscriptenModule(runtime);
        activeRuntime = runtime;
        saveExportButton.disabled = false;
        status("Launching game. The first startup can take a while…");
        log("Calling the ProjectDodo game entry point.");
        runtime.callMain([DATA_ROOT]);
    } catch (error) {
        status("Launch failed: " + (error?.message || error));
        log(error?.stack || error);
        webgpuHost?.dispose?.();
        activeRuntime = null;
        saveExportButton.disabled = true;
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
