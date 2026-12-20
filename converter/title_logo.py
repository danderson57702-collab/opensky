"""Skyrim's title page, from the user's own files: the dragon emblem of its main menu
(meshes\\interface\\logo\\logo.nif, textured with interface\\objects\\logo02_d/_n) rendered here,
once, the way the main menu lights it - a silver emblem on black - and the menu's drifting fog
(meshes\\interface\\intmenufogparticles.nif's texture: effects\\fxsteamthinanim.dds).

The emblem is drawn ahead of time rather than in the game: its look comes from its normal map
and a metal's shine, which the Vita's shaders here don't do (and there's no new shader on the
native build). A picture of it, made from the user's own model and textures, is all the title needs.

PACK_DIR/ui/title_logo.sktex   the emblem, RGBA (DXT5), 256 x 512
PACK_DIR/ui/title_fog.sktex    the fog's frames, 4 x 4 of 128 px, RGBA (DXT5)
"""
import io
import warnings
import os
import sys

import numpy as np
from PIL import Image

from bsa import BSA
from nif import NIF
import textures

LOGO = "meshes\\interface\\logo\\logo.nif"
FOG = "meshes\\interface\\intmenufogparticles.nif"
SIZE = (256, 512)   # the picture, width x height
SUPER = 4           # drawn this many times larger, then shrunk (smooth edges)


def _find(data_dir, path):
    for name in sorted(os.listdir(data_dir)):
        if not name.lower().endswith(".bsa"):
            continue
        try:
            b = BSA(os.path.join(data_dir, name))
            if path.lower() in b.entries:
                return b.read(path.lower())
        except (OSError, KeyError, ValueError):
            continue
    return None


def _image(data_dir, path):
    raw = _find(data_dir, path)
    if raw is None:
        return None
    img = Image.open(io.BytesIO(raw))
    img.load()
    return np.asarray(img.convert("RGBA"), dtype=np.float32) / 255.0


def _tangents(P, UV, N, T):
    """Per-vertex tangent frames from the UVs (the model keeps none we read)."""
    t = np.zeros_like(P)
    b = np.zeros_like(P)
    p0, p1, p2 = P[T[:, 0]], P[T[:, 1]], P[T[:, 2]]
    u0, u1, u2 = UV[T[:, 0]], UV[T[:, 1]], UV[T[:, 2]]
    e1, e2 = p1 - p0, p2 - p0
    d1, d2 = u1 - u0, u2 - u0
    r = d1[:, 0] * d2[:, 1] - d2[:, 0] * d1[:, 1]
    r = np.where(np.abs(r) < 1e-12, 1e-12, r)
    ft = (e1 * d2[:, 1:2] - e2 * d1[:, 1:2]) / r[:, None]
    fb = (e2 * d1[:, 0:1] - e1 * d2[:, 0:1]) / r[:, None]
    for k in range(3):
        np.add.at(t, T[:, k], ft)
        np.add.at(b, T[:, k], fb)
    t -= N * np.sum(N * t, axis=1, keepdims=True)
    t /= np.maximum(np.linalg.norm(t, axis=1, keepdims=True), 1e-9)
    hand = np.sign(np.sum(np.cross(N, t) * b, axis=1, keepdims=True))
    hand[hand == 0] = 1.0
    return t, np.cross(N, t) * hand


def _sample(tex, uv):
    h, w = tex.shape[:2]
    x = np.clip((uv[:, 0] % 1.0) * w - 0.5, 0, w - 1.001)
    y = np.clip((uv[:, 1] % 1.0) * h - 0.5, 0, h - 1.001)
    x0, y0 = x.astype(int), y.astype(int)
    fx, fy = (x - x0)[:, None], (y - y0)[:, None]
    a = tex[y0, x0] * (1 - fx) + tex[y0, x0 + 1] * fx
    c = tex[y0 + 1, x0] * (1 - fx) + tex[y0 + 1, x0 + 1] * fx
    return a * (1 - fy) + c * fy


def render_logo(data_dir):
    warnings.filterwarnings("ignore", category=RuntimeWarning)  # (numpy's matmul on macOS warns falsely)
    raw = _find(data_dir, LOGO)
    if raw is None:
        return None
    nif = NIF(raw)
    shapes = nif.shapes()
    if not shapes:
        return None
    s = shapes[0]
    diffuse = _image(data_dir, s.texture)
    normal = _image(data_dir, s.texture.replace("_d.dds", "_n.dds"))
    if diffuse is None:
        return None
    P = s.positions.astype(np.float64)
    T = s.triangles.astype(np.int64)
    UV = s.uvs.astype(np.float64)
    N = s.normals.astype(np.float64)
    N /= np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-9)
    tan, bit = _tangents(P, UV, N, T)

    # Seen from the front (-y), x to the right, z up; fitted to the picture with a small margin
    W, H = SIZE[0] * SUPER, SIZE[1] * SUPER
    lo, hi = P.min(0), P.max(0)
    span = max((hi[0] - lo[0]) / W, (hi[2] - lo[2]) / H) * 1.04
    cx, cz = (lo[0] + hi[0]) * 0.5, (lo[2] + hi[2]) * 0.5
    sx = (P[:, 0] - cx) / span + W * 0.5
    sy = (cz - P[:, 2]) / span + H * 0.5
    depth = np.full((H, W), np.inf)
    tri_at = np.full((H, W), -1, dtype=np.int64)
    bary = np.zeros((H, W, 3))
    for i, (a, b, c) in enumerate(T):
        xs, ys = sx[[a, b, c]], sy[[a, b, c]]
        x0, x1 = max(int(np.floor(xs.min())), 0), min(int(np.ceil(xs.max())), W - 1)
        y0, y1 = max(int(np.floor(ys.min())), 0), min(int(np.ceil(ys.max())), H - 1)
        if x0 > x1 or y0 > y1:
            continue
        gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
        d = (ys[1] - ys[2]) * (xs[0] - xs[2]) + (xs[2] - xs[1]) * (ys[0] - ys[2])
        if abs(d) < 1e-12:
            continue
        w0 = ((ys[1] - ys[2]) * (gx - xs[2]) + (xs[2] - xs[1]) * (gy - ys[2])) / d
        w1 = ((ys[2] - ys[0]) * (gx - xs[2]) + (xs[0] - xs[2]) * (gy - ys[2])) / d
        w2 = 1 - w0 - w1
        inside = (w0 >= -1e-6) & (w1 >= -1e-6) & (w2 >= -1e-6)
        z = w0 * P[a, 1] + w1 * P[b, 1] + w2 * P[c, 1]
        win = inside & (z < depth[y0:y1 + 1, x0:x1 + 1])
        if not win.any():
            continue
        depth[y0:y1 + 1, x0:x1 + 1][win] = z[win]
        tri_at[y0:y1 + 1, x0:x1 + 1][win] = i
        bary[y0:y1 + 1, x0:x1 + 1][win] = np.stack([w0, w1, w2], -1)[win]

    hit = tri_at >= 0
    ti = T[tri_at[hit]]
    w = bary[hit][:, :, None]
    lerp = lambda A: np.sum(A[ti] * w, axis=1)
    uv = lerp(UV)
    n = lerp(N)
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
    t, bt = lerp(tan), lerp(bit)
    base = _sample(diffuse, uv)[:, :3]
    spec_mask = np.ones(len(uv))
    if normal is not None:
        nm = _sample(normal, uv)
        tn = nm[:, :3] * 2.0 - 1.0
        n = t * tn[:, 0:1] + bt * tn[:, 1:2] + n * tn[:, 2:3]
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
        spec_mask = nm[:, 3]
    if n[:, 1].mean() > 0:  # (normals facing away from the viewer: the model's other side)
        n = -n
    # Lit as the main menu shows it: a cool silver from a key light up and to the left, a soft fill,
    # and a metal's sheen (what the room around it would show in it: light above, dark below)
    view = np.array([0.0, -1.0, 0.0])
    key = np.array([-0.35, -0.85, 0.4]); key /= np.linalg.norm(key)
    fill = np.array([0.6, -0.6, -0.3]); fill /= np.linalg.norm(fill)
    ndl = np.clip(n @ key, 0, 1)[:, None]
    ndf = np.clip(n @ fill, 0, 1)[:, None]
    h = key - view; h /= np.linalg.norm(h)
    spec = np.clip(n @ h, 0, 1) ** 40 * spec_mask
    refl = view - 2.0 * (n @ view)[:, None] * n
    sheen = np.clip(0.5 + 0.5 * refl[:, 2], 0, 1) ** 1.5
    lum = base.mean(axis=1, keepdims=True)
    silver = np.array([0.86, 0.88, 0.92])
    col = base * (0.45 + 1.6 * ndl + 0.5 * ndf) + silver * (sheen[:, None] * (0.35 + 1.2 * lum)) * 0.6 \
        + silver * spec[:, None] * 1.2
    col = 1.0 - np.exp(-col * 1.6)  # (bright parts roll off, as a camera's would)
    img = np.zeros((H, W, 4))
    img[hit, :3] = col
    img[hit, 3] = 1.0
    out = Image.fromarray((np.clip(img, 0, 1) * 255).astype(np.uint8))
    return out.resize(SIZE, Image.LANCZOS)


def _fog_texture(data_dir):
    raw = _find(data_dir, FOG)
    if raw is None:
        return None
    import re
    m = re.search(rb"textures\\[\w\\]+\.dds", raw, re.IGNORECASE)
    if not m:
        return None
    return _find(data_dir, m.group(0).decode().lower())


def export(data_dir, pack):
    out = os.path.join(pack, "ui")
    os.makedirs(out, exist_ok=True)
    logo = render_logo(data_dir)
    if logo is None:
        print("title logo: not in the user's files")
    else:
        sktex, _ = textures._encode_sktex(logo, max(SIZE), True)
        with open(os.path.join(out, "title_logo.sktex"), "wb") as f:
            f.write(sktex)
        print(f"title logo: {SIZE[0]} x {SIZE[1]}")
    fog = _fog_texture(data_dir)
    if fog is None:
        print("title fog: not in the user's files")
    else:
        # (its 8 x 8 frames of drifting steam: every fourth kept, 4 x 4 at 128 px each)
        src = Image.open(io.BytesIO(fog))
        src.load()
        src = src.convert("RGBA")
        cell = src.width // 8
        sheet = Image.new("RGBA", (512, 512))
        for k in range(16):
            f = k * 4
            frame = src.crop(((f % 8) * cell, (f // 8) * cell, (f % 8 + 1) * cell, (f // 8 + 1) * cell))
            sheet.paste(frame.resize((128, 128), Image.LANCZOS), ((k % 4) * 128, (k // 4) * 128))
        sktex, _ = textures._encode_sktex(sheet, 512, True)
        with open(os.path.join(out, "title_fog.sktex"), "wb") as f:
            f.write(sktex)
        print("title fog: the menu's steam")
    return logo is not None


if __name__ == "__main__":
    from extract_textures import SKYRIM_DATA
    if len(sys.argv) > 2 and sys.argv[1] == "--preview":
        render_logo(SKYRIM_DATA).save(sys.argv[2])
    else:
        export(SKYRIM_DATA, sys.argv[1])
