"""Packs the pack's many-file folders into one archive each, for the Vita.

The Vita's memory card file system finds a file by reading its folder's entries in turn, so
opening one of 11,000 meshes costs a scan of a huge folder (on the hardware, much of a
second); the engine's loading crawled. Each folder becomes one file the engine opens once,
reading its files by offset (engine/src/fileio.c). The loose files are left as they are (the
host tests and Vita3K still read them; the engine prefers the archive when it's there).

Each file is stored compressed when that saves enough (version 2): LZ4 blocks, and for the
baked geometry first regrouped by byte - each 64 KB block's 16-byte vertices as all their first
bytes, then all their second bytes... (the positions', texture coordinates' and colours' high
bytes repeat a lot; together LZ4 finds them). The pack went from 10.7 GB to about 6; the Vita
unpacks LZ4 faster than its card reads, so loading doesn't slow.

Usage: python3 pack_archives.py <pack dir>

PACK_DIR/<folder>.skpak (little-endian): "SKPK", u32 version (2), u32 file count, u32 index
bytes; per file, sorted by name (bytes): u32 offset (from the archive's start), u32 stored
size, u32 size (unpacked), u8 method (0 stored, 1 LZ4, 2 LZ4 of the file regrouped by byte in
16-byte rows, each 64 KB block on its own - the rows' bytes 0 of the block, then their bytes 1...;
a last part under 16 bytes as it is), u8 0, u16 name length, the name (its path within the
folder, '/'-separated, as the engine asks for it); then the files' bytes, each at its offset
(4-aligned). LZ4 is the block format (no frame, no sizes: the index has them).
"""
import os
import struct
import sys
from multiprocessing import Pool

import lz4.block
import numpy as np

FOLDERS = ("meshes", "objects", "terrain", "textures", "navmesh", "actors", "interiors", "creatures", "lod", "grass")
SKIP = ("_preview",)  # (the converter's own pictures: never read by the engine)
VERSION = 2
STORED, LZ4, LZ4_ROWS = 0, 1, 2
ROW, BLOCK = 16, 65536  # (engine/src/fileio.c's)
WORTH = 0.92  # (compressed only when it saves more than this much of it)


def regroup(data):
    """The file's bytes regrouped in 16-byte rows, block by block (method 2)."""
    out = bytearray()
    for at in range(0, len(data), BLOCK):
        block = data[at:at + BLOCK]
        n = len(block) // ROW * ROW
        out += np.frombuffer(block[:n], np.uint8).reshape(-1, ROW).T.tobytes() + block[n:]
    return bytes(out)


def pack_file(path):
    """(method, stored bytes, size) for one file: the smallest of stored, LZ4 and LZ4 of its rows."""
    with open(path, "rb") as f:
        data = f.read()
    best = (STORED, data)
    if len(data) >= 64:
        plain = lz4.block.compress(data, mode="high_compression", compression=9, store_size=False)
        rows = lz4.block.compress(regroup(data), mode="high_compression", compression=9, store_size=False) \
            if len(data) >= ROW * 8 else plain
        method, packed = (LZ4_ROWS, rows) if len(rows) < len(plain) else (LZ4, plain)
        if len(packed) < len(data) * WORTH:
            best = (method, packed)
    return best[0], best[1], len(data)


def pack_folder(pack, folder, pool=None):
    root = os.path.join(pack, folder)
    names = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in SKIP and not d.startswith(".")]
        for f in filenames:
            if f.startswith("."):
                continue
            names.append(os.path.relpath(os.path.join(dirpath, f), root).replace(os.sep, "/"))
    names.sort(key=lambda n: n.encode())
    index_bytes = sum(16 + len(n.encode()) for n in names)
    out_path = os.path.join(pack, folder + ".skpak")
    raw_total = stored_total = 0
    entries = []
    paths = [os.path.join(root, n) for n in names]
    with open(out_path + ".tmp", "wb") as out:
        out.write(b"\0" * ((16 + index_bytes + 3) & ~3))  # (the header and index: written last, once the offsets are known)
        for n, (method, blob, size) in zip(names, (pool.imap(pack_file, paths, 16) if pool else map(pack_file, paths))):
            off = out.tell()
            out.write(blob)
            out.write(b"\0" * (-out.tell() % 4))
            entries.append((n, off, len(blob), size, method))
            raw_total += size
            stored_total += len(blob)
        if out.tell() >= 1 << 32:
            raise SystemExit(f"{folder}: {out.tell()} bytes - too big for one archive")
        out.seek(0)
        out.write(struct.pack("<4sIII", b"SKPK", VERSION, len(names), index_bytes))
        for n, off, stored, size, method in entries:
            nb = n.encode()
            out.write(struct.pack("<IIIBBH", off, stored, size, method, 0, len(nb)) + nb)
    os.replace(out_path + ".tmp", out_path)
    print(f"archives: {folder}.skpak {len(names)} files, {stored_total / 1e6:.0f} MB "
          f"({raw_total / 1e6:.0f} MB unpacked, {stored_total / max(raw_total, 1):.0%})")


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(1)
    with Pool() as pool:
        for folder in FOLDERS:
            if os.path.isdir(os.path.join(sys.argv[1], folder)):
                pack_folder(sys.argv[1], folder, pool)


if __name__ == "__main__":
    main()
