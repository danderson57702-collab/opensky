# Adds the mages' spell keys (their look: magicfx) to a pack's creatures/creatures.txt M lines without
# exporting the creatures again: each mage kind's body file (creatures/<kind>.sknpc) is named for the
# NPC it was made from, whose spell list gives them (converter/creatures.py: mage_spells). Then
# repack: python3 -c "import pack_archives; pack_archives.pack_folder('../pack', 'creatures')"
#   cd converter && python3 ../tools/patch_mage_art.py [PACK_DIR]
import os
import sys

sys.path.insert(0, ".")
import creatures as C
from dialogue import StringTables
from esm import LoadOrder
from extract_textures import SKYRIM_DATA


def run(pack):
    lo = LoadOrder(SKYRIM_DATA)
    records = C.Records(lo, StringTables(lo))
    by_eid = {(r.editor_id() or ""): r for r in records.npcs.values()}
    path = os.path.join(pack, "creatures", "creatures.txt")
    lines = open(path).read().splitlines()
    out, patched, missing = [], 0, []
    for line in lines:
        f = line.split("|")
        if f[0] != "M":
            out.append(line)
            continue
        f = f[:7]  # (the line as it was: element .. healing)
        with open(os.path.join(pack, "creatures", f[1] + ".sknpc"), "rb") as sk:
            eid = sk.read(40)[8:40].split(b"\0")[0].decode("latin1")
        npc = by_eid.get(eid) or next((r for e, r in by_eid.items() if len(eid) >= 31 and e.startswith(eid)), None)  # (cut at 31)
        if npc is None:
            missing.append((f[1], eid))
            out.append("|".join(f))
            continue
        art = C.mage_spells(lo, records.template(npc, 0x8))[3]
        dual = C._dual_caster(lo, npc)
        fl, cl = art.get("flesh", ("-", 0.0)), art.get("cloak", ("-", 0.0))
        f += [art.get("bolt", "-"), art.get("heal", "-"), art.get("ward", "-"), fl[0], f"{fl[1]:g}", cl[0], f"{cl[1]:g}",
              str(dual), str(art.get("held", 0)), f"{art.get('ward_mag', 0.0):g}", f"{art.get('reach', 0.0):.1f}"]
        out.append("|".join(f))
        patched += 1
    with open(path, "w") as w:
        w.write("\n".join(out) + "\n")
    print(f"mage art: {patched} kinds patched, missing {missing}")


if __name__ == "__main__":
    run(sys.argv[1] if len(sys.argv) > 1 else "../pack")
