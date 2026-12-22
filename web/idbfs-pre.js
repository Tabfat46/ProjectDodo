// Expose the Emscripten IDBFS filesystem type to the browser launcher.
// This file is compiled into the modularized main module, where IDBFS is in scope.
Module.mountProjectDodoIDBFS = function(path, populate, callback) {
    try {
        FS.mount(IDBFS, {}, path);
        FS.syncfs(populate, callback);
    } catch (error) {
        callback(error);
    }
};
