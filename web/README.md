# ProjectDodo browser build

This is a browser runtime, not a self-contained HTML-only game. It needs a Chromium browser with WebGPU, a secure context, and cross-origin isolation for WebAssembly pthreads. The game itself is not included: use your own legally obtained Animal Crossing: New Horizons data.

## Build

Run these commands from the repository root, with the Emscripten SDK activated:

```sh
git clone --depth 1 --branch v1.4.357 https://github.com/KhronosGroup/Vulkan-Headers.git /tmp/Vulkan-Headers
npm install --prefix web/kwvk
npm run --prefix web/kwvk build
rustup target add wasm32-unknown-unknown
cargo build --release --manifest-path web/kwvk/shader/Cargo.toml --target wasm32-unknown-unknown
mkdir -p web/kwvk/dist
cp web/kwvk/shader/target/wasm32-unknown-unknown/release/projectdodo_webgpu_shader.wasm web/kwvk/dist/shader.wasm
emcmake cmake -S . -B build-web -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DNX_VULKAN_INCLUDE=/tmp/Vulkan-Headers/include \
  -DNX_GAME_FROM_FOLDER=ON -DNX_LAUNCHER=OFF -DNX_TESTS=OFF \
  -DNX_GAME_DATA_DIR="$PWD/private/acnh"
cmake --build build-web --target acnh_web_bundle --parallel 2
```

The browser game side module is built only when generated game sources exist under `private/acnh/gen`. With those sources present, `acnh_web_bundle` also builds `private/acnh/game/web-wasm32/libacnh_game.so`. A plain public checkout can build the browser runtime, but cannot build or launch the actual game module without the user's private generated game sources.

## Run locally

```sh
python3 web/serve.py --directory build-web/web-dist
```

Open http://127.0.0.1:8000 in a WebGPU-capable Chromium browser. Do not open `index.html` with `file://`: pthreads require the response headers in `_headers`. Cloudflare Pages supports this `_headers` file; deploy the contents of `build-web/web-dist`. The staged folder also contains `serve.py`, so an extracted CI ZIP can be run with `python3 serve.py --directory .`.

Select the `private/acnh` directory in the page. The RomFS may be the prepared `romfs.pak` or an in-place `romfs/` or `extract/romfs/` tree. The launcher imports the analysis files, RomFS, user files, and the browser side module; generated C++ sources and native desktop game libraries are skipped. Save files under `user/` are synchronized to IndexedDB when available. Game data is imported into browser memory on each page load, so the first import can take time and needs substantial free RAM.

## Save transfer with Eden on Windows

The launcher can import an Eden/Yuzu-style ZIP before starting the game, and export the current browser save as a ZIP. Import validates the ACNH save files and keeps the previous browser save under `user/replaced/` instead of deleting it. The exported ZIP puts the save files at the archive root, which is the layout expected by Eden's per-game save importer.

To move a ProjectDodo save into Eden manually:

1. Export the save ZIP from ProjectDodo after the game has finished saving.
2. In Eden, start Animal Crossing once so its save folder is created.
3. Right-click Animal Crossing in Eden and choose **Open Save Data Location**.
4. Extract the ZIP and copy its contents into that folder, replacing the files there only after backing up the existing Eden save.

To move an Eden save back, use Eden's per-game save export (or ZIP the contents of its Save Data Location), select that ZIP in ProjectDodo's save-import field, and then launch. The browser import also accepts a single enclosing folder and an optional ACNH title-ID folder in the ZIP.

The browser transfer code is tested with a generated ZIP round-trip, but it has not yet been verified against a live Eden installation or an actual ACNH save. Keep backups on both sides until you've opened the transferred island successfully.

## Browser requirements and limitations

- WebGPU and shared-memory WebAssembly must be available; a browser without WebGPU cannot render the game.
- The build currently caps WebAssembly linear memory at 4 GiB. Browser/device memory limits may be lower.
- The public CI artifact contains the runtime and launcher only. It never contains Nintendo game data or a user-specific game side module.
- A successful runtime build is not proof that every game shader or game scene works. Actual game startup still requires testing with the user's own prepared game folder.
