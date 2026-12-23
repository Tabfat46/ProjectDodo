#!/usr/bin/env python3
from pathlib import Path
import sys

root = Path(sys.argv[1])
required = [
    "index.html",
    "launcher.js",
    "acnh-web.mjs",
    "acnh-web.wasm",
    "kwvk.js",
    "shader.wasm",
    "_headers",
    "README.md",
    "serve.py",
]
missing = [name for name in required if not (root / name).is_file() or (root / name).stat().st_size == 0]
if missing:
    raise SystemExit("browser bundle is incomplete: " + ", ".join(missing))

html = (root / "index.html").read_text()
launcher = (root / "launcher.js").read_text()
headers = (root / "_headers").read_text()
if 'src="./launcher.js"' not in html:
    raise SystemExit("index.html does not load launcher.js")
if 'from "./acnh-web.mjs"' not in launcher or 'from "./kwvk.js"' not in launcher:
    raise SystemExit("launcher imports do not match the staged bundle")
if "Cross-Origin-Opener-Policy: same-origin" not in headers:
    raise SystemExit("missing COOP header")
if "Cross-Origin-Embedder-Policy: require-corp" not in headers:
    raise SystemExit("missing COEP header")
if "game/web-wasm32/libacnh_game.so" not in launcher:
    raise SystemExit("launcher does not validate the browser side module")
cmake = (Path(__file__).resolve().parents[1] / "CMakeLists.txt").read_text()
if 'OUTPUT_NAME "${NX_GAME}_game"' not in cmake:
    raise SystemExit("CMake browser side-module filename does not match the runtime loader")
if "mountProjectDodoIDBFS" not in launcher:
    raise SystemExit("launcher does not mount persistent save storage")
if "mountProjectDodoIDBFS" not in (root / "acnh-web.mjs").read_text():
    raise SystemExit("IDBFS helper was not embedded in the Emscripten module")
print("browser bundle contents, launcher wiring, and IDBFS integration verified")
