"""Skyrim's loading screens (LSCR), from the player's own plugins: each one's model, turned as Skyrim shows
it, and its line of lore.

The models go through the objects' converter (appended to objects/models.txt, their meshes and textures
in the pack as any model's); the screens are listed in ui/loadscreens.txt, one a line:

    <model index> <scale> <m00> <m01> ... <m22>\t<text>

m: the screen's rotation (LSCR RNAM, degrees about x, y, z as a reference's), engine space. Only the
screens shown anywhere (no conditions: 231 of Skyrim's 354 - the others wait on a quest or a place);
the engine picks one at random as a place loads (engine/src/loadscreen.c).

Usage: python3 loadscreens.py <pack dir>
"""
import os
import struct
import sys

from esm import LoadOrder
from extract_objects import ModelConverter, ref_transform, write_model_table
from dialogue import StringTables
from extract_textures import SKYRIM_DATA


def _u32(b):
    return struct.unpack_from("<I", b)[0]


def export(lo, pack, models=None, strings=None):
    """Writes ui/loadscreens.txt (and the models' meshes and textures); returns how many screens."""
    own_models = models is None
    if own_models:
        models = ModelConverter(pack)
        models.resume()
    strings = strings or StringTables(lo)
    lines, seen = [], set()
    for p in lo.plugins:
        for r in p.records_of_type("LSCR"):
            if r.sub("CTDA") or not r.sub("NNAM") or not r.sub("DESC"):
                continue
            gid = lo.global_id(r.plugin, r.form_id)
            if gid in seen:
                continue
            seen.add(gid)
            st = lo.record(lo.global_id(r.plugin, _u32(r.sub("NNAM"))), types=("STAT",))
            modl = st.sub("MODL") if st is not None else None
            if not modl:
                continue
            path = modl.rstrip(b"\0").decode("cp1252", "replace").lower().replace("/", "\\")
            idx = models.index_for(path)
            if idx is None:
                continue
            text = strings.get(r.plugin, _u32(r.sub("DESC")), "strings") or ""  # (LSCR DESC: in .STRINGS, not DL)
            text = " ".join(text.split())
            if not text:
                continue
            scale = struct.unpack("<f", r.sub("SNAM"))[0] if r.sub("SNAM") else 1.0
            rx, ry, rz = struct.unpack("<3h", r.sub("RNAM")) if r.sub("RNAM") else (0, 0, 0)
            rad = 3.14159265 / 180.0
            m, _ = ref_transform(struct.pack("<6f", 0, 0, 0, rx * rad, ry * rad, rz * rad), 1.0)
            lines.append(f"{idx} {scale:.3f} " + " ".join(f"{v:.4f}" for v in m.reshape(-1)) + "\t" + text + "\n")
    if own_models:
        write_model_table(models, pack)
    os.makedirs(os.path.join(pack, "ui"), exist_ok=True)
    with open(os.path.join(pack, "ui", "loadscreens.txt"), "w", encoding="utf-8") as f:
        f.write("".join(lines))
    return len(lines)


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(1)
    n = export(LoadOrder(SKYRIM_DATA), sys.argv[1])
    print(f"loading screens: {n}")


if __name__ == "__main__":
    main()
