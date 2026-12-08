#!/usr/bin/env python3
"""Copy transitive runtime DLLs from MSYS2/MinGW bin dir next to a Windows PE binary.

Parses PE32/PE32+ import and delay-import tables directly in pure Python so it works
identically on x86_64 (UCRT64) and ARM64 (CLANGARM64) without relying on ldd/objdump.
"""
from __future__ import annotations

import argparse
import os
import shutil
import struct
import sys
from collections import deque


def read_cstr(data: bytes, off: int) -> str:
    end = data.find(b"\x00", off)
    if end < 0:
        return ""
    return data[off:end].decode("ascii", errors="ignore")


def pe_imported_dlls(path: str) -> list[str]:
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 0x40 or data[:2] != b"MZ":
        return []
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if pe + 24 > len(data) or data[pe : pe + 4] != b"PE\x00\x00":
        return []
    num_sec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    if opt + opt_sz > len(data) or opt_sz < 96:
        return []
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic == 0x20B:  # PE32+
        dd_off = opt + 112
        num_rvas = struct.unpack_from("<I", data, opt + 108)[0]
    elif magic == 0x10B:  # PE32
        dd_off = opt + 96
        num_rvas = struct.unpack_from("<I", data, opt + 92)[0]
    else:
        return []

    sec_off = opt + opt_sz
    sections = []
    for i in range(num_sec):
        s = sec_off + i * 40
        if s + 40 > len(data):
            break
        vsize, va, rsize, roff = struct.unpack_from("<IIII", data, s + 8)
        sections.append((va, max(vsize, rsize), roff, rsize))

    def rva_to_off(rva: int) -> int | None:
        for va, span, roff, rsize in sections:
            if va <= rva < va + span:
                delta = rva - va
                if delta < rsize and roff + delta < len(data):
                    return roff + delta
        return None

    dlls: list[str] = []

    # Entry 1: Import Directory (20-byte IMAGE_IMPORT_DESCRIPTOR)
    if num_rvas > 1 and dd_off + 16 <= len(data):
        imp_rva, _ = struct.unpack_from("<II", data, dd_off + 8)
        if imp_rva:
            off = rva_to_off(imp_rva)
            while off is not None and off + 20 <= len(data):
                orig_thunk, _, _, name_rva, first_thunk = struct.unpack_from("<IIIII", data, off)
                if orig_thunk == 0 and name_rva == 0 and first_thunk == 0:
                    break
                if name_rva:
                    noff = rva_to_off(name_rva)
                    if noff is not None:
                        name = read_cstr(data, noff)
                        if name:
                            dlls.append(name)
                off += 20

    # Entry 13: Delay Import Directory (32-byte ImgDelayDescr)
    if num_rvas > 13 and dd_off + 14 * 8 <= len(data):
        delay_rva, _ = struct.unpack_from("<II", data, dd_off + 13 * 8)
        if delay_rva:
            off = rva_to_off(delay_rva)
            while off is not None and off + 32 <= len(data):
                attrs, name_rva = struct.unpack_from("<II", data, off)
                if name_rva == 0:
                    break
                if attrs & 1:  # RVA-based (standard in PE32+)
                    noff = rva_to_off(name_rva)
                    if noff is not None:
                        name = read_cstr(data, noff)
                        if name:
                            dlls.append(name)
                off += 32

    return dlls


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("exe", help="Path to target .exe")
    ap.add_argument("search_dir", help="Directory to search for non-system DLLs (e.g. $MINGW_PREFIX/bin)")
    ap.add_argument("dest_dir", help="Output directory to copy DLLs into")
    args = ap.parse_args()

    available: dict[str, str] = {}
    for entry in os.listdir(args.search_dir):
        if entry.lower().endswith(".dll"):
            available[entry.lower()] = os.path.join(args.search_dir, entry)

    os.makedirs(args.dest_dir, exist_ok=True)
    queue: deque[str] = deque([args.exe])
    copied: set[str] = set()

    while queue:
        cur = queue.popleft()
        for dll in pe_imported_dlls(cur):
            key = dll.lower()
            if key in copied:
                continue
            src = available.get(key)
            if not src:
                continue
            copied.add(key)
            dst = os.path.join(args.dest_dir, os.path.basename(src))
            shutil.copy2(src, dst)
            queue.append(src)

    print(f"Bundled {len(copied)} DLLs from {args.search_dir} into {args.dest_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
