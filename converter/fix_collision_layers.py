"""Skyrim's collision boxes (CollisionMarker, XPRM boxes) each carry a collision layer (XTRI). Many are
L_NAVCUT (49): they only shape the navmesh, and the player walks through them. The converter placed every box as a
wall, which left invisible knee-high walls, e.g. in Fort Greenwall's gate (a tester's report, Dec 19). This script
fixes a pack that's already converted: each placed box whose layer doesn't block the player is moved far under the
world, in the cells' .skobj files and the interiors' .skint files (the entries keep their places). Then repack the
objects and interiors archives.

Usage: python3 fix_collision_layers.py <pack dir>
"""
import glob
import os
import struct
import sys

import numpy as np

from esm import LoadOrder
from extract_objects import COLLISION_BOX_BLOCKING_LAYERS, COLLISION_BOX_MODEL, XPRM_BOX, ref_transform
from extract_textures import SKYRIM_DATA

# Layers a collision box blocks the player on (Skyrim's OL_* numbers): static, anim static, terrain, ground,
# invisible wall, collision box, character controller, stair helper. Every other one (navcut 49, triggers, picks,
# camera, actor zones...) lets you through.
BLOCKING_LAYERS = COLLISION_BOX_BLOCKING_LAYERS
GONE_Y = -100000.0


def blocks(ref):
    xtri = ref.sub("XTRI")
    return not xtri or struct.unpack_from("<I", xtri)[0] in BLOCKING_LAYERS


def box_translation(ref):
    xscl = ref.sub("XSCL")
    scale = struct.unpack("<f", xscl)[0] if xscl else 1.0
    _m, t = ref_transform(ref.sub("DATA"), scale)
    return np.asarray(t, dtype="<f4").tobytes()


def passable_boxes(lo):
    """The translations (as packed float32 bytes) of every collision box the player walks through."""
    out = set()

    def take(ref):
        name, xprm = ref.sub("NAME"), ref.sub("XPRM")
        if not name or not xprm or len(xprm) < 32 or struct.unpack_from("<I", xprm, 28)[0] != XPRM_BOX:
            return
        base = lo.record(lo.global_id(ref.plugin, struct.unpack("<I", name)[0]), ("STAT", "MSTT", "ACTI"))
        if base is None or base.editor_id() != "CollisionMarker" or blocks(ref) or not ref.sub("DATA"):
            return
        out.add(box_translation(ref))

    seen = set()  # (exterior_cells merges every plugin: each world once)
    for p in lo.plugins:
        for w in p.world_records():
            wid = w.editor_id()
            if not wid or wid in seen:
                continue
            seen.add(wid)
            for c in lo.exterior_cells(wid).values():
                for ref in c["refs"]:
                    take(ref)
    for c in lo.interior_cells().values():
        for ref in c["refs"]:
            take(ref)
    return out


def main():
    pack = sys.argv[1]
    models = open(os.path.join(pack, "objects", "models.txt")).read().splitlines()
    box_ix = next(i for i, line in enumerate(models) if line.split(" ")[0] == COLLISION_BOX_MODEL)
    lo = LoadOrder(SKYRIM_DATA)
    gone = passable_boxes(lo)
    print(f"collision boxes the player walks through: {len(gone)}")
    moved = files = 0
    paths = glob.glob(os.path.join(pack, "objects", "*_*_*.skobj")) + glob.glob(os.path.join(pack, "interiors", "*.skint"))
    for path in paths:
        data = bytearray(open(path, "rb").read())
        changed = 0
        for t in gone:
            at = data.find(t)
            while at >= 0:
                start = at - 40  # (u16 model, u16 switch, 9 floats, then t)
                if start >= 0 and struct.unpack_from("<H", data, start)[0] == box_ix:
                    struct.pack_into("<f", data, at + 4, GONE_Y)
                    changed += 1
                at = data.find(t, at + 1)
        if changed:
            open(path, "wb").write(data)
            moved += changed
            files += 1
    print(f"moved {moved} boxes out of the way in {files} files (model {box_ix}); repack objects and interiors")


if __name__ == "__main__":
    main()
