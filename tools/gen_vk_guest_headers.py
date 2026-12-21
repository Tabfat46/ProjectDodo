#!/usr/bin/env python3
"""Create Vulkan headers whose struct members use the 64-bit AArch64 guest ABI.

The Vulkan function prototypes remain wasm32-native. Only fields *inside Vulkan
structs* are widened, so a driver entry point receives a host pointer to guest
bytes and can read the original AArch64 layout without truncating nested pointers.
"""
from __future__ import annotations

import argparse
import pathlib
import re
import shutil

DISPATCHABLE_HANDLES = {
    "VkInstance", "VkPhysicalDevice", "VkDevice", "VkQueue", "VkCommandBuffer",
}
PLATFORM_POINTER_HANDLES = {
    "HANDLE", "HINSTANCE", "HWND", "HMONITOR", "HDC", "HGLRC",
    "Window", "RROutput", "RRCrtc", "Display",
}
WIDE_SCALARS = {
    "size_t": "uint64_t",
    "intptr_t": "int64_t",
    "uintptr_t": "uint64_t",
    "long": "int64_t",
    "unsigned long": "uint64_t",
}
MEMBER = re.compile(
    r"^(?P<indent>\s*)(?P<type>[^;{}]+?)\s+(?P<name>[A-Za-z_]\w*)"
    r"(?P<array>\s*\[[^\]]+\])?\s*;(?P<tail>.*)$"
)
STRUCT_START = re.compile(r"\b(?:typedef\s+)?(?:struct|union)\s+Vk[A-Za-z0-9_]+\b")


def patch_member(line: str) -> tuple[str, bool]:
    # Preserve preprocessor directives, comments and non-member declarations.
    code, marker, comment = line.partition("//")
    match = MEMBER.match(code.rstrip("\r\n"))
    if not match:
        return line, False
    original_type = " ".join(match.group("type").split())
    base_type = original_type.replace("const ", "").replace("volatile ", "").strip()
    widen = (
        "*" in original_type
        or base_type.startswith("PFN_vk")
        or base_type in DISPATCHABLE_HANDLES
        or base_type in PLATFORM_POINTER_HANDLES
        or base_type in WIDE_SCALARS
    )
    if not widen:
        return line, False
    replacement = WIDE_SCALARS.get(base_type, "uint64_t")
    tail = match.group("tail")
    if marker:
        tail += marker + comment
    newline = "\n" if line.endswith("\n") else ""
    return (
        f"{match.group('indent')}{replacement} {match.group('name')}"
        f"{match.group('array') or ''};{tail}{newline}",
        True,
    )


def patch_header(text: str) -> tuple[str, int]:
    output: list[str] = []
    depth = 0
    in_vk_struct = False
    pending_struct = False
    changed = 0
    for line in text.splitlines(keepends=True):
        if not in_vk_struct:
            if STRUCT_START.search(line):
                if "{" in line:
                    in_vk_struct = True
                    depth = line.count("{") - line.count("}")
                else:
                    pending_struct = True
                output.append(line)
                continue
            if pending_struct:
                output.append(line)
                if "{" in line:
                    in_vk_struct = True
                    depth = line.count("{") - line.count("}")
                    pending_struct = False
                elif ";" in line:
                    pending_struct = False
                continue
            output.append(line)
            continue
        patched, did_change = patch_member(line)
        output.append(patched)
        changed += int(did_change)
        depth += line.count("{") - line.count("}")
        if depth <= 0:
            in_vk_struct = False
            depth = 0
    return "".join(output), changed


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    source = args.source.resolve()
    output = args.output.resolve()
    if not source.is_dir():
        raise SystemExit(f"Vulkan header source directory not found: {source}")
    if output.exists():
        shutil.rmtree(output)
    shutil.copytree(source, output)
    files = 0
    members = 0
    for header in output.rglob("*.h"):
        original = header.read_text(encoding="utf-8")
        patched, count = patch_header(original)
        if count:
            header.write_text(patched, encoding="utf-8")
            files += 1
            members += count
    print(f"Generated 64-bit guest-layout Vulkan headers: {files} files, {members} widened members")


if __name__ == "__main__":
    main()
