"""Skyrim's smoke columns (chimneys, Riverwood's smithy, burning buildings: extract_objects.SMOKE_COLUMNS) added to a pack
that's already converted: each placement in the open world and the walled cities goes into its cell's .skobj as an
object with nothing to draw but a smoke point (fx.txt kind 2), and the puff texture (fx_smoke: Skyrim's smokeparticles01,
see extract_objects.write_spell_textures) is written. Then repack the objects and textures archives. Run again: placements already in are left be.

Usage: python3 add_smoke.py <pack dir>
"""
import collections
import os
import struct
import sys

import numpy as np

from esm import LoadOrder
from extract_objects import SMOKE_COLUMNS, SKOB_VERSION, ModelConverter, entry_for_ref, write_model_table
from extract_textures import SKYRIM_DATA
from worlds import CITIES


def main():
    pack = sys.argv[1]
    lo = LoadOrder(SKYRIM_DATA)
    models = ModelConverter(pack)
    models.resume()
    from extract_objects import write_spell_textures  # (fx_smoke: Skyrim's smoke wisps, with the other sprites)
    from extract_textures import open_texture_archives
    write_spell_textures(pack, open_texture_archives())
    worlds = [("Tamriel", "tamriel")] + [(w, p) for w, p, _ in CITIES]
    skipped = collections.Counter()
    added = files = 0
    for world, prefix in worlds:
        for (x, y), c in lo.exterior_cells(world).items():
            new = []
            for ref in c["refs"]:
                name = ref.sub("NAME")
                if not name:
                    continue
                base = lo.record(lo.global_id(ref.plugin, struct.unpack("<I", name)[0]), ("MSTT", "STAT", "ACTI"))
                modl = base.sub("MODL") if base else None
                if not modl or modl.rstrip(b"\0").decode("cp1252").lower().replace("/", "\\") not in SMOKE_COLUMNS:
                    continue
                entry = entry_for_ref(lo, models, ref, skipped)
                if entry:
                    new.append(entry)
            if not new:
                continue
            path = os.path.join(pack, "objects", f"{prefix}_{x}_{y}.skobj")
            data = open(path, "rb").read() if os.path.exists(path) else struct.pack("<4sHHiiI", b"SKOB", SKOB_VERSION, 0, x, y, 0)
            new = [e for e in new if e not in data]
            if not new:
                continue
            count = struct.unpack_from("<I", data, 16)[0] + len(new)
            with open(path, "wb") as f:
                f.write(data[:16] + struct.pack("<I", count) + data[20:] + b"".join(new))
            added += len(new)
            files += 1
    write_model_table(models, pack)
    print(f"smoke: {added} columns added in {files} cell files; {dict(skipped)}; repack objects and textures")


if __name__ == "__main__":
    main()
