"""Skyrim's distant detail, for the engine to draw past the cells it loads in full (testers: "distant trees and
buildings are missing, the land feels empty").

The player's own copy has it pre-built: meshes\\terrain\\tamriel\\objects\\tamriel.4.<x>.<y>.bto - each a 4x4-cell
block's buildings, rocks and cliffs merged (NIFs of BSSubIndexTriShapes, mostly one texture atlas) - and
meshes\\terrain\\tamriel\\trees\\tamriel.4.<x>.<y>.btt with tamriel.lst: the block's trees as billboards (each 32 bytes:
x, y, z, rotation, scale, its reference, two words; each kind in the .lst: index, width, height, its square of the
atlas tamrieltreelod.dds).

Written per cell, so the engine can leave out the cells it has in full: PACK_DIR/lod/<cx>_<cy>.skbat (bake_cells'
batches; a block's triangles go to the cell their middle is in), the trees as two crossed quads each.

    python3 lod.py <pack dir>     (or run(pack, models) from the re-export; "<pack dir> far": the far skyline only)
"""
import os
import struct
import sys
from collections import defaultdict

import numpy as np

from bake_cells import Builder, batches_file, bake_light, KIND_OPAQUE, KIND_ALPHA, MAX_BATCH_VERTICES
from extract_objects import find
from meshes import texture_pack_name
from nif import NIF

UNITS = 70.0  # (a metre)
CELL = 4096.0
WORLD = "tamriel"
OBJECTS = f"meshes\\terrain\\{WORLD}\\objects\\{WORLD}.4."
TREES = f"meshes\\terrain\\{WORLD}\\trees\\{WORLD}.4."
TREE_LIST = f"meshes\\terrain\\{WORLD}\\trees\\{WORLD}.lst"
TREE_ATLAS = f"textures\\terrain\\{WORLD}\\trees\\{WORLD}treelod.dds"
WHITE = np.full((1, 4), 255, np.uint8)


def to_engine(p):
    """Skyrim's world (x, y, z) units as the engine's (x, up, -y) metres."""
    p = np.asarray(p, np.float32)
    return np.stack([p[..., 0], p[..., 2], -p[..., 1]], -1) / UNITS


def _names(archives, prefix):
    out = set()
    for a in archives:
        out.update(p for p in a.entries if p.startswith(prefix))
    return sorted(out)


class Cells:
    """Per cell: its builders, by texture."""
    def __init__(self):
        self.cells = defaultdict(list)

    def add(self, cell, tex, kind, two_sided, pos, uv, lit, idx):
        builders = self.cells[cell]
        b = next((b for b in builders if not b.full and b.tex == tex and b.kind == kind and b.two_sided == two_sided), None)
        if b is None or b.vcount + len(pos) > MAX_BATCH_VERTICES:
            if b is not None:
                b.full = True
            b = Builder(tex, kind, two_sided)
            builders.append(b)
        b.parts.append((pos.astype(np.float32), uv.astype(np.float32), lit, np.full(len(pos), 255, np.uint8)))
        b.indices.append(idx.astype(np.uint32) + b.vcount)
        b.vcount += len(pos)


def _objects(models, cells, stats):
    for path in _names(models.mesh_archives, OBJECTS):
        if not path.endswith(".bto"):
            continue
        try:
            shapes = NIF(find(models.mesh_archives, path)).shapes()
        except (KeyError, ValueError, IndexError, struct.error):
            stats["blocks unreadable"] += 1
            continue
        stats["object blocks"] += 1
        for s in shapes:
            if not s.texture or not len(s.triangles):
                continue
            tex = texture_pack_name(s.texture)
            models._convert_texture({"texture": tex, "source": s.texture, "flags": 0})
            pos = to_engine(s.positions)
            nrm = to_engine(s.normals) * UNITS if s.normals is not None else np.tile([[0.0, 1.0, 0.0]], (len(pos), 1))
            bad = ~np.isfinite(nrm).all(1) | (np.abs(nrm).max(1) > 2.0)  # (some blocks' normals unreadable: up)
            nrm[bad] = (0.0, 1.0, 0.0)
            nrm = nrm / np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-6)
            with np.errstate(all="ignore"):  # (Apple's BLAS: spurious float32 matmul warnings, as bake_cells')
                lit = bake_light(nrm.astype(np.float32), np.repeat(WHITE, len(pos), 0), pos)
            tri = s.triangles.astype(np.int64)
            mid = s.positions[tri].mean(1)  # (Skyrim units: the cell its middle is in)
            keys = np.stack([np.floor(mid[:, 0] / CELL), np.floor(mid[:, 1] / CELL)], 1).astype(int)
            for key in {tuple(k) for k in keys}:
                mine = tri[(keys[:, 0] == key[0]) & (keys[:, 1] == key[1])]
                used, local = np.unique(mine, return_inverse=True)
                cells.add(key, tex, KIND_OPAQUE, False, pos[used], s.uvs[used], lit[used], local.reshape(-1, 3))
                stats["object triangles"] += len(mine)


def _trees(models, cells, stats):
    try:
        lst = find(models.mesh_archives, TREE_LIST)
    except KeyError:
        return
    kinds = {}
    for k in range(struct.unpack_from("<i", lst)[0]):
        idx, w, h, u0, v0, u1, v1, _ = struct.unpack_from("<i6fi", lst, 4 + k * 32)
        kinds[idx] = (w, h, u0, v0, u1, v1)
    tex = texture_pack_name(TREE_ATLAS)
    models._convert_texture({"texture": tex, "source": TREE_ATLAS, "flags": 1})
    per_cell = defaultdict(list)
    for path in _names(models.mesh_archives, TREES):
        if not path.endswith(".btt"):
            continue
        d = find(models.mesh_archives, path)
        o = 4
        for _ in range(struct.unpack_from("<i", d)[0]):
            kind, count = struct.unpack_from("<ii", d, o)
            o += 8
            for _ in range(count):
                x, y, z, rot, scale = struct.unpack_from("<5f", d, o)
                o += 32
                if kind in kinds:
                    per_cell[(int(np.floor(x / CELL)), int(np.floor(y / CELL)))].append((kind, x, y, z, rot, scale))
    for key, trees in per_cell.items():
        pos, uv, idx = [], [], []
        for kind, x, y, z, rot, scale in trees:
            w, h, u0, v0, u1, v1 = kinds[kind]
            half = w * scale * 0.5 / UNITS
            base = to_engine([x, y, z])
            top = h * scale / UNITS
            for a in (rot, rot + np.pi / 2):  # (two quads crossed: a tree from any side, nothing turned each frame)
                dx, dz = np.cos(a) * half, np.sin(a) * half
                n = len(pos)
                pos += [base + [-dx, 0, -dz], base + [dx, 0, dz], base + [dx, top, dz], base + [-dx, top, -dz]]
                uv += [[u0, v1], [u1, v1], [u1, v0], [u0, v0]]
                idx += [[n, n + 1, n + 2], [n, n + 2, n + 3]]
        pos = np.array(pos, np.float32)
        lit = np.repeat(np.array([[200, 200, 200]], np.uint8), len(pos), 0)
        for at in range(0, len(idx), MAX_BATCH_VERTICES // 4 * 2):  # (a batch's 65535 vertices: 4 for 2 triangles)
            chunk = np.array(idx[at:at + MAX_BATCH_VERTICES // 4 * 2])
            used, local = np.unique(chunk, return_inverse=True)
            cells.add(key, tex, KIND_ALPHA, True, pos[used], np.array(uv, np.float32)[used], lit[used], local.reshape(-1, 3))
        stats["trees"] += len(trees)


FAR = f"meshes\\terrain\\{WORLD}\\objects\\{WORLD}.16."
FAR_LAND = f"meshes\\terrain\\{WORLD}\\{WORLD}.16."
FAR_WATER_TEXTURE = "textures\\lod\\fxwatertile01lod.dds"
FAR_KEEP = float(os.environ.get("FAR_KEEP", "0.35"))  # (the far blocks' triangles kept: 0.15 left holes - peaks floating with their slopes gone, a tester's shots)
FAR_BLOCK = 16 * CELL  # (a far block's side, Skyrim units: the land's vertices are the block's own, from its corner)


def _far_normals(s, pos):
    nrm = to_engine(s.normals) * UNITS if s.normals is not None else np.tile([[0.0, 1.0, 0.0]], (len(pos), 1))
    bad = ~np.isfinite(nrm).all(1) | (np.abs(nrm).max(1) > 2.0)
    nrm[bad] = (0.0, 1.0, 0.0)
    return (nrm / np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-6)).astype(np.float32)


def _far_shape(models, builders, s, pos, tex, keep, stats):
    idx = s.triangles.astype(np.uint32).reshape(-1)
    if keep < 1.0 and len(idx) // 3 >= 64:
        import meshoptimizer
        dst = np.zeros_like(idx)
        n = meshoptimizer.simplify(dst, idx, np.ascontiguousarray(pos, np.float32),
                                   target_index_count=max(3, int(len(idx) * keep) // 3 * 3), target_error=0.01)
        if n > 0:
            idx = dst[:n]
    used, local = np.unique(idx, return_inverse=True)
    nrm = _far_normals(s, pos)[used]
    with np.errstate(all="ignore"):
        lit = bake_light(nrm, np.repeat(WHITE, len(used), 0), pos[used])
    uv = s.uvs[used] if s.uvs is not None else np.zeros((len(used), 2), np.float32)
    builders.add(0, tex, KIND_OPAQUE, False, pos[used], uv, lit, local.reshape(-1, 3))
    stats["far triangles"] += len(idx) // 3


def _far(models, out, stats):
    """The coarsest blocks (16x16 cells) as the engine's backdrop past the fog: PACK_DIR/lod/far_<x>_<y>.skbat, each
    block whole - Skyrim's far land (tamriel.16.<x>.<y>.btr: its ground, its texture, its lakes and sea) with the
    block's mountains, ruins and the Throat of the World on it (objects\\tamriel.16.<x>.<y>.bto, simplified). Without
    the land the peaks stood in the sky (a tester's "floating chunks")."""
    blocks = defaultdict(lambda: [None, None])
    for path in _names(models.mesh_archives, FAR_LAND):
        if path.endswith(".btr") and path.count("\\") == FAR_LAND.count("\\"):
            bx, by = path.rsplit("\\", 1)[-1].split(".")[2:4]
            blocks[(int(bx), int(by))][0] = path
    for path in _names(models.mesh_archives, FAR):
        if path.endswith(".bto"):
            bx, by = path.rsplit("\\", 1)[-1].split(".")[2:4]
            blocks[(int(bx), int(by))][1] = path
    models._convert_texture({"texture": texture_pack_name(TREE_ATLAS), "source": TREE_ATLAS, "flags": 1})  # (its size: texture_budget)
    water = texture_pack_name(FAR_WATER_TEXTURE)
    models._convert_texture({"texture": water, "source": FAR_WATER_TEXTURE, "flags": 0})
    for (bx, by), (land, objects) in sorted(blocks.items()):
        builders = Cells()
        if land:
            try:
                shapes = NIF(find(models.mesh_archives, land)).shapes()
            except (KeyError, ValueError, IndexError, struct.error):
                shapes = []
            origin = np.array([bx * CELL, by * CELL, 0.0], np.float32)
            for s in shapes:
                if not len(s.triangles):
                    continue
                pos = to_engine(s.positions + origin)
                if s.texture:
                    tex = texture_pack_name(s.texture)
                    models._convert_texture({"texture": tex, "source": s.texture, "flags": 0})
                    _far_shape(models, builders, s, pos, tex, 1.0, stats)
                    stats["far land blocks"] += 1
                else:  # (its lakes and the sea: the water's own distant texture, one colour)
                    s.uvs = None
                    _far_shape(models, builders, s, pos, water, 1.0, stats)
        if objects:
            try:
                shapes = NIF(find(models.mesh_archives, objects)).shapes()
            except (KeyError, ValueError, IndexError, struct.error):
                shapes = []
            for s in shapes:
                if not s.texture or not len(s.triangles):
                    continue
                tex = texture_pack_name(s.texture)
                models._convert_texture({"texture": tex, "source": s.texture, "flags": 0})
                _far_shape(models, builders, s, to_engine(s.positions), tex, FAR_KEEP, stats)
        if builders.cells:
            with open(os.path.join(out, f"far_{bx}_{by}.skbat"), "wb") as f:
                f.write(batches_file(builders.cells[0]))
            stats["far blocks"] += 1


def run(pack, models):
    stats = defaultdict(int)
    cells = Cells()
    _objects(models, cells, stats)
    _trees(models, cells, stats)
    out = os.path.join(pack, "lod")
    os.makedirs(out, exist_ok=True)
    for name in os.listdir(out):
        os.remove(os.path.join(out, name))
    for (cx, cy), builders in cells.cells.items():
        with open(os.path.join(out, f"{cx}_{cy}.skbat"), "wb") as f:
            f.write(batches_file(builders))
    _far(models, out, stats)
    stats["cells"] = len(cells.cells)
    print("lod:", dict(stats))


if __name__ == "__main__":
    import extract_objects as E
    m = E.ModelConverter(sys.argv[1])
    m.resume()
    if sys.argv[2:] == ["far"]:  # (the far skyline alone: python3 lod.py <pack> far)
        out, stats = os.path.join(sys.argv[1], "lod"), defaultdict(int)
        for name in os.listdir(out):
            if name.startswith("far_"):
                os.remove(os.path.join(out, name))
        _far(m, out, stats)
        print("lod far:", dict(stats))
    else:
        run(sys.argv[1], m)
