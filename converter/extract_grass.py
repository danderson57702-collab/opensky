"""Skyrim's grass, scattered per cell as the game does it: each landscape texture (LTEX) lists its grass types
(GNAM -> GRAS: a model, a density, the slopes it grows on, how far from water), and a point of the ground grows the
grass of the texture that's strongest there. The points are a jittered grid; the engine (grass.c) draws the cells
around you, out to a short reach, fading at its edge.

PACK_DIR/grass/models.txt              one grass mesh name a line (meshes/<name>.skmesh)
PACK_DIR/grass/<prefix>_X_Y.skgrs      per cell (little-endian): "SKGR", u16 version 1, u16 0, i32 x, i32 y, u32 count;
                                       count x {u16 model, u8 turn (x 2pi/256), u8 scale (x 1/128), f32 x, y, z (meters,
                                       engine space)}

Usage: python3 extract_grass.py <pack dir> [spacing in meters]
"""
import math
import os
import struct
import sys

import numpy as np

from esm import LoadOrder
from extract_objects import ModelConverter, model_pack_name, write_model_table
from extract_textures import SKYRIM_DATA
from terrain import CELL_UNITS, GRID, QUAD_GRID, UNITS_PER_METER, cell_water_height, decode_land

SPACING_M = float(sys.argv[2]) if len(sys.argv) > 2 else 0.9  # (Skyrim's own is 0.3-1 m; the Vita: a clump this far apart)
SKGR_VERSION = 1


def grass_record(lo, gid):
    """GRAS -> (model path, density 0..1, min slope, max slope (degrees), units from water, position range m,
    height range, flags) or None."""
    rec = lo.record(gid, ("GRAS",))
    if rec is None or not rec.sub("MODL") or not rec.sub("DATA"):
        return None
    data = rec.sub("DATA")
    density, min_slope, max_slope = data[0], data[1], data[2]
    from_water = struct.unpack_from("<H", data, 4)[0]
    pos_range, height_range = struct.unpack_from("<2f", data, 12)
    flags = data[28] if len(data) > 28 else 0
    path = rec.sub("MODL").rstrip(b"\0").decode("cp1252").lower().replace("/", "\\")
    return path, density / 100.0, min_slope, max_slope, from_water / UNITS_PER_METER, pos_range / UNITS_PER_METER, \
        height_range, flags


class GrassTypes:
    def __init__(self, lo):
        self.lo = lo
        self.by_ltex = {}

    def of(self, ltex):
        if ltex not in self.by_ltex:
            out = []
            rec = self.lo.record(ltex, ("LTEX",)) if ltex else None
            if rec is not None:
                for st, payload in rec.subrecords():
                    if st == "GNAM" and len(payload) >= 4:
                        g = grass_record(self.lo, self.lo.global_id(rec.plugin, struct.unpack_from("<I", payload)[0]))
                        if g:
                            out.append(g)
            self.by_ltex[ltex] = out
        return self.by_ltex[ltex]


def strongest_texture(land, fx, fy):
    """The landscape texture strongest at (fx, fy) in 0..1 of the cell (0, 0: south-west)."""
    qx, qy = int(fx >= 0.5), int(fy >= 0.5)
    quad = land["quads"][qx + 2 * qy]
    lx, ly = (fx - 0.5 * qx) * 2.0, (fy - 0.5 * qy) * 2.0
    i = min(QUAD_GRID - 1, int(round(ly * (QUAD_GRID - 1))))
    j = min(QUAD_GRID - 1, int(round(lx * (QUAD_GRID - 1))))
    best, best_w, left = quad["base"], None, 1.0
    weights = {}
    for layer in reversed(quad["layers"]):  # (top layer first: each takes its share of what's left)
        a = float(np.clip(layer["alpha"][i, j], 0.0, 1.0))
        weights[layer["form"]] = weights.get(layer["form"], 0.0) + a * left
        left *= 1.0 - a
    weights[quad["base"]] = weights.get(quad["base"], 0.0) + left
    best = max(weights, key=weights.get)
    return best


def height_and_slope(h, fx, fy):
    """Bilinear height (units) and slope (degrees) of the (33,33) grid at (fx, fy)."""
    n = GRID - 1
    x, y = fx * n, fy * n
    j, i = min(n - 1, int(x)), min(n - 1, int(y))
    u, v = x - j, y - i
    z = h[i, j] * (1 - u) * (1 - v) + h[i, j + 1] * u * (1 - v) + h[i + 1, j] * (1 - u) * v + h[i + 1, j + 1] * u * v
    step = CELL_UNITS / n
    dzdx = ((h[i, j + 1] - h[i, j]) * (1 - v) + (h[i + 1, j + 1] - h[i + 1, j]) * v) / step
    dzdy = ((h[i + 1, j] - h[i, j]) * (1 - u) + (h[i + 1, j + 1] - h[i, j + 1]) * u) / step
    return z, math.degrees(math.atan(math.hypot(dzdx, dzdy)))


def scatter(lo, types, models, mesh_ix, x, y, land, cell_rec, water_default):
    rng = np.random.default_rng(((x * 73856093) ^ (y * 19349663)) & 0xFFFFFFFF)
    water = cell_water_height(cell_rec, water_default, float(land["heights"].min())) if cell_rec is not None else None
    n = max(1, int(CELL_UNITS / UNITS_PER_METER / SPACING_M))
    out = []
    for gy in range(n):
        for gx in range(n):
            fx, fy = (gx + rng.random()) / n, (gy + rng.random()) / n
            grasses = types.of(strongest_texture(land, fx, fy))
            if not grasses:
                continue
            g = grasses[int(rng.integers(len(grasses)))]
            path, density, min_slope, max_slope, from_water, pos_range, height_range, flags = g
            if rng.random() >= density:
                continue
            z, slope = height_and_slope(land["heights"], fx, fy)
            if slope < min_slope or (max_slope and slope > max_slope):
                continue
            if water is not None and not math.isnan(water) and z / UNITS_PER_METER < water + from_water:
                continue
            if path not in mesh_ix:
                idx = models.reconvert(path) if model_pack_name(path) in getattr(models, "_resumed", {}) else models.index_for(path)
                if idx is None:
                    mesh_ix[path] = None
                    continue
                mesh_ix[path] = sum(v is not None for v in mesh_ix.values())
            mi = mesh_ix[path]
            if mi is None:
                continue
            wx = (x + fx) * CELL_UNITS / UNITS_PER_METER
            wz = -(y + fy) * CELL_UNITS / UNITS_PER_METER
            scale = 1.0 + (rng.random() * 2.0 - 1.0) * min(0.5, height_range)
            out.append(struct.pack("<HBB3f", mi, int(rng.integers(256)), int(np.clip(scale * 128, 1, 255)),
                                   wx, z / UNITS_PER_METER, wz))
    return out


def main():
    pack = sys.argv[1]
    os.makedirs(os.path.join(pack, "grass"), exist_ok=True)
    lo = LoadOrder(SKYRIM_DATA)
    models = ModelConverter(pack)
    models.resume()
    types = GrassTypes(lo)
    mesh_ix = {}
    cells = lo.exterior_cells("Tamriel")
    from terrain import world_water_height
    water_default = world_water_height(lo, "Tamriel")
    have = {n[len("tamriel_"):-len(".skcell")] for n in os.listdir(os.path.join(pack, "terrain"))
            if n.startswith("tamriel_") and n.endswith(".skcell")}
    total = written = 0
    for (x, y), c in cells.items():
        if f"{x}_{y}" not in have or c["land"] is None:
            continue
        land = decode_land(c["land"], lo)
        if land["heights"] is None:
            continue
        entries = scatter(lo, types, models, mesh_ix, x, y, land, c["cell"], water_default)
        if not entries:
            continue
        with open(os.path.join(pack, "grass", f"tamriel_{x}_{y}.skgrs"), "wb") as f:
            f.write(struct.pack("<4sHHiiI", b"SKGR", SKGR_VERSION, 0, x, y, len(entries)))
            f.write(b"".join(entries))
        total += len(entries)
        written += 1
    names = [None] * len([v for v in mesh_ix.values() if v is not None])
    for path, i in mesh_ix.items():
        if i is not None:
            names[i] = model_pack_name(path)
    with open(os.path.join(pack, "grass", "models.txt"), "w") as f:
        f.write("\n".join(names) + "\n")
    write_model_table(models, pack)
    print(f"grass: {written} cells, {total} clumps ({total / max(written, 1):.0f} a cell), {len(names)} grass models; "
          f"{dict(models.stats)}")


if __name__ == "__main__":
    main()
