"""Re-converts the pack's tree models whole (extract_objects.FULL_TREE_PREFIXES), keeping their model numbers.
Then re-bake the cells (bake_cells.py) and repack meshes. Usage: python3 retree.py <pack dir>"""
import struct
import sys

from esm import LoadOrder
from extract_objects import FULL_TREE_PREFIXES, ModelConverter, model_pack_name, write_model_table
from extract_textures import SKYRIM_DATA


def main():
    pack = sys.argv[1]
    lo = LoadOrder(SKYRIM_DATA)
    models = ModelConverter(pack)
    models.resume()
    have = set(getattr(models, "_resumed", {}))
    done = set()
    for p in lo.plugins:
        for rtype in ("TREE", "STAT"):
            for rec in p.records_of_type(rtype):
                modl = rec.sub("MODL")
                if not modl:
                    continue
                path = modl.rstrip(b"\0").decode("cp1252").lower().replace("/", "\\")
                if not path.startswith(FULL_TREE_PREFIXES) or path in done or model_pack_name(path) not in have:
                    continue
                mnam = rec.sub("MNAM") if rtype == "STAT" else None
                lod = None
                if mnam:
                    first = mnam[:260].split(b"\0")[0].decode("cp1252").lower().replace("/", "\\")
                    lod = first if first and "iclod" not in first else None
                models.reconvert(path, lod)
                done.add(path)
    write_model_table(models, pack)
    print(f"retree: {len(done)} tree models whole; {dict(models.stats)}")


if __name__ == "__main__":
    main()
