"""Corrects a pack's NPC hair, brow and beard colours in place: packs converted while npcs._hair_color doubled
the FaceGen head's hair tint (already Skyrim's x 2) - dark hair came out light grey, read as blonde (Lydia,
Farkas: HairColor11Black). Halves those vertex colours and lifts them to npcs.HAIR_MIN_LUMINANCE, as
_hair_color now makes them; once (a marker file remembers). Repack the actors archive after.

Usage: python3 fix_hair_colors.py <pack dir>
"""
import glob
import os
import struct
import sys

import numpy as np

from npcs import HAIR_MIN_LUMINANCE

MARKER = ".hair_colors_fixed"
HAIR_WORDS = ("hair", "brow", "beard")


def fix(path):
    d = bytearray(open(path, "rb").read())
    if d[:4] != b"SKNP":
        return 0
    o = 40
    o += 4 + struct.unpack_from("<I", d, o)[0] * 16
    o += 4 + struct.unpack_from("<I", d, o)[0] * 52 + 52
    n = struct.unpack_from("<I", d, o)[0]
    o += 4
    changed = 0
    for _ in range(n):
        _two, tl, _part = struct.unpack_from("<BBH", d, o)
        o += 4
        name = bytes(d[o:o + tl]).decode("latin-1")
        o += (tl + 3) // 4 * 4
        vc, ic = struct.unpack_from("<II", d, o)
        o += 8
        v = np.frombuffer(d, np.uint8, vc * 32, o).reshape(vc, 32).copy()
        rgb = v[:, 24:27].astype(np.float64) / 255
        if any(w in name.lower() for w in HAIR_WORDS) and len(v) and (rgb < 0.999).any():
            c = rgb * 0.5
            lum = 0.299 * c[:, 0] + 0.587 * c[:, 1] + 0.114 * c[:, 2]
            low = lum < HAIR_MIN_LUMINANCE
            c[low] = np.where(lum[low, None] > 0.02, c[low] * (HAIR_MIN_LUMINANCE / np.maximum(lum[low, None], 1e-3)),
                              HAIR_MIN_LUMINANCE)
            v[:, 24:27] = (np.clip(c, 0, 1) * 255).astype(np.uint8)
            d[o:o + vc * 32] = v.tobytes()
            changed += 1
        o += vc * 32 + (ic * 2 + 3) // 4 * 4
        o += 4 + struct.unpack_from("<I", d, o)[0] * 8
    if changed:
        with open(path, "wb") as f:
            f.write(d)
    return changed


def main(pack):
    marker = os.path.join(pack, "actors", MARKER)
    if os.path.exists(marker):
        print("hair colours: already fixed")
        return
    files = batches = 0
    for path in glob.glob(os.path.join(pack, "actors", "*.sknpc")):
        k = fix(path)
        files += k > 0
        batches += k
    open(marker, "w").write("1\n")
    print(f"hair colours: {batches} hair, brow and beard parts in {files} people")


if __name__ == "__main__":
    main(sys.argv[1])
