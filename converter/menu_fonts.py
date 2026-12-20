"""The menus' fonts and words, from the player's own Skyrim (nothing of them ships).

  PACK_DIR/ui/fonts.skfont   Skyrim's menu fonts (interface\\fonts_en.swf, swf_fonts.py) rasterised into one sheet
  PACK_DIR/ui/strings.txt    Skyrim's menu words (interface\\translate_english.txt): "$Key<TAB>Words" lines, cp1252

fonts.skfont (little-endian), version 2:
  char[4] "SKFT", u16 version, u16 font count, u16 sheet width, height, u16 solid x, y (a white 4 x 4 block)
  per font: u8 name length, name, f32 pixel size, f32 ascent (pixels), f32 line height, u16 glyphs, u16 kerning pairs
    per glyph (12 bytes): u8 code (cp1252), u8 w, u8 h, s8 x offset (from the pen), s8 y offset (from the line's top),
      u8 0, u16 x, u16 y (in the sheet), u16 advance (1/16 pixels)
    per pair (4 bytes): u8 first, u8 second (cp1252), s16 adjustment (1/16 pixels)
  then width x height u8 coverage
"""
import os
import struct

import numpy as np

from swf_fonts import EM, read_fonts

SKFT_VERSION = 2
SHEET_W = 1024
SUPER = 4  # (supersampled, then averaged: smooth edges)
# (the engine's font numbers - ui.c's FONT_*)
FONTS = (("Futura CondensedLight", 22.0),  # 0 text: rows, subtitles, descriptions (Skyrim's $EverywhereFont)
         ("Futura Condensed", 22.0),       # 1 labels: menu items, column heads (Skyrim's $EverywhereMediumFont)
         ("SkyrimBooks_Gaelic", 44.0),     # 2 headings (Skyrim's book lettering)
         ("SkyrimBooks_Gaelic", 26.0),     # 3 books' pages
         ("Dragon_script", 18.0),          # 4 the dragon runes under the headings
         ("Futura Condensed Bold", 22.0))  # 5 bold: the HUD's names, numbers that matter


def _contours(edges, k, ox, oy):
    out, cur, x, y = [], [], 0.0, 0.0
    for e in edges:
        if e[0] == "M":
            if len(cur) > 2:
                out.append(cur)
            x, y = e[1], e[2]
            cur = [((x * k - ox) * SUPER, (y * k - oy) * SUPER)]
        elif e[0] == "L":
            x, y = e[1], e[2]
            cur.append(((x * k - ox) * SUPER, (y * k - oy) * SUPER))
        else:
            cx, cy, ax, ay = e[1:]
            for i in range(1, 7):
                t = i / 6.0
                px = (1 - t) ** 2 * x + 2 * (1 - t) * t * cx + t * t * ax
                py = (1 - t) ** 2 * y + 2 * (1 - t) * t * cy + t * t * ay
                cur.append(((px * k - ox) * SUPER, (py * k - oy) * SUPER))
            x, y = ax, ay
    if len(cur) > 2:
        out.append(cur)
    return out


def _raster(edges, k):
    """A glyph's coverage (h x w u8) and its top-left in pixels from the pen and baseline; None for a blank one."""
    from PIL import Image, ImageDraw
    pts = [(e[i], e[i + 1]) for e in edges for i in range(1, len(e), 2)]
    if not pts:
        return None
    xs, ys = [p[0] * k for p in pts], [p[1] * k for p in pts]
    x0, y0 = int(np.floor(min(xs))) - 1, int(np.floor(min(ys))) - 1
    w, h = int(np.ceil(max(xs))) - x0 + 2, int(np.ceil(max(ys))) - y0 + 2
    acc = np.zeros((h * SUPER, w * SUPER), dtype=bool)
    for c in _contours(edges, k, x0, y0):  # (even-odd: each contour flips what it covers)
        im = Image.new("1", (w * SUPER, h * SUPER), 0)
        ImageDraw.Draw(im).polygon(c, fill=1)
        acc ^= np.asarray(im, dtype=bool)
    cov = acc.reshape(h, SUPER, w, SUPER).mean(axis=(1, 3))
    return (cov * 255 + 0.5).astype(np.uint8), x0, y0


def write_menu_fonts(pack, fonts=None):
    fonts = fonts or read_fonts()
    built = []
    for name, px in FONTS:
        f = fonts[name]
        k = px / EM
        ascent = (f.ascent / EM * px) if f.ascent else px * 0.8
        descent = (f.descent / EM * px) if f.descent else px * 0.25
        glyphs = []
        for b in range(32, 256):
            try:
                u = ord(bytes([b]).decode("cp1252"))
            except UnicodeDecodeError:
                continue
            gi = f.glyph_of.get(u)
            if gi is None:
                continue
            r = _raster(f.glyphs[gi], k)
            adv = int(round(f.advances[gi] * k * 16))
            if r is None:
                glyphs.append([b, None, 0, 0, adv])
            else:
                cov, gx, gy = r
                glyphs.append([b, cov, gx, int(round(gy + ascent)), adv])
        kerns = []
        for (a, c), adj in f.kerning.items():
            try:
                ba, bc = bytes(chr(a), "cp1252"), bytes(chr(c), "cp1252")
            except (UnicodeEncodeError, ValueError):
                continue
            v = int(round(adj * k * 16))
            if v:
                kerns.append((ba[0], bc[0], v))
        built.append((name, px, ascent, ascent + descent + 4.0, glyphs, kerns))
    # Shelves, tallest first; a solid block first of all
    items = [(g[1].shape[0], g[1].shape[1], fi, gi) for fi, b in enumerate(built) for gi, g in enumerate(b[4]) if g[1] is not None]
    items.sort(key=lambda t: -t[0])
    place, x, y, shelf = {}, 4 + 1, 0, 4
    for h, w, fi, gi in items:
        if x + w > SHEET_W:
            x, y, shelf = 0, y + shelf + 1, 0
        place[(fi, gi)] = (x, y)
        x += w + 1
        shelf = max(shelf, h)
    sheet_h = y + shelf + 1
    sheet_h = (sheet_h + 7) & ~7
    sheet = np.zeros((sheet_h, SHEET_W), dtype=np.uint8)
    sheet[0:4, 0:4] = 255
    for (fi, gi), (px_, py_) in place.items():
        cov = built[fi][4][gi][1]
        sheet[py_:py_ + cov.shape[0], px_:px_ + cov.shape[1]] = cov
    out = bytearray(struct.pack("<4sHHHHHH", b"SKFT", SKFT_VERSION, len(built), SHEET_W, sheet_h, 0, 0))
    for fi, (name, px, ascent, line_h, glyphs, kerns) in enumerate(built):
        nb = name.encode("latin1")
        out += struct.pack("<B", len(nb)) + nb + struct.pack("<fffHH", px, ascent, line_h, len(glyphs), len(kerns))
        for gi, (b, cov, gx, gy, adv) in enumerate(glyphs):
            if cov is None:
                out += struct.pack("<BBBbbBHHH", b, 0, 0, 0, 0, 0, 0, 0, adv)
            else:
                sx, sy = place[(fi, gi)]
                out += struct.pack("<BBBbbBHHH", b, cov.shape[1], cov.shape[0], max(-128, min(127, gx)),
                                   max(-128, min(127, gy)), 0, sx, sy, adv)
        for a, c, v in kerns:
            out += struct.pack("<BBh", a, c, v)
    out += sheet.tobytes()
    os.makedirs(os.path.join(pack, "ui"), exist_ok=True)
    with open(os.path.join(pack, "ui", "fonts.skfont"), "wb") as fh:
        fh.write(out)
    print(f"menu fonts: {len(built)} into a {SHEET_W} x {sheet_h} sheet ({len(out) // 1024} KB)")
    return sheet


def write_menu_strings(pack):
    """Skyrim's own menu words, as the game has them (interface\\translate_english.txt)."""
    from bsa import BSA
    from extract_textures import SKYRIM_DATA
    raw = BSA(os.path.join(SKYRIM_DATA, "Skyrim - Interface.bsa")).read("interface\\translate_english.txt")
    text = raw.decode("utf-16") if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else raw.decode("utf-8", "replace")
    lines = []
    for ln in text.splitlines():
        if "\t" not in ln or not ln.startswith("$"):
            continue
        key, words = ln.split("\t", 1)
        words = words.strip()
        if key.strip() and words:
            lines.append(f"{key.strip()}\t{words}")
    os.makedirs(os.path.join(pack, "ui"), exist_ok=True)
    with open(os.path.join(pack, "ui", "strings.txt"), "w", encoding="cp1252", errors="replace") as fh:
        fh.write("\n".join(lines) + "\n")
    print(f"menu words: {len(lines)}")


if __name__ == "__main__":
    import sys
    pack = sys.argv[1] if len(sys.argv) > 1 else "../pack"
    write_menu_fonts(pack)
    write_menu_strings(pack)
