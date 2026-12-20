"""Skyrim's magic effect models (fx_nif.EffectNif) baked for the engine: PACK_DIR/magicfx/<name>.skfx,
played by engine/src/fxmodel.c. The effects' textures are baked with their colour gradients
(Skyrim's "greyscale to palette": a grey texture coloured through a gradient) into
PACK_DIR/magicfx/<texture>.sktex.

Everything is in the engine's space (metres, Y up). Each effect's animations (its controller
sequences) are sampled at FPS frames a second, so the engine only blends between frames.

.skfx (little-endian), version 1:
  "SKFX" u16 version, u16 textures, u16 parts, u16 sequences, f32 radius (m)
  textures x { u8 n, char name[n] }                    (n 0: plain white)
  parts x {
    u8 kind (0 mesh, 1 emitter), u8 blend (0 added, 1 blended over), u8 billboard (0 none,
    1 faces you turning about the up axis, 2 faces you), u8 flags (1 falloff, 2 world-space
    particles, 4 double sided), u16 texture (0xffff none), u16 pad
    f32 base_rgba[4], f32 base_scale, f32 uv_offset[2], f32 uv_scale[2], f32 falloff[4]
    mesh:    u16 verts, u16 tris, verts x {f32 pos[3]; f32 uv[2]; s8 n[3]; u8 pad; u8 rgba[4]},
             u16 indices[tris * 3] padded to 4 bytes
    emitter: u16 count, u16 rects, f32 params[count] (EMITTER_FIELDS), rects x f32[u0, v0, u1, v1]
  }
  sequences x {
    u8 n, char name[n], u8 cycle (0 loop, 2 once), u8 pad, f32 duration, u16 frames, u16 keys
    keys x { f32 time, u8 n, char name[n] }
    parts x {
      u16 tracks (TRACK_* bits: animated ones are stored a frame each, the rest once)
      matrix (12 f32: 3 x 3 then the position), billboarded parts a second (local) one,
      visible (u8), alpha (f32), colour (3 f32), emissive scale (f32), uv offset (2 f32),
      uv scale (2 f32), birth rate (f32), emitting (u8): each once or a frame each, in that order
    }
  }
"""
import math
import os
import re
import struct

import warnings

import numpy as np

import fx_nif

warnings.filterwarnings("ignore", category=RuntimeWarning)  # (numpy's matmul on macOS warns falsely)

FPS = 30.0
UNITS = 70.0
C = np.array([[1.0, 0, 0], [0, 0, 1.0], [0, -1.0, 0]])  # Skyrim (x, y, z) -> engine (x, z, -y)

TRACK_MATRIX, TRACK_LOCAL, TRACK_VIS, TRACK_ALPHA, TRACK_COLOR, TRACK_SCALE, TRACK_UVOFF, TRACK_UVSCALE, \
    TRACK_BIRTH, TRACK_ACTIVE = (1 << k for k in range(10))

EMITTER_FIELDS = [
    "shape", "dim0", "dim1", "dim2",               # 0 box, 1 sphere, 2 cylinder, 3 mesh (a sphere about it)
    "speed", "speed_var", "decl", "decl_var", "planar", "planar_var",
    "r", "g", "b", "a",                             # initial colour
    "radius", "radius_var", "life", "life_var",
    "birth",                                       # a second (when no sequence says)
    "fade_in", "fade_out", "c1_end", "c2_start", "c2_end", "c3_start",
    "c1r", "c1g", "c1b", "c1a", "c2r", "c2g", "c2b", "c2a", "c3r", "c3g", "c3b", "c3a", "has_colors",
] + [f"scale{k}" for k in range(16)] + [
    "grav_x", "grav_y", "grav_z", "grav_strength", "grav_decay", "grav_spherical", "turbulence", "turb_scale",
    "gpos_x", "gpos_y", "gpos_z",                   # a spherical gravity's centre
    "drag", "rot_speed", "rot_speed_var", "rot_angle", "rot_angle_var", "rot_random_sign",
    "sub_start", "sub_end", "sub_loop", "sub_frames", "sub_fudge",
    "spawn_children",                               # (unused yet)
]
EMITTER_FLOATS = len(EMITTER_FIELDS)

ADD, OVER = 0, 1


# --- maths ---------------------------------------------------------------------------------------
def _quat(q):
    w, x, y, z = q
    n = math.sqrt(w * w + x * x + y * y + z * z) or 1.0
    w, x, y, z = w / n, x / n, y / n, z / n
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
                     [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
                     [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]])


def _slerp(a, b, f):
    a, b = np.array(a, float), np.array(b, float)
    d = float(np.dot(a, b))
    if d < 0:
        b, d = -b, -d
    if d > 0.9995:
        q = a + (b - a) * f
    else:
        th = math.acos(min(1.0, d))
        q = (math.sin((1 - f) * th) * a + math.sin(f * th) * b) / math.sin(th)
    return q / (np.linalg.norm(q) or 1.0)


def _euler(x, y, z):
    cx, sx, cy, sy, cz, sz = math.cos(x), math.sin(x), math.cos(y), math.sin(y), math.cos(z), math.sin(z)
    rx = np.array([[1, 0, 0], [0, cx, -sx], [0, sx, cx]])
    ry = np.array([[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]])
    rz = np.array([[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]])
    return rz @ ry @ rx


def _sample(keys, t, interp=1, lerp=None):
    """A key group at time t (clamped at its ends); step keys (interp 5) hold their value."""
    if not keys:
        return None
    if t <= keys[0][0]:
        return keys[0][1]
    if t >= keys[-1][0]:
        return keys[-1][1]
    for k in range(len(keys) - 1):
        t0, v0 = keys[k]
        t1, v1 = keys[k + 1]
        if t0 <= t <= t1:
            if interp == 5 or t1 <= t0:
                return v0
            f = (t - t0) / (t1 - t0)
            if lerp:
                return lerp(v0, v1, f)
            if isinstance(v0, tuple):
                return tuple(a + (b - a) * f for a, b in zip(v0, v1))
            return v0 + (v1 - v0) * f
    return keys[-1][1]


def _valid(v):
    return v is not None and abs(v) < 1e30


def _mat(rot, t, s):
    m = np.eye(4)
    m[:3, :3] = np.asarray(rot, float).reshape(3, 3) * s
    m[:3, 3] = t
    return m


# --- the effect ----------------------------------------------------------------------------------
class Baker:
    def __init__(self, nif, name):
        self.nif, self.name = nif, name
        B = nif.blocks
        self.B = B
        self.parent = {}
        for i, b in enumerate(B):
            for c in (b or {}).get("children", []):
                if c >= 0:
                    self.parent[c] = i
        self.by_name = {}
        for i, b in enumerate(B):
            if b and b.get("name") and "t" in b:
                self.by_name.setdefault(b["name"], i)

    def chain(self, idx, stop=None):
        out = []
        while idx is not None and idx >= 0 and idx != stop:
            out.append(idx)
            idx = self.parent.get(idx)
        return out[::-1]

    def billboard_of(self, idx):
        p = self.parent.get(idx)
        while p is not None:
            b = self.B[p]
            if b and b["type"] == "NiBillboardNode":
                return p
            p = self.parent.get(p)
        return None

    # A node's local transform at time t in a sequence (its own, or the sequence's track)
    def local(self, idx, seq, t):
        b = self.B[idx]
        rot, tr, sc = np.array(b["rot"]).reshape(3, 3), np.array(b["t"]), b["scale"]
        tracks = seq.get("xf", {}).get(b.get("name")) if seq else None
        if tracks:
            ib = tracks
            if _valid(ib["t"][0]):
                tr = np.array(ib["t"])
            if _valid(ib["q"][0]):
                rot = _quat(ib["q"])
            if _valid(ib["scale"]):
                sc = ib["scale"]
            d = self.B[ib["data"]] if ib["data"] >= 0 else None
            if d:
                if d["rot"]:
                    rot = _quat(_sample(d["rot"], t, lerp=_slerp))
                elif d["xyz"] and any(d["xyz"]):
                    ang = [(_sample(k, t) if k else 0.0) for k in d["xyz"]]
                    rot = _euler(*ang)
                if d["trans"]:
                    tr = np.array(_sample(d["trans"], t))
                if d["scale"]:
                    sc = _sample(d["scale"], t)
        return _mat(rot, tr, sc)

    def world(self, idx, seq, t, stop=None):
        m = np.eye(4)
        for k in self.chain(idx, stop):
            m = m @ self.local(k, seq, t)
        return m

    def visible(self, idx, seq, t):
        for k in self.chain(idx):
            b = self.B[k]
            if b.get("flags", 0) & 1:  # (hidden)
                return 0
            vt = seq.get("vis", {}).get(b.get("name")) if seq else None
            if vt is not None:
                ib = self.B[vt]
                d = self.B[ib["data"]] if ib.get("data", -1) >= 0 else None
                v = _sample(d["keys"], t, 5) if d and d["keys"] else ib["value"]
                if not v:
                    return 0
        return 1


def _billboard_local(m, mode):
    """A part's place under a billboard node, for the engine's facing frame (x right, y up, z to
    the camera). Gamebryo's billboards are already that frame (their parts are flat in z, tall in
    y); Bethesda's mode 5 turns about z, up, like the rest of Skyrim's space."""
    if mode == 5:
        return _engine_matrix(m)
    r = m[:3, :3] @ C.T
    t = m[:3, 3] / UNITS
    return list(r.reshape(-1)) + list(t)


def _engine_matrix(m):
    r = C @ m[:3, :3] @ C.T
    t = C @ m[:3, 3] / UNITS
    return list(r.reshape(-1)) + list(t)


def _float_track(B, interp_idx, t, default):
    if interp_idx is None or interp_idx < 0:
        return default
    ib = B[interp_idx]
    d = B[ib["data"]] if ib.get("data", -1) >= 0 else None
    if d and d.get("keys"):
        return _sample(d["keys"], t, d.get("interp", 1))
    v = ib.get("value")
    return v if isinstance(v, tuple) or _valid(v) else default


def _sequences(nif):
    B = nif.blocks
    seqs = []
    for i, b in enumerate(B):
        if not b or b["type"] != "NiControllerSequence":
            continue
        s = {"name": b["name"], "cycle": b["cycle"], "start": b["start"], "stop": b["stop"],
             "keys": B[b["text_keys"]]["keys"] if b["text_keys"] >= 0 and B[b["text_keys"]] else [],
             "xf": {}, "vis": {}, "float": {}, "color": {}, "birth": {}, "active": {}}
        for cb in b["blocks"]:
            ib = B[cb["interp"]] if cb["interp"] >= 0 else None
            if ib is None:
                continue
            ct = cb["ctype"]
            if ct in ("NiTransformController", "NiKeyframeController") and ib["type"] == "NiTransformInterpolator":
                s["xf"][cb["node"]] = ib
            elif ct == "NiVisController":
                s["vis"][cb["node"]] = cb["interp"]
            elif ct == "BSEffectShaderPropertyFloatController":
                s["float"].setdefault(cb["node"], {})[int(cb["cid"] or 0)] = cb["interp"]
            elif ct == "BSEffectShaderPropertyColorController":
                s["color"][cb["node"]] = cb["interp"]
            elif ct == "NiPSysEmitterCtlr":
                if "Active" in (cb["iid"] or "") or ib["type"].startswith("NiBool"):
                    s["active"][cb["node"]] = cb["interp"]
                else:
                    s["birth"][cb["node"]] = cb["interp"]
        seqs.append(s)
    if not seqs:  # (no animation: one still "sequence")
        seqs.append({"name": "still", "cycle": 0, "start": 0.0, "stop": 1.0, "keys": [], "xf": {}, "vis": {},
                     "float": {}, "color": {}, "birth": {}, "active": {}})
    return seqs


def _texture_name(src, grey, palette_color, palette_alpha):
    base = re.sub(r"[^a-z0-9]+", "_", src.lower().replace("textures\\", "").rsplit(".", 1)[0]).strip("_") if src else ""
    if not base:
        return ""
    if grey and (palette_color or palette_alpha):
        g = re.sub(r"[^a-z0-9]+", "_", grey.lower().rsplit("\\", 1)[-1].rsplit(".", 1)[0]).strip("_")
        base += "__" + g + ("c" if palette_color else "") + ("a" if palette_alpha else "")
    return "fxm_" + base


def _blend_of(B, alpha_idx):
    if alpha_idx is None or alpha_idx < 0 or not B[alpha_idx]:
        return ADD
    f = B[alpha_idx]["aflags"]
    dst = (f >> 5) & 0xF
    return ADD if dst == 0 else OVER  # (ONE: added; ONE_MINUS_SRC_ALPHA: over)


def bake(nif, name):
    """(skfx bytes, {texture name: (source, greyscale, palette colour, palette alpha, atlas)})"""
    B = nif.blocks
    bk = Baker(nif, name)
    seqs = _sequences(nif)
    textures, tex_index = [], {}
    tex_wanted = {}
    parts = []

    def tex(src, grey, f1, atlas):
        n = _texture_name(src, grey, bool(f1 & 0x10), bool(f1 & 0x20))
        if not n:
            return 0xFFFF
        if n not in tex_index:
            tex_index[n] = len(textures)
            textures.append(n)
            tex_wanted[n] = (src, grey, bool(f1 & 0x10), bool(f1 & 0x20), atlas)
        return tex_index[n]

    radius = 0.0
    for i, b in enumerate(B):
        if not b:
            continue
        if b["type"] == "BSTriShape":
            sh = B[b["shader"]] if b["shader"] >= 0 else None
            if not sh or sh["type"] != "BSEffectShaderProperty" or b["skin"] >= 0:
                continue
            geo = nif._read_shape(i)
            if geo is None:
                continue
            shape = geo[0]
            parts.append(("mesh", i, b, sh, shape))
            p = np.asarray(shape.positions, float)
            if len(p):
                radius = max(radius, float(np.abs(p).max() + np.abs(np.array(b["t"])).max()) / UNITS)
        elif b["type"] in ("NiParticleSystem", "BSStripParticleSystem"):
            sh = B[b["shader"]] if b["shader"] >= 0 else None
            if not sh or sh["type"] != "BSEffectShaderProperty":
                continue
            parts.append(("emitter", i, b, sh, None))
    if not parts:
        return None, {}

    out = bytearray()
    body = bytearray()
    for kind, i, b, sh, shape in parts:
        billboard = 0
        bb = bk.billboard_of(i)
        if bb is not None:
            billboard = 1 if B[bb]["billboard"] in (1, 5) else 2
        f1, f2 = sh["flags1"], sh["flags2"]
        flags = (1 if f1 & 0x40 else 0) | (4 if f2 & 0x10 else 0)
        if kind == "emitter" and b["world_space"]:
            flags |= 2
        data = B[b["data"]] if kind == "emitter" and b.get("data", -1) >= 0 else None
        rects = data["rects"] if data else []
        t_idx = tex(sh["source"], sh["greyscale"], f1, len(rects) > 1)
        body += struct.pack("<BBBBHH", 0 if kind == "mesh" else 1, _blend_of(B, b["alpha"]), billboard, flags, t_idx, 0)
        body += struct.pack("<4f f 2f 2f 4f", *sh["base_color"], sh["base_scale"], *sh["uv_offset"], *sh["uv_scale"], *sh["falloff"])
        if kind == "mesh":
            pos = (C @ np.asarray(shape.positions, float).T).T / UNITS
            nrm = (C @ np.asarray(shape.normals, float).T).T if shape.normals is not None else np.zeros_like(pos)
            col = shape.colors if shape.colors is not None and f2 & 0x20 else None
            if col is not None and not f1 & 0x8:
                col = col.copy()
                col[:, 3] = 255
            tris = np.asarray(shape.triangles, np.uint16)
            body += struct.pack("<HH", len(pos), len(tris))
            for k in range(len(pos)):
                n = np.clip(np.round(nrm[k] * 127), -127, 127).astype(np.int8)
                c = tuple(int(x) for x in col[k]) if col is not None else (255, 255, 255, 255)
                body += struct.pack("<3f2f3bB4B", *pos[k], *shape.uvs[k], *n, 0, *c)
            body += tris.tobytes()
            if (len(tris) * 6) % 4:
                body += b"\0\0"
        else:
            body += struct.pack("<HH", EMITTER_FLOATS, len(rects))
            body += struct.pack(f"<{EMITTER_FLOATS}f", *_emitter_params(bk, B, b, i))
            for r4 in rects:
                body += struct.pack("<4f", *r4)

    seq_bytes = bytearray()
    for s in seqs:
        dur = max(0.0, s["stop"] - s["start"])
        frames = max(1, int(math.ceil(dur * FPS)) + 1)
        nm = s["name"].encode("latin-1", "replace")[:255]
        seq_bytes += struct.pack("<B", len(nm)) + nm
        seq_bytes += struct.pack("<BBfHH", 0 if s["cycle"] == 0 else 2, 0, dur, frames, len(s["keys"]))
        for kt, kn in s["keys"]:
            kb = kn.encode("latin-1", "replace")[:255]
            seq_bytes += struct.pack("<fB", kt - s["start"], len(kb)) + kb
        times = [s["start"] + k / FPS for k in range(frames)]
        for kind, i, b, sh, shape in parts:
            seq_bytes += _part_tracks(bk, B, s, kind, i, b, sh, times)
    out += b"SKFX" + struct.pack("<HHHHf", 1, len(textures), len(parts), len(seqs), radius)
    for n in textures:
        nb = n.encode()
        out += struct.pack("<B", len(nb)) + nb
    out += body + seq_bytes
    return bytes(out), tex_wanted


def _emitter_params(bk, B, b, i):
    p = dict.fromkeys(EMITTER_FIELDS, 0.0)
    p["a"] = p["r"] = p["g"] = p["b"] = 1.0
    for k in range(16):
        p[f"scale{k}"] = 1.0
    p["sub_frames"] = 1.0
    birth = None
    for m in b["modifiers"]:
        mb = B[m] if m >= 0 else None
        if not mb:
            continue
        t = mb["type"]
        if "shape" in mb:  # an emitter
            sh = mb["shape"]
            p["shape"] = {"box": 0, "sphere": 1, "cylinder": 2, "mesh": 3}[sh[0]]
            dims = list(sh[1:]) + [0, 0, 0]
            if sh[0] == "mesh" and mb["object"] >= 0 and B[mb["object"]] and B[mb["object"]]["type"] == "BSTriShape":
                geo = bk.nif._read_shape(mb["object"])
                if geo:
                    pts = np.asarray(geo[0].positions, float)
                    dims = [float(np.linalg.norm(pts, axis=1).max()) if len(pts) else 0.0, 0, 0]
            p["dim0"], p["dim1"], p["dim2"] = (d / UNITS for d in dims[:3])
            p["speed"], p["speed_var"] = mb["speed"] / UNITS, mb["speed_var"] / UNITS
            p["decl"], p["decl_var"], p["planar"], p["planar_var"] = mb["decl"], mb["decl_var"], mb["planar"], mb["planar_var"]
            p["r"], p["g"], p["b"], p["a"] = mb["color"]
            p["radius"], p["radius_var"] = mb["radius"] / UNITS, mb["radius_var"] / UNITS
            p["life"], p["life_var"] = mb["life"], mb["life_var"]
            p["_object"] = mb["object"]
        elif t == "BSPSysSimpleColorModifier":
            p["fade_in"], p["fade_out"] = mb["fade_in"], mb["fade_out"]
            p["c1_end"], p["c2_start"], p["c2_end"], p["c3_start"] = mb["c1_end"], mb["c2_start"], mb["c2_end"], mb["c3_start"]
            for k, c in enumerate(mb["colors"]):
                for j, ch in enumerate("rgba"):
                    p[f"c{k + 1}{ch}"] = c[j]
            p["has_colors"] = 1.0
        elif t == "BSPSysScaleModifier" and mb["scales"]:
            sc = mb["scales"]
            for k in range(16):
                p[f"scale{k}"] = sc[min(len(sc) - 1, int(round(k * (len(sc) - 1) / 15.0)))]
        elif t == "NiPSysGravityModifier":
            axis = np.array(mb["axis"], float)
            if mb["object"] >= 0 and B[mb["object"]] and "rot" in B[mb["object"]]:
                w = bk.world(mb["object"], None, 0.0)
                axis = w[:3, :3] @ axis
                g = C @ w[:3, 3] / UNITS
                p["gpos_x"], p["gpos_y"], p["gpos_z"] = g
            axis = C @ axis
            n = np.linalg.norm(axis) or 1.0
            p["grav_x"], p["grav_y"], p["grav_z"] = axis / n
            p["grav_strength"] = mb["strength"] / UNITS
            p["grav_decay"] = mb["decay"]
            p["grav_spherical"] = 1.0 if mb["force"] == 1 else 0.0
            p["turbulence"], p["turb_scale"] = mb["turbulence"] / UNITS, mb["turb_scale"]
        elif t == "NiPSysDragModifier":
            p["drag"] = mb["percent"]
        elif t == "NiPSysRotationModifier":
            p["rot_speed"], p["rot_speed_var"], p["rot_angle"], p["rot_angle_var"] = mb["speed"], mb["speed_var"], mb["angle"], mb["angle_var"]
            p["rot_random_sign"] = float(mb["random_sign"])
        elif t == "BSPSysSubTexModifier":
            p["sub_start"], p["sub_end"], p["sub_loop"] = mb["start_frame"], mb["end_frame"], mb["loop_start"]
            p["sub_frames"], p["sub_fudge"] = max(1.0, mb["frames"]), mb["frames_fudge"]
    # The birth rate: the emitter's controller's own value, when no sequence says
    ctl = b.get("controller", -1)
    while ctl is not None and ctl >= 0 and B[ctl]:
        cb = B[ctl]
        if cb["type"] == "NiPSysEmitterCtlr" and cb["interp"] >= 0 and B[cb["interp"]]:
            v = B[cb["interp"]].get("value")
            if _valid(v):
                birth = v
            d = B[cb["interp"]].get("data", -1)
            if birth is None and d >= 0 and B[d] and B[d]["keys"]:
                birth = max(k[1] for k in B[d]["keys"])
        ctl = cb.get("next", -1)
    p["birth"] = birth if birth is not None else 0.0
    obj = p.pop("_object", -1)
    p["_obj"] = obj
    bk_obj = obj
    out = [float(p[f]) for f in EMITTER_FIELDS]
    b["_emitter_object"] = bk_obj
    return out


def _part_tracks(bk, B, s, kind, i, b, sh, times):
    name = b.get("name")
    bb = bk.billboard_of(i)
    obj = b.get("_emitter_object", -1) if kind == "emitter" else -1
    target = obj if obj is not None and obj >= 0 and B[obj] and "rot" in B[obj] else i
    mats, locs, vis, alpha, color, scale, uvo, uvs, birth, active = ([] for _ in range(10))
    fl = s["float"].get(name, {})
    for t in times:
        if bb is not None:
            mats.append(_engine_matrix(bk.world(bb, s, t)))
            locs.append(_billboard_local(bk.world(target, s, t, stop=bb), B[bb]["billboard"]))
        else:
            mats.append(_engine_matrix(bk.world(target, s, t)))
        vis.append(bk.visible(i, s, t))
        alpha.append(_float_track(B, fl.get(5), t, sh["base_color"][3]))
        c = _float_track(B, s["color"].get(name), t, None)
        color.append(tuple(c) if c is not None else tuple(sh["base_color"][:3]))
        scale.append(_float_track(B, fl.get(0), t, sh["base_scale"]))
        uvo.append((_float_track(B, fl.get(6), t, sh["uv_offset"][0]), _float_track(B, fl.get(8), t, sh["uv_offset"][1])))
        uvs.append((_float_track(B, fl.get(7), t, sh["uv_scale"][0]), _float_track(B, fl.get(9), t, sh["uv_scale"][1])))
        if kind == "emitter":
            birth.append(_float_track(B, s["birth"].get(name), t, -1.0))
            a = s["active"].get(name)
            active.append(1 if a is None else int(bool(_float_track(B, a, t, 1))))
        else:
            birth.append(0.0), active.append(0)

    def same(xs):
        return all(np.allclose(np.asarray(x, float), np.asarray(xs[0], float), atol=1e-5) for x in xs)

    tracks = [(TRACK_MATRIX, mats, "12f")]
    if bb is not None:
        tracks.append((TRACK_LOCAL, locs, "12f"))
    tracks += [(TRACK_VIS, vis, "B"), (TRACK_ALPHA, alpha, "f"), (TRACK_COLOR, color, "3f"), (TRACK_SCALE, scale, "f"),
               (TRACK_UVOFF, uvo, "2f"), (TRACK_UVSCALE, uvs, "2f"), (TRACK_BIRTH, birth, "f"), (TRACK_ACTIVE, active, "B")]
    mask = 0
    payload = bytearray()
    for bit, vals, fmt in tracks:
        animated = not same(vals)
        if animated:
            mask |= bit
        for v in (vals if animated else vals[:1]):
            v = v if isinstance(v, (tuple, list)) else (v,)
            payload += struct.pack("<" + fmt, *[float(x) if fmt != "B" else int(x) for x in v])
    out = struct.pack("<H", mask | (0x8000 if bb is not None else 0)) + payload
    return out


# --- textures -------------------------------------------------------------------------------------
def bake_texture(find, src, grey, pal_color, pal_alpha, atlas, size_cap=256, row_v=1.0):
    """The texture as the effect shows it: a grey texture coloured through its gradient. RGBA PIL image.

    Skyrim's effect shader looks its gradient up by the texture's green (the colour) and its alpha
    (the gradient's alpha), on the gradient's row at the effect's colour now (its vertex and
    property colour: a fire's particles grey to black over their lives walk up its rows - white,
    orange, ember, out; a portal's lines black to full, up to violet). The engine has no lookup of
    its own: each texture is baked at a few rows (row_v), drawn by colour."""
    import io
    from PIL import Image
    raw = find(src)
    if raw is None:
        return None
    img = Image.open(io.BytesIO(raw))
    img.load()
    img = img.convert("RGBA")
    cap = (512 if atlas else size_cap)
    if max(img.size) > cap:
        k = cap / max(img.size)
        img = img.resize((max(4, int(img.width * k)), max(4, int(img.height * k))), Image.LANCZOS)
    a = np.asarray(img, np.float32) / 255.0
    if grey and (pal_color or pal_alpha):
        graw = find(grey)
        if graw is not None:
            g = Image.open(io.BytesIO(graw))
            g.load()
            g = np.asarray(g.convert("RGBA"), np.float32) / 255.0
            row = g[int(round(np.clip(row_v, 0.0, 1.0) * (g.shape[0] - 1)))]
            n = len(row) - 1
            if pal_color:
                a[..., :3] = row[np.clip((a[..., 1] * n).round().astype(int), 0, n)][..., :3]
            if pal_alpha:
                a[..., 3] = row[np.clip((a[..., 3] * n).round().astype(int), 0, n)][..., 3]
    return Image.fromarray((np.clip(a, 0, 1) * 255).astype(np.uint8))
