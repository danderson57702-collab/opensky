# Adds each magic effect's enchant glow (the colour its Enchant Shader shows on a weapon: converter/items.py
# Database._enchant_rgb) to a pack's items/items.txt M lines without exporting the world again.
#   cd converter && python3 ../tools/patch_enchant_glow.py [PACK_DIR]
import os
import struct
import sys

sys.path.insert(0, ".")
import items as I
from dialogue import StringTables
from esm import LoadOrder
from extract_textures import SKYRIM_DATA


def run(pack):
    lo = LoadOrder(SKYRIM_DATA)
    db = I.Database.__new__(I.Database)  # (only its glow reader: no export)
    db.lo = lo
    by_eid = {}
    for p in lo.plugins:
        for r in p.records_of_type("MGEF"):
            if r.editor_id():
                r.plugin = getattr(r, "plugin", p)
                by_eid[r.editor_id()] = r
    path = os.path.join(pack, "items", "items.txt")
    with open(path, encoding="cp1252", errors="replace") as f:
        lines = f.read().split("\n")
    glowing = 0
    for n, line in enumerate(lines):
        f = line.split("\t")
        if f[0] != "M" or len(f) < 10:
            continue
        rec = by_eid.get(f[2])
        d = rec.sub("DATA") if rec else b""
        glow = db._enchant_rgb(rec.plugin, struct.unpack_from("<I", d, 36)[0]) if len(d) >= 40 else 0
        lines[n] = "\t".join(f[:10] + [f"{glow:06x}"])
        glowing += glow != 0
    with open(path, "w", encoding="cp1252", errors="replace") as f:
        f.write("\n".join(lines))
    print(f"{glowing} effects glow")


if __name__ == "__main__":
    run(sys.argv[1] if len(sys.argv) > 1 else "../pack")
