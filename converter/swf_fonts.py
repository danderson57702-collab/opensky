"""Skyrim's menu fonts, read from the player's own Interface archive (interface\\fonts_en.swf).

The archive's fonts are Flash DefineFont3 tags: each glyph a shape of straight and quadratic
edges in a 1024 x 20 unit em square (y down, origin on the baseline), plus a layout table
(ascent, descent, advances, kerning). Nothing of them ships: the converter reads them from the
player's files, as it reads the textures.

    fonts = read_fonts()                     # {name: Font} (Bold variants as "<name> Bold")
    f = fonts["Futura Condensed"]
    f.svg_path("SKYRIM", size=30)            # SVG path data, and the run's width in pixels
"""
import os
import struct
import zlib

EM = 1024.0 * 20.0


class _Bits:
    def __init__(self, data, pos):
        self.d, self.byte, self.bit = data, pos, 0

    def ub(self, n):
        v = 0
        for _ in range(n):
            v = (v << 1) | ((self.d[self.byte] >> (7 - self.bit)) & 1)
            self.bit += 1
            if self.bit == 8:
                self.bit, self.byte = 0, self.byte + 1
        return v

    def sb(self, n):
        v = self.ub(n)
        return v - (1 << n) if n and v & (1 << (n - 1)) else v


def _shape(data, pos):
    """A glyph's contours: lists of ('M'|'L'|'Q', points...) in em units (y down)."""
    b = _Bits(data, pos)
    fill_bits, line_bits = b.ub(4), b.ub(4)
    x = y = 0
    out = []
    while True:
        if b.ub(1) == 0:  # a style change / move, or the end
            flags = b.ub(5)
            if flags == 0:
                break
            if flags & 1:
                n = b.ub(5)
                x, y = b.sb(n), b.sb(n)
                out.append(("M", x, y))
            if flags & 2:
                b.ub(fill_bits)
            if flags & 4:
                b.ub(fill_bits)
            if flags & 8:
                b.ub(line_bits)
        elif b.ub(1) == 1:  # straight
            n = b.ub(4) + 2
            if b.ub(1):
                x += b.sb(n)
                y += b.sb(n)
            elif b.ub(1):
                y += b.sb(n)
            else:
                x += b.sb(n)
            out.append(("L", x, y))
        else:  # curved
            n = b.ub(4) + 2
            cx, cy = x + b.sb(n), y + b.sb(n)
            x, y = cx + b.sb(n), cy + b.sb(n)
            out.append(("Q", cx, cy, x, y))
    return out


class Font:
    def __init__(self, name, bold, glyphs, codes, ascent, descent, advances, kerning):
        self.name, self.bold = name, bold
        self.glyph_of = {c: i for i, c in enumerate(codes)}
        self.glyphs, self.ascent, self.descent, self.advances, self.kerning = glyphs, ascent, descent, advances, kerning

    def advance(self, ch, nxt=None):
        i = self.glyph_of.get(ord(ch))
        a = self.advances[i] if i is not None else EM * 0.3
        if nxt is not None:
            a += self.kerning.get((ord(ch), ord(nxt)), 0)
        return a

    def width(self, text, size, spacing=0.0):
        k = size / EM
        return sum(self.advance(c, text[i + 1] if i + 1 < len(text) else None) * k + spacing
                   for i, c in enumerate(text)) - (spacing if text else 0.0)

    def svg_path(self, text, size, spacing=0.0, x0=0.0, baseline=0.0):
        """SVG path data for a run of text (pixels, y down) and its width."""
        k, x, parts = size / EM, x0, []
        for i, c in enumerate(text):
            gi = self.glyph_of.get(ord(c))
            if gi is not None:
                for e in self.glyphs[gi]:
                    if e[0] in "ML":
                        parts.append(f"{e[0]}{x + e[1] * k:.2f} {baseline + e[2] * k:.2f}")
                    else:
                        parts.append(f"Q{x + e[1] * k:.2f} {baseline + e[2] * k:.2f} {x + e[3] * k:.2f} {baseline + e[4] * k:.2f}")
            x += self.advance(c, text[i + 1] if i + 1 < len(text) else None) * k + spacing
        return " ".join(parts), x - x0 - (spacing if text else 0.0)


def _define_font3(d, p):
    fid, flags = struct.unpack_from("<HB", d, p)
    p += 4  # (id, flags, language)
    nl = d[p]
    name = d[p + 1:p + 1 + nl].rstrip(b"\0").decode("latin1")
    p += 1 + nl
    n = struct.unpack_from("<H", d, p)[0]
    p += 2
    wide_off, wide_codes, has_layout, bold = flags & 0x08, flags & 0x04, flags & 0x80, flags & 0x01
    table = p
    fmt = "<I" if wide_off else "<H"
    sz = 4 if wide_off else 2
    offs = [struct.unpack_from(fmt, d, table + i * sz)[0] for i in range(n)]
    code_off = struct.unpack_from(fmt, d, table + n * sz)[0]
    glyphs = [_shape(d, table + o) for o in offs]
    cp = table + code_off
    codes = list(struct.unpack_from(f"<{n}{'H' if wide_codes else 'B'}", d, cp))
    cp += n * (2 if wide_codes else 1)
    ascent = descent = 0
    advances, kerning = [EM * 0.5] * n, {}
    if has_layout:
        ascent, descent, _leading = struct.unpack_from("<HHh", d, cp)
        cp += 6
        advances = list(struct.unpack_from(f"<{n}h", d, cp))
        cp += 2 * n
        for _ in range(n):  # (the bounds: RECTs, skipped)
            nb = d[cp] >> 3
            cp += (5 + 4 * nb + 7) // 8
        kc = struct.unpack_from("<H", d, cp)[0]
        cp += 2
        for _ in range(kc):
            if wide_codes:
                a, b_, adj = struct.unpack_from("<HHh", d, cp)
                cp += 6
            else:
                a, b_, adj = struct.unpack_from("<BBh", d, cp)
                cp += 4
            kerning[(a, b_)] = adj
    return Font(name, bool(bold), glyphs, codes, ascent, descent, advances, kerning)


def read_fonts(swf_bytes=None):
    """{name: Font} from fonts_en.swf (the player's Interface archive unless bytes are given)."""
    if swf_bytes is None:
        from bsa import BSA
        from extract_textures import SKYRIM_DATA
        swf_bytes = BSA(os.path.join(SKYRIM_DATA, "Skyrim - Interface.bsa")).read("interface\\fonts_en.swf")
    d = swf_bytes
    if d[:3] == b"CWS":
        d = d[:8] + zlib.decompress(d[8:])
    nbits = d[8] >> 3
    p = 8 + (5 + 4 * nbits + 7) // 8 + 4
    fonts = {}
    while p < len(d):
        h = struct.unpack_from("<H", d, p)[0]
        code, ln = h >> 6, h & 0x3F
        p += 2
        if ln == 0x3F:
            ln = struct.unpack_from("<I", d, p)[0]
            p += 4
        if code == 75:
            f = _define_font3(d, p)
            fonts[f.name + (" Bold" if f.bold else "")] = f
        if code == 0:
            break
        p += ln
    return fonts
