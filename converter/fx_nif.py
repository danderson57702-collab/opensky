"""Skyrim's magic effect models, read whole: the meshes that glow and swirl (their effect shaders,
colour gradients and scrolling), the particle systems (emitters, colour and size over a life,
gravity, drag, flipbook frames) and the animations that drive them (the controller sequences:
mIntro, mIdle, mCharge, mReady, mCast on the hands; a summon portal's opening and closing).

Read from the player's own files (meshes\\magic\\*.nif and the like). fx_bake.py turns what this
reads into the engine's .skfx.

Layouts are Skyrim SE's (NIF 20.2.0.7, user version 12, BS version 100). Every block read here is
checked against its stored size, so a misread field shows up at once rather than as garbage.
"""
import struct

from nif import NIF, Reader, _normalize_texture_path


class FxReadError(Exception):
    pass


def _keys(r, kind):
    """A NiKeyGroup: (interpolation, [(time, value, extra...)]); kind 'f' float, '3' vec3, 'b' byte, 'q' quat."""
    n = r.u32()
    if not n:
        return 0, []
    interp = r.u32()
    out = []
    for _ in range(n):
        t = r.f32()
        if kind == "f":
            v = r.f32()
        elif kind == "3":
            v = r.unpack("3f")
        elif kind == "b":
            v = r.u8()
        else:  # quaternion (w, x, y, z)
            v = r.unpack("4f")
        if interp == 2 and kind in "f3":  # quadratic: forward and backward tangents
            r.unpack("2f" if kind == "f" else "6f")
        elif interp == 3:  # TBC
            r.unpack("3f")
        out.append((t, v))
    return interp, out


class EffectNif(NIF):
    """A NIF read block by block into plain dictionaries (self.blocks[i])."""

    def __init__(self, data, name=""):
        super().__init__(data)
        self.name = name
        self.blocks = [None] * len(self.block_types)
        self.unknown = set()
        for i, t in enumerate(self.block_types):
            fn = getattr(self, "_b_" + t, None)
            if fn is None:
                self.unknown.add(t)
                continue
            r = Reader(self.data, self.block_offsets[i])
            b = fn(r)
            b["type"] = t
            end = self.block_offsets[i + 1] if i + 1 < len(self.block_offsets) else None
            if b.get("skip"):
                r.p = end if end is not None else len(self.data)
            if end is not None and r.p != end:
                raise FxReadError(f"{name}: block {i} {t} read {r.p - self.block_offsets[i]} of {end - self.block_offsets[i]} bytes")
            self.blocks[i] = b

    # --- common parts --------------------------------------------------------------------------
    def _net(self, r):
        name = self.string(r.i32())
        extra = list(r.unpack(f"{r.u32()}i"))
        ctrl = r.i32()
        return {"name": name, "extra": extra, "controller": ctrl}

    def _av(self, r):
        b = self._net(r)
        b["flags"] = r.u32()
        b["t"] = r.unpack("3f")
        b["rot"] = r.unpack("9f")
        b["scale"] = r.f32()
        r.i32()  # collision
        return b

    def _node(self, r):
        b = self._av(r)
        b["children"] = list(r.unpack(f"{r.u32()}i"))
        r.unpack(f"{r.u32()}i")  # effects
        return b

    # --- nodes ---------------------------------------------------------------------------------
    def _b_NiNode(self, r):
        return self._node(r)

    _b_BSFadeNode = _b_NiNode

    def _b_NiBillboardNode(self, r):
        b = self._node(r)
        b["billboard"] = r.u16()
        return b

    def _b_BSOrderedNode(self, r):
        b = self._node(r)
        r.unpack("4f")
        r.u8()
        return b

    def _b_BSValueNode(self, r):
        b = self._node(r)
        b["value"] = r.i32()
        r.u8()
        return b

    def _b_NiSwitchNode(self, r):
        b = self._node(r)
        r.u16()
        b["index"] = r.u32()
        return b

    def _b_BSMultiBoundNode(self, r):
        b = self._node(r)
        r.i32()
        r.u32()
        return b

    # --- shapes and their properties ------------------------------------------------------------
    def _b_BSTriShape(self, r):
        start = r.p
        b = self._av(r)
        r.unpack("4f")
        b["skin"], b["shader"], b["alpha"] = r.i32(), r.i32(), r.i32()
        desc = r.unpack("Q")[0]
        nt, nv, size = r.unpack("HHI")
        b["desc"], b["num_tris"], b["num_verts"] = desc, nt, nv
        b["vertex_offset"] = r.p
        if size:
            r.p += nv * (desc & 0xF) * 4
            r.p += nt * 6
        if r.u32():  # particle data (a mesh emitter's: half-float positions and normals, then triangles)
            r.p += nv * 12 + nt * 6
        b["start"] = start
        return b

    def _b_BSEffectShaderProperty(self, r):
        b = self._net(r)
        b["flags1"], b["flags2"] = r.unpack("II")
        b["uv_offset"] = r.unpack("2f")
        b["uv_scale"] = r.unpack("2f")
        src = r.sized_string()
        b["source"] = _normalize_texture_path(src) if src else ""
        b["clamp"] = r.u8()
        r.unpack("3B")  # lighting influence, env map min LOD, unused
        b["falloff"] = r.unpack("4f")
        b["base_color"] = r.unpack("4f")
        b["base_scale"] = r.f32()
        r.f32()  # soft falloff depth
        g = r.sized_string()
        b["greyscale"] = _normalize_texture_path(g) if g else ""
        return b

    def _b_BSLightingShaderProperty(self, r):  # (an effect's refracting or lit mesh: not drawn here - skipped whole)
        return {"skip": True}

    def _b_NiAlphaProperty(self, r):
        b = self._net(r)
        b["aflags"] = r.u16()
        b["threshold"] = r.u8()
        return b

    def _b_BSShaderTextureSet(self, r):
        return {"textures": [r.sized_string() for _ in range(r.u32())]}

    # --- extra data ----------------------------------------------------------------------------
    def _b_BSBehaviorGraphExtraData(self, r):
        return {"name": self.string(r.i32()), "graph": self.string(r.i32()), "controls": r.u8()}

    def _b_BSXFlags(self, r):
        return {"name": self.string(r.i32()), "value": r.u32()}

    def _b_NiStringExtraData(self, r):
        return {"name": self.string(r.i32()), "value": self.string(r.i32())}

    def _b_NiIntegerExtraData(self, r):
        return {"name": self.string(r.i32()), "value": r.u32()}

    def _b_NiTextKeyExtraData(self, r):
        name = self.string(r.i32())
        keys = [(r.f32(), self.string(r.i32())) for _ in range(r.u32())]
        return {"name": name, "keys": keys}

    def _b_NiDefaultAVObjectPalette(self, r):
        r.i32()  # scene
        objs = []
        for _ in range(r.u32()):
            objs.append((r.sized_string(), r.i32()))
        return {"objects": objs}

    # --- controllers ---------------------------------------------------------------------------
    def _time_ctlr(self, r):
        nxt = r.i32()
        flags = r.u16()
        freq, phase, start, stop = r.unpack("4f")
        target = r.i32()
        return {"next": nxt, "cflags": flags, "freq": freq, "phase": phase, "start": start, "stop": stop, "target": target}

    def _single(self, r):
        b = self._time_ctlr(r)
        b["interp"] = r.i32()
        return b

    def _b_NiControllerManager(self, r):
        b = self._time_ctlr(r)
        r.u8()  # cumulative
        b["sequences"] = list(r.unpack(f"{r.u32()}i"))
        b["palette"] = r.i32()
        return b

    def _b_NiMultiTargetTransformController(self, r):
        b = self._time_ctlr(r)
        b["targets"] = list(r.unpack(f"{r.u16()}i"))
        return b

    def _b_NiTransformController(self, r):
        return self._single(r)

    _b_NiKeyframeController = _b_NiTransformController

    def _b_NiVisController(self, r):
        return self._single(r)

    def _b_NiAlphaController(self, r):
        return self._single(r)

    def _b_BSEffectShaderPropertyFloatController(self, r):
        b = self._single(r)
        b["variable"] = r.u32()
        return b

    _b_BSLightingShaderPropertyFloatController = _b_BSEffectShaderPropertyFloatController

    def _b_BSEffectShaderPropertyColorController(self, r):
        b = self._single(r)
        b["variable"] = r.u32()
        return b

    _b_BSLightingShaderPropertyColorController = _b_BSEffectShaderPropertyColorController

    def _b_BSNiAlphaPropertyTestRefController(self, r):
        return self._single(r)

    def _psys_ctlr(self, r):
        b = self._single(r)
        b["modifier"] = self.string(r.i32())
        return b

    def _b_NiPSysEmitterCtlr(self, r):
        b = self._psys_ctlr(r)
        b["vis_interp"] = r.i32()
        return b

    _b_NiPSysModifierActiveCtlr = _psys_ctlr
    _b_NiPSysEmitterLifeSpanCtlr = _psys_ctlr
    _b_NiPSysEmitterSpeedCtlr = _psys_ctlr
    _b_NiPSysEmitterInitialRadiusCtlr = _psys_ctlr
    _b_NiPSysEmitterDeclinationCtlr = _psys_ctlr
    _b_NiPSysEmitterDeclinationVarCtlr = _psys_ctlr
    _b_NiPSysEmitterPlanarAngleCtlr = _psys_ctlr
    _b_NiPSysEmitterPlanarAngleVarCtlr = _psys_ctlr
    _b_NiPSysGravityStrengthCtlr = _psys_ctlr
    _b_NiPSysInitialRotSpeedCtlr = _psys_ctlr
    _b_NiPSysInitialRotSpeedVarCtlr = _psys_ctlr
    _b_NiPSysInitialRotAngleCtlr = _psys_ctlr
    _b_NiPSysInitialRotAngleVarCtlr = _psys_ctlr
    _b_NiPSysAirFieldAirFrictionCtlr = _psys_ctlr
    _b_NiPSysFieldMagnitudeCtlr = _psys_ctlr

    def _b_NiPSysUpdateCtlr(self, r):
        return self._time_ctlr(r)

    def _b_BSLagBoneController(self, r):
        b = self._time_ctlr(r)
        r.unpack("3f")
        return b

    def _b_NiFloatExtraDataController(self, r):
        b = self._single(r)
        b["data_name"] = self.string(r.i32())
        return b

    def _b_NiControllerSequence(self, r):
        b = {"name": self.string(r.i32())}
        n = r.u32()
        r.u32()  # array grow by
        blocks = []
        for _ in range(n):
            interp, ctlr = r.i32(), r.i32()
            r.u8()  # priority
            node, prop, ctype, cid, iid = (self.string(r.i32()) for _ in range(5))
            blocks.append({"interp": interp, "ctlr": ctlr, "node": node, "prop": prop, "ctype": ctype, "cid": cid, "iid": iid})
        b["blocks"] = blocks
        b["weight"] = r.f32()
        b["text_keys"] = r.i32()
        b["cycle"] = r.u32()
        b["freq"], b["start"], b["stop"] = r.unpack("3f")
        r.i32()  # manager
        r.i32()  # accum root name
        r.unpack(f"{r.u16()}i")  # anim note arrays
        return b

    # --- interpolators and their data ----------------------------------------------------------
    def _b_NiFloatInterpolator(self, r):
        return {"value": r.f32(), "data": r.i32()}

    def _b_NiPoint3Interpolator(self, r):
        return {"value": r.unpack("3f"), "data": r.i32()}

    def _b_NiBoolInterpolator(self, r):
        return {"value": r.u8(), "data": r.i32()}

    _b_NiBoolTimelineInterpolator = _b_NiBoolInterpolator

    def _b_NiTransformInterpolator(self, r):
        return {"t": r.unpack("3f"), "q": r.unpack("4f"), "scale": r.f32(), "data": r.i32()}

    def _b_NiBlendFloatInterpolator(self, r):  # (the controllers' mixers: not needed - skipped whole)
        return {"skip": True}

    _b_NiBlendPoint3Interpolator = _b_NiBlendFloatInterpolator
    _b_NiBlendBoolInterpolator = _b_NiBlendFloatInterpolator
    _b_NiBlendTransformInterpolator = _b_NiBlendFloatInterpolator

    def _b_NiFloatData(self, r):
        interp, keys = _keys(r, "f")
        return {"interp": interp, "keys": keys}

    def _b_NiPosData(self, r):
        interp, keys = _keys(r, "3")
        return {"interp": interp, "keys": keys}

    def _b_NiBoolData(self, r):
        interp, keys = _keys(r, "b")
        return {"interp": interp, "keys": keys}

    def _b_NiTransformData(self, r):
        n = r.u32()
        rot, xyz = [], None
        if n:
            rtype = r.u32()
            if rtype == 4:  # XYZ: three float key groups
                xyz = [_keys(r, "f")[1] for _ in range(3)]
            else:
                for _ in range(n):
                    t = r.f32()
                    q = r.unpack("4f")
                    if rtype == 3:
                        r.unpack("3f")
                    rot.append((t, q))
        _, trans = _keys(r, "3")
        _, scale = _keys(r, "f")
        return {"rot": rot, "xyz": xyz, "trans": trans, "scale": scale}

    _b_NiKeyframeData = _b_NiTransformData

    # --- particles -----------------------------------------------------------------------------
    def _b_NiParticleSystem(self, r):
        b = self._av(r)
        r.unpack("4f")  # bound
        b["skin"], b["shader"], b["alpha"] = r.i32(), r.i32(), r.i32()
        r.unpack("Q")   # vertex desc
        r.unpack("4H")  # far/near begin and end
        b["data"] = r.i32()
        b["world_space"] = r.u8()
        b["modifiers"] = list(r.unpack(f"{r.u32()}i"))
        return b

    def _b_NiPSysData(self, r):
        # Long and variable: only the flipbook's frames (its subtexture offsets) are wanted. They're
        # found by their shape: a flag byte 1, a count, then that many (u, width, v, height) in 0..1
        start, end = r.p, self._block_end(r.p)
        d = self.data
        rects = []
        for p in range(start, end - 5):
            if d[p] != 1:
                continue
            n = struct.unpack_from("<I", d, p + 1)[0]
            if not (1 <= n <= 256) or p + 5 + n * 16 > end:
                continue
            vals = struct.unpack_from(f"<{n * 4}f", d, p + 5)
            if all(-1e-4 <= v <= 1.0001 for v in vals) and all(vals[k + 1] > 0 and vals[k + 3] > 0 for k in range(0, n * 4, 4)):
                rects = [(vals[k], vals[k + 2], vals[k] + vals[k + 1], vals[k + 2] + vals[k + 3]) for k in range(0, n * 4, 4)]
                break
        r.p = end
        return {"rects": rects}

    def _block_end(self, p):
        for k, o in enumerate(self.block_offsets):
            if o == p:
                return self.block_offsets[k + 1] if k + 1 < len(self.block_offsets) else len(self.data)
        return len(self.data)

    def _mod(self, r):
        return {"name": self.string(r.i32()), "order": r.u32(), "target": r.i32(), "active": r.u8()}

    def _b_NiPSysAgeDeathModifier(self, r):
        b = self._mod(r)
        b["spawn_on_death"], b["spawn"] = r.u8(), r.i32()
        return b

    def _b_NiPSysSpawnModifier(self, r):
        b = self._mod(r)
        b["generations"] = r.u16()
        b["percent"] = r.f32()
        b["min_n"], b["max_n"] = r.u16(), r.u16()
        b["speed_var"], b["dir_var"], b["life"], b["life_var"] = r.unpack("4f")
        return b

    def _b_BSPSysSimpleColorModifier(self, r):
        b = self._mod(r)
        b["fade_in"], b["fade_out"], b["c1_end"], b["c2_start"], b["c2_end"], b["c3_start"] = r.unpack("6f")
        b["colors"] = [r.unpack("4f") for _ in range(3)]
        return b

    def _b_BSPSysScaleModifier(self, r):
        b = self._mod(r)
        b["scales"] = list(r.unpack(f"{r.u32()}f"))
        return b

    def _b_NiPSysGravityModifier(self, r):
        b = self._mod(r)
        b["object"] = r.i32()
        b["axis"] = r.unpack("3f")
        b["decay"], b["strength"] = r.unpack("2f")
        b["force"] = r.u32()
        b["turbulence"], b["turb_scale"] = r.unpack("2f")
        b["world_aligned"] = r.u8()
        return b

    def _b_NiPSysRotationModifier(self, r):
        b = self._mod(r)
        b["speed"], b["speed_var"], b["angle"], b["angle_var"] = r.unpack("4f")
        b["random_sign"] = r.u8()
        b["random_axis"] = r.u8()
        b["axis"] = r.unpack("3f")
        return b

    def _b_BSPSysSubTexModifier(self, r):
        b = self._mod(r)
        b["start_frame"] = r.u32()
        b["start_fudge"], b["end_frame"], b["loop_start"], b["loop_fudge"], b["frames"], b["frames_fudge"] = r.unpack("6f")
        return b

    def _b_NiPSysDragModifier(self, r):
        b = self._mod(r)
        b["object"] = r.i32()
        b["axis"] = r.unpack("3f")
        b["percent"], b["range"], b["falloff"] = r.unpack("3f")
        return b

    def _b_NiPSysPositionModifier(self, r):
        return self._mod(r)

    def _b_NiPSysBoundUpdateModifier(self, r):
        b = self._mod(r)
        r.u16()
        return b

    def _b_BSPSysLODModifier(self, r):
        b = self._mod(r)
        r.unpack("4f")
        return b

    def _b_BSPSysInheritVelocityModifier(self, r):
        b = self._mod(r)
        b["object"] = r.i32()
        b["chance"], b["mult"], b["var"] = r.unpack("3f")
        return b

    def _b_BSPSysRecycleBoundModifier(self, r):
        b = self._mod(r)
        r.unpack("3f"), r.unpack("3f")
        r.i32()
        return b

    def _b_BSPSysStripUpdateModifier(self, r):
        b = self._mod(r)
        r.f32()
        return b

    def _b_BSWindModifier(self, r):
        b = self._mod(r)
        r.f32()
        return b

    def _b_NiPSysColliderManager(self, r):
        b = self._mod(r)
        r.i32()
        return b

    def _emitter(self, r):
        b = self._mod(r)
        (b["speed"], b["speed_var"], b["decl"], b["decl_var"], b["planar"], b["planar_var"]) = r.unpack("6f")
        b["color"] = r.unpack("4f")
        b["radius"], b["radius_var"], b["life"], b["life_var"] = r.unpack("4f")
        return b

    def _b_NiPSysBoxEmitter(self, r):
        b = self._emitter(r)
        b["object"] = r.i32()
        b["shape"] = ("box",) + r.unpack("3f")
        return b

    def _b_NiPSysSphereEmitter(self, r):
        b = self._emitter(r)
        b["object"] = r.i32()
        b["shape"] = ("sphere", r.f32())
        return b

    def _b_NiPSysCylinderEmitter(self, r):
        b = self._emitter(r)
        b["object"] = r.i32()
        b["shape"] = ("cylinder",) + r.unpack("2f")
        return b

    def _b_NiPSysMeshEmitter(self, r):
        b = self._emitter(r)
        b["meshes"] = list(r.unpack(f"{r.u32()}i"))
        b["velocity_type"], b["emission_type"] = r.unpack("II")
        b["emission_axis"] = r.unpack("3f")
        b["shape"] = ("mesh",)
        b["object"] = b["meshes"][0] if b["meshes"] else -1
        return b
