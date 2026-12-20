#!/usr/bin/env python3
"""Builds the native renderer test's data (tools/gxmtest) from the game's area dumps.

    python3 tools/gxmtest_prep.py <pack dir> <out file> <area_0.bin> [area_1.bin ...]

The dumps come from the game's autotest "drawlist" (engine/src/objects.c objects_dump_area: everything loaded round
the player - object batches at every detail level, Skyrim's distant blocks, the land - as the GPU had it, and the
camera, atmosphere and sky). Several dumps (taken at different spots) are merged, what they share kept once. The
first dump's camera is where the test starts.

The output is ONE file laid out as the GPU reads it - textures swizzled with their mips, vertices and indices as they
are, the land's coarser grids made here as the game makes them (terrain.c compact_vbo) - so the test reads it in one
go into GPU memory and draws from it in place: no parsing, no conversion and no swizzling on the Vita.

Layout (little-endian):
  0    "OGXT", u32 version (2), u32 textures, u32 objects, u32 land cells, u32 data offset, u32 data size,
       u32 where the geometry starts in the data (every texture before it)
  32   the first dump's HEAD record as it is (objects.c DumpHead, 392 bytes)
  448  the land's index lists - full, mid, far: u32 offset, u32 count each; u32 the detail texture
  512  textures, 16 bytes each:  u32 offset, u32 size, u16 width, u16 height, u8 format (1 DXT1, 5 DXT5), u8 mips,
                                 u8 clamp, u8 0
       objects, 96 bytes each:   u32 texture, u8 kind, two-sided, flow, size group, u8 level, distant, 0, 0,
                                 i32 cell x, y, f32 lo[3], hi[3] (world bounds), pos[4], uv[3],
                                 u32 vertex offset, vertices, index offset, indices, u32 0 x2
       land cells, 48 bytes each: i32 x, y, f32 water, y min, y max, u32 texture, u32 vertex offsets (full, mid,
                                 far), u32 0 x3
  data (4096-aligned): every block 128-byte aligned
"""
import hashlib
import os
import struct
import sys

import numpy as np

HEAD_SIZE = 392
BATCH_HEAD = 140
TERR_HEAD = 88
GRID = 33
TERRAIN_VERTEX = 32
LOD_STEP, FAR_STEP = 4, 8


def twiddle(n_units, tile):
    """vitaGL's swizzle walk along one axis (utils/texture_swizzler.cpp, SwizzleTexData1x1): x in the odd
    bits, y in the even ones, within a square of side `tile`; past it the shared high bits count on."""
    above = (~((tile * tile) - 1)) & 0xFFFFFFFF
    xm, ym = 0xAAAAAAAA | above, 0x55555555 | above
    xs, ys = [0], [0]
    for _ in range(n_units - 1):
        xs.append(((xs[-1] - xm) & 0xFFFFFFFF) & xm)
        ys.append(((ys[-1] - ym) & 0xFFFFFFFF) & ym)
    return np.array(xs, np.int64), np.array(ys, np.int64)


def swizzle_dxt(level, w, h, block):
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    src = np.frombuffer(level, np.uint8)[:bw * bh * block].reshape(bh, bw, block)
    tile = min(bw, bh)
    xs, _ = twiddle(bw, tile)
    _, ys = twiddle(bh, tile)
    dst_index = (xs[None, :] + ys[:, None]).reshape(-1)
    out = np.zeros((bw * bh, block), np.uint8)
    out[dst_index] = src.reshape(-1, block)
    return out.tobytes()


def texture(path, cap):
    """An .sktex, swizzled; its levels larger than `cap` (the game's texture cap; 0 none) left out as the game does."""
    d = open(path, "rb").read()
    magic, ver, fmt, w, h, mips, _ = struct.unpack_from("<4sHHHHHH", d, 0)
    assert magic == b"SKTX" and fmt in (1, 5), path
    block = 8 if fmt == 1 else 16
    o, out, lw, lh, n, top = 16, b"", w, h, 0, None
    for level in range(mips):
        size = struct.unpack_from("<I", d, o)[0]
        if not cap or max(lw, lh) <= cap or (top is None and level == mips - 1):
            if top is None:
                top = (lw, lh)
            out += swizzle_dxt(d[o + 4:o + 4 + size], lw, lh, block)
            n += 1
        o += 4 + size
        lw, lh = max(1, lw // 2), max(1, lh // 2)
    return fmt, top[0], top[1], n, out


def read_dump(path):
    d = open(path, "rb").read()
    o, head, batches, land = 0, None, [], []
    while o + 8 <= len(d):
        tag, size = struct.unpack_from("<4sI", d, o)
        if size < 8 or o + size > len(d):
            print(f"  {path}: cut short at {o} ({tag})")
            break
        if tag == b"HEAD":
            head = d[o:o + HEAD_SIZE]
        elif tag == b"OBJB":
            kind, two, flow, group, level, lod = struct.unpack_from("<6B", d, o + 8)
            cx, cy = struct.unpack_from("<2i", d, o + 16)
            pos = struct.unpack_from("<4f", d, o + 40)
            uv = struct.unpack_from("<3f", d, o + 56)
            vc, ic = struct.unpack_from("<2I", d, o + 68)
            tex = d[o + 76:o + 140].split(b"\0")[0].decode("ascii", "replace")
            v0 = o + BATCH_HEAD
            verts, idx = d[v0:v0 + vc * 16], d[v0 + vc * 16:v0 + vc * 16 + ic * 2]
            batches.append(dict(kind=kind, two=two, flow=flow, group=group, level=level, lod=lod, cx=cx, cy=cy,
                                pos=pos, uv=uv, vc=vc, ic=ic, tex=tex, verts=verts, idx=idx))
        elif tag == b"TERR":
            cx, cy = struct.unpack_from("<2i", d, o + 8)
            water, = struct.unpack_from("<f", d, o + 16)
            vc, = struct.unpack_from("<I", d, o + 20)
            tex = d[o + 24:o + 88].split(b"\0")[0].decode("ascii", "replace")
            land.append(dict(cx=cx, cy=cy, water=water, tex=tex,
                             verts=d[o + TERR_HEAD:o + TERR_HEAD + vc * TERRAIN_VERTEX]))
        o += size
    return head, batches, land


def batch_bounds(b, fine_units):
    """World bounds of a batch's vertices (the shader's sums: (xyz * 32 + fine) * pos.w / FINE + pos.xyz)."""
    v = np.frombuffer(b["verts"], np.int16).reshape(-1, 8)
    q = v[:, :3].astype(np.float64) * 32.0
    f = v[:, 3].astype(np.int64) & 0x7FFF
    q[:, 0] += f >> 10
    q[:, 1] += (f >> 5) & 31
    q[:, 2] += f & 31
    w = q * (b["pos"][3] / fine_units) + np.array(b["pos"][:3])
    return w.min(0).tolist(), w.max(0).tolist()


def compact(full, step):
    """terrain.c compact_vbo: every step-th vertex of the grid, then of its four skirts."""
    v = np.frombuffer(full, np.uint8).reshape(-1, TERRAIN_VERTEX)
    g = (GRID - 1) // step + 1
    rows = [v[(j * step) * GRID + i * step] for j in range(g) for i in range(g)]
    rows += [v[GRID * GRID + e * GRID + k * step] for e in range(4) for k in range(g)]
    return np.stack(rows).tobytes()


def index_list(g):
    """terrain.c build_index_list: the grid (diagonal v00-v11), then the skirts, both faces."""
    V = lambda i, j: j * g + i
    S = lambda e, k: g * g + e * g + k
    idx = []
    for j in range(g - 1):
        for i in range(g - 1):
            idx += [V(i, j), V(i + 1, j), V(i + 1, j + 1), V(i, j), V(i + 1, j + 1), V(i, j + 1)]
    for e in range(4):
        for k in range(g - 1):
            a = V(k, 0) if e == 0 else V(k, g - 1) if e == 1 else V(0, k) if e == 2 else V(g - 1, k)
            b = V(k + 1, 0) if e == 0 else V(k + 1, g - 1) if e == 1 else V(0, k + 1) if e == 2 else V(g - 1, k + 1)
            sa, sb = S(e, k), S(e, k + 1)
            idx += [a, b, sb, a, sb, sa, a, sb, b, a, sa, sb]
    return struct.pack(f"<{len(idx)}H", *idx), len(idx)


def main():
    pack, out_path, dumps = sys.argv[1], sys.argv[2], sys.argv[3:]
    head, seen, batches, land = None, set(), [], {}
    for path in dumps:
        h, bs, ls = read_dump(path)
        head = head or h
        new = 0
        for b in bs:
            key = (b["kind"], b["two"], b["flow"], b["group"], b["level"], b["lod"], b["cx"], b["cy"], b["pos"],
                   b["uv"], b["tex"], hashlib.sha1(b["verts"] + b["idx"]).digest())
            if key not in seen:
                seen.add(key)
                batches.append(b)
                new += 1
        for t in ls:
            land.setdefault((t["cx"], t["cy"]), t)
        print(f"{path}: {len(bs)} batches ({new} new), {len(ls)} land cells")
    assert head, "no HEAD record"
    fine_units, = struct.unpack_from("<f", head, 300)
    tex_cap, = struct.unpack_from("<i", head, 344)
    world = head[360:392].split(b"\0")[0].decode()

    blob = bytearray()

    def put(data):
        blob.extend(b"\0" * (-len(blob) % 128))
        at = len(blob)
        blob.extend(data)
        return at

    tex_ids, texs = {}, []

    def tex_id(rel, cap, clamp):
        if rel not in tex_ids:
            path = os.path.join(pack, rel + ".sktex")
            if not os.path.exists(path):
                tex_ids[rel] = None
                print(f"  missing texture {rel}")
            else:
                fmt, w, h, n, data = texture(path, cap)
                tex_ids[rel] = len(texs)
                texs.append((put(data), len(data), w, h, fmt, n, clamp))
        return tex_ids[rel]

    # Objects: by distant / kind / sides, then texture (fewer state changes; the GPU's work the same)
    batches.sort(key=lambda b: (b["lod"], b["kind"], b["two"], b["tex"]))
    # Every texture first, the geometry after (the test keeps the textures in video memory if all of it won't fit)
    for b in batches:
        if b["tex"]:
            tex_id("textures/" + b["tex"], tex_cap, 0)
    for _, t in sorted(land.items()):
        tex_id(t["tex"], 0, 1)
    detail = tex_id("textures/terrain_detail", 0, 0)
    blob.extend(b"\0" * (-len(blob) % 4096))
    geometry_at = len(blob)
    objs, tris, skipped = [], 0, 0
    for b in batches:
        t = tex_id("textures/" + b["tex"], tex_cap, 0) if b["tex"] else None
        if t is None:
            skipped += 1
            continue
        lo, hi = batch_bounds(b, fine_units)
        objs.append(struct.pack("<I8B2i6f4f3f4I8x", t, b["kind"], b["two"], b["flow"], b["group"], b["level"],
                                b["lod"], 0, 0, b["cx"], b["cy"], *lo, *hi, *b["pos"], *b["uv"], put(b["verts"]),
                                b["vc"], put(b["idx"]), b["ic"]))
        tris += b["ic"] // 3
    cells = []
    for (cx, cy), t in sorted(land.items()):
        ys = np.frombuffer(t["verts"], np.float32).reshape(-1, 8)[:, 1]
        tid = tex_id(t["tex"], 0, 1)
        cells.append(struct.pack("<2i3f4I12x", cx, cy, t["water"], float(ys.min()), float(ys.max()),
                                 0xFFFFFFFF if tid is None else tid, put(t["verts"]),
                                 put(compact(t["verts"], LOD_STEP)), put(compact(t["verts"], FAR_STEP))))
    lists = []
    for g in (GRID, (GRID - 1) // LOD_STEP + 1, (GRID - 1) // FAR_STEP + 1):
        data, n = index_list(g)
        lists += [put(data), n]

    tables = b"".join(struct.pack("<IIHHBBBx", *t) for t in texs) + b"".join(objs) + b"".join(cells)
    data_off = (512 + len(tables) + 4095) // 4096 * 4096
    out = bytearray(512)
    struct.pack_into("<4s7I", out, 0, b"OGXT", 2, len(texs), len(objs), len(cells), data_off, len(blob), geometry_at)
    out[32:32 + HEAD_SIZE] = head
    struct.pack_into("<7I", out, 448, *lists, 0xFFFFFFFF if detail is None else detail)
    out += tables
    out += b"\0" * (data_off - len(out))
    with open(out_path, "wb") as f:
        f.write(bytes(out) + bytes(blob))
    cam = struct.unpack_from("<3f", head, 8)
    print(f"{world}: {len(objs)} object batches ({tris} triangles; {skipped} without a texture left out), "
          f"{len(cells)} land cells, {len(texs)} textures; {len(blob) / 1048576:.1f} MB of GPU data "
          f"({geometry_at / 1048576:.1f} MB of it textures); "
          f"start {cam[0]:.1f} {cam[1]:.1f} {cam[2]:.1f}; texture cap {tex_cap or 'none'}")


if __name__ == "__main__":
    main()
