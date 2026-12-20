"""The spells' own look, from the player's files: each castable spell's (pack/spells.txt) magic
effect names its casting art (in the hands), its projectile, explosion and the art on whoever
it lands on, its light's colour and the shader its target glows with. Those effect models are
baked (fx_nif + fx_bake) for the engine's player (engine/src/fxmodel.c):

  PACK_DIR/magicfx/<model>.skfx       an effect model (its name: the .nif's path, lower case,
                                      "meshes\\" and ".nif" off, \\ as _)
  PACK_DIR/magicfx/<texture>.sktex    its textures, coloured through their gradients
  PACK_DIR/magicfx/spells.txt         key|cast|projectile|explosion|hit|light rgb|hit shader rgb a
  PACK_DIR/magicfx/extra.txt          name|model - the effects the engine plays by name (a summons'
                                      portal, a shout's...)

A spell with no model of its own in a slot keeps the engine's own look there.
"""
import glob
import os
import struct
import sys

from bsa import BSA
import fx_bake
import fx_nif
from textures import convert_image

EXTRA = {  # (the engine's own uses: played by these names)
    "summon_portal": "magic\\summontargetfx.nif",
    "summon_hand": "magic\\summonhandfx01.nif",
    "valor_portal": "magic\\summonvalortargetfx.nif",
    "banish": "magic\\summonbanishhandfx01.nif",
}


def model_key(nif_path):
    p = nif_path.lower().replace("/", "\\")
    if p.startswith("meshes\\"):
        p = p[7:]
    return p.rsplit(".", 1)[0].replace("\\", "_").replace(" ", "_")


def _u32(b, o=0):
    return struct.unpack_from("<I", b, o)[0]


def _model(r):
    m = r.sub("MODL") if r else None
    return m.rstrip(b"\0").decode("cp1252").lower() if m else ""


def export(lo, pack, data_dir):
    out = os.path.join(pack, "magicfx")
    os.makedirs(out, exist_ok=True)
    arcs = [BSA(p) for p in sorted(glob.glob(os.path.join(data_dir, "*.bsa")))]

    def find(path):
        path = path.lower().replace("/", "\\")
        for b in arcs:
            if path in b.entries:
                return b.read(path)
        return None

    # The castable spells, by their editor ids (spells.txt: the engine's seven, then the X lines)
    keys = []
    with open(os.path.join(pack, "spells.txt")) as f:
        for line in f:
            fl = line.rstrip("\n").split("|")
            if fl and fl[0]:
                keys.append(fl[1] if fl[0] == "X" else fl[0])
    spel = {}
    for p in lo.plugins:
        for r in p.records_of_type("SPEL"):
            spel[r.editor_id().lower()] = r

    def ref(r, local, t):
        return lo.record(lo.global_id(r.plugin, local), types=(t,)) if local else None

    models = set(EXTRA.values())
    rows = []
    for key in keys:
        s = spel.get(key.lower())
        mg = None
        if s:
            for st, v in s.subrecords():
                if st == "EFID":
                    mg = ref(s, _u32(v), "MGEF")
                    break
        if not mg or not mg.sub("DATA") or len(mg.sub("DATA")) < 120:
            continue
        d = mg.sub("DATA")
        cast = _model(ref(mg, _u32(d, 92), "ARTO"))
        proj = _model(ref(mg, _u32(d, 72), "PROJ"))
        expl = _model(ref(mg, _u32(d, 76), "EXPL"))
        hit = _model(ref(mg, _u32(d, 96), "ARTO"))
        light = ref(mg, _u32(d, 24), "LIGH")
        lrgb = (255, 255, 255)
        if light and light.sub("DATA") and len(light.sub("DATA")) >= 12:
            lrgb = tuple(light.sub("DATA")[8:11])
        for m in (cast, proj, expl, hit):
            if m and "fxemptyobject" not in m:
                models.add(m)
        rows.append((key, cast, proj, expl, hit, lrgb))

    baked, textures = {}, {}
    for m in sorted(models):
        raw = find("meshes\\" + m)
        if raw is None:
            continue
        try:
            nif = fx_nif.EffectNif(raw, m)
            data, tex = fx_bake.bake(nif, m)
        except Exception as e:  # (one model unreadable: the spell keeps the engine's own look there)
            print(f"magicfx: {m}: {e}")
            continue
        if not data:
            continue
        with open(os.path.join(out, model_key(m) + ".skfx"), "wb") as f:
            f.write(data)
        baked[m] = len(data)
        textures.update(tex)
    made = 0
    for name, (src, grey, pc, pa, atlas) in sorted(textures.items()):
        # (a gradient's texture: at its rows for colours 1, 0.7, 0.45, 0.2 - the dimmer smaller -
        # fxmodel.c draws the nearest: _r2, _r3, _r4)
        rows_v = ((1.0, "", 256), (0.7, "_r2", 128), (0.45, "_r3", 128), (0.2, "_r4", 128)) if grey and (pc or pa) else ((1.0, "", 256),)
        for row_v, suffix, cap in rows_v:
            img = fx_bake.bake_texture(lambda p: find(p), src, grey, pc, pa, atlas, size_cap=cap, row_v=row_v)
            if img is None:
                break
            with open(os.path.join(out, name + suffix + ".sktex"), "wb") as f:
                f.write(convert_image(img, max_size=max(img.size), keep_alpha=True))
            made += 1

    def k(m):
        return model_key(m) if m in baked else ""

    with open(os.path.join(out, "spells.txt"), "w") as f:
        for key, cast, proj, expl, hit, lrgb in rows:
            f.write(f"{key}|{k(cast)}|{k(proj)}|{k(expl)}|{k(hit)}|{lrgb[0]} {lrgb[1]} {lrgb[2]}\n")
    with open(os.path.join(out, "extra.txt"), "w") as f:
        for name, m in EXTRA.items():
            if m in baked:
                f.write(f"{name}|{model_key(m)}\n")
    total = sum(baked.values())
    print(f"magicfx: {len(baked)} effect models ({total // 1024} KB), {made} textures, {len(rows)} spells")
    return len(baked)


if __name__ == "__main__":
    from esm import LoadOrder
    from extract_textures import SKYRIM_DATA
    export(LoadOrder(SKYRIM_DATA), sys.argv[1], SKYRIM_DATA)
