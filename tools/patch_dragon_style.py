# Adds each dragon kind's flight style (its NPC's combat style, CSTY CSFL: converter/creatures.py
# Kinds._flight_style) to a pack's creatures/creatures.txt G lines without exporting the creatures again: each
# kind's body file (creatures/<kind>.sknpc) is named for the NPC it was made from. Then repack:
#   python3 -c "import pack_archives; pack_archives.pack_folder('../pack', 'creatures')"
#   cd converter && python3 ../tools/patch_dragon_style.py [PACK_DIR]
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
    kinds = C.Kinds.__new__(C.Kinds)  # (only its style reader)
    kinds.lo, kinds.r = lo, records
    by_eid = {(r.editor_id() or ""): r for r in records.npcs.values()}
    path = os.path.join(pack, "creatures", "creatures.txt")
    lines = open(path).read().splitlines()
    titles = {l.split("|")[1]: l.split("|")[2] for l in lines if l.startswith("K|")}
    healths = {l.split("|")[1]: round(float(l.split("|")[3])) for l in lines if l.startswith("K|")}
    by_look = {}
    for g, npc in records.npcs.items():  # (the dragons: by name and health, as the K lines give them)
        rn = npc.sub("RNAM")
        race = lo.record(lo.global_id(npc.plugin, C._u32(rn)), types=("RACE",)) if rn else None
        if race is None or race.editor_id() not in C.DRAGON_RACES:
            continue
        try:
            key = (records.name(npc).replace("|", "/"), round(records.health(npc, race)))
        except Exception:  # (a record that won't say: not this one)
            continue
        if key not in by_look or (npc.editor_id() or "").startswith("EncDragon"):
            by_look[key] = npc
    out, patched, missing = [], 0, []
    for line in lines:
        f = line.split("|")
        if f[0] != "G":
            out.append(line)
            continue
        f = f[:6]  # (the line as it was: element .. bones)
        with open(os.path.join(pack, "creatures", f[1] + ".sknpc"), "rb") as sk:
            eid = sk.read(40)[8:40].split(b"\0")[0].decode("latin1")
        npc = by_eid.get(eid) or next((r for e, r in by_eid.items() if len(eid) >= 31 and e.startswith(eid)), None)
        if npc is None:  # (a dragon's body is named for its kind: the NPC by its title and health)
            npc = by_look.get((titles.get(f[1]), healths.get(f[1])))
        if npc is None and f[1].startswith("dragon") and f[1][6:] in ("", "2", "3", "4", "5"):
            npc = by_eid.get(C.DRAGON_NPCS[int(f[1][6:] or 1) - 1])  # (the land's five: made first, in that order)
        style = kinds._flight_style(npc) if npc is not None else ()
        if not style:
            missing.append((f[1], eid))
        f += [f"{x:.2f}" for x in style]
        out.append("|".join(f))
        patched += bool(style)
    with open(path, "w") as w:
        w.write("\n".join(out) + "\n")
    print(f"dragon styles: {patched} kinds patched, missing {missing}")


if __name__ == "__main__":
    run(sys.argv[1] if len(sys.argv) > 1 else "../pack")
