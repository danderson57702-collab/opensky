"""Converts the pack's textures again at a larger size, from the player's own Skyrim, keeping each one's old size as
its "far" size in the header's spare word: the engine loads that by default (the same video memory as before) and
raises a texture to its full size only while something using it is near you (objects.c: the texture residency).

    python3 upsize_textures.py <pack dir> [--dry] [--size 512]

Only textures read straight from Skyrim's archives are redone (a pack name is texture_pack_name(source), "_a" when
alpha-tested, "_c<N>" with Skyrim's own cut); made ones (faces, the land's colour) and those already at their
source's size are left. --dry: what it would cost on the card, nothing written. Then: python3 pack_archives.py <pack>
"""
import os
import re
import struct
import sys
from multiprocessing import Pool

from extract_textures import find, open_texture_archives
from meshes import texture_pack_name
from textures import convert

FULL_SIZE = 512  # (Skyrim's own are 512-2048: past this the Vita's 74 MB of video memory and the card's 8 GB say no)
SKIP_PREFIXES = ("facegen_", "terrain_tamriel_")  # (made here, or sized on purpose: lod.py, extract_objects)

_archives = None


def _header(path):
    with open(path, "rb") as f:
        magic, version, fmt, w, h, mips, base = struct.unpack("<4sHHHHHH", f.read(16))
    return fmt, w, h, base


def _source_dims(dds):
    h, w = struct.unpack_from("<II", dds, 12)
    return w, h


def _plan(pack, size):
    sources = {}
    for a in open_texture_archives():
        for p in a.entries:
            if p.endswith(".dds"):
                sources.setdefault(texture_pack_name(p), p)
    jobs = []
    tdir = os.path.join(pack, "textures")
    for name in sorted(os.listdir(tdir)):
        if not name.endswith(".sktex") or name.startswith(SKIP_PREFIXES):
            continue
        stem = name[:-6]
        m = re.match(r"^(.*?)(_a)?(_c(\d+))?$", stem)
        base, alpha, cut = m.group(1), bool(m.group(2)), int(m.group(4) or 0)
        src = sources.get(base) or sources.get(stem)
        if not src:
            continue
        fmt, w, h, far = _header(os.path.join(tdir, name))
        if far:  # (done already: its far size kept)
            continue
        jobs.append((os.path.join(tdir, name), src, alpha or fmt == 5, cut, max(w, h), size))
    return jobs


def _work(job):
    try:
        return _work_one(job)
    except Exception as e:  # (one unreadable source: left as it was)
        print(f"upsize: {job[0]}: {e}", flush=True)
        return 0, 0


def _work_one(job):
    path, src, alpha, cut, old, size = job
    global _archives
    if _archives is None:
        _archives = open_texture_archives()
    dds = find(_archives, src)
    sw, sh = _source_dims(dds)
    if max(sw, sh) <= old:
        return 0, 0
    data, _ = convert(dds, max_size=size, keep_alpha=alpha, alpha_test=alpha, cut=cut)
    data = bytearray(data)
    struct.pack_into("<H", data, 14, old)  # (the far size: what the engine loads by default)
    before = os.path.getsize(path)
    with open(path + ".new", "wb") as f:
        f.write(data)
    os.replace(path + ".new", path)
    return before, len(data)


def main():
    pack = sys.argv[1]
    size = int(sys.argv[sys.argv.index("--size") + 1]) if "--size" in sys.argv else FULL_SIZE
    jobs = _plan(pack, size)
    if "--dry" in sys.argv:
        grow = sum(((size // max(j[4], 1)) ** 2 - 1) * os.path.getsize(j[0]) for j in jobs if j[4] < size)
        print(f"upsize: {len(jobs)} textures, about +{grow / 1e6:.0f} MB before packing (sources smaller than {size} grow less)")
        return
    with Pool(maxtasksperchild=64) as pool:
        done = before = after = 0
        for b, a in pool.imap_unordered(_work, jobs, chunksize=8):
            if a:
                done += 1
                before += b
                after += a
    print(f"upsize: {done} of {len(jobs)} textures to {size} px, {before / 1e6:.0f} -> {after / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
