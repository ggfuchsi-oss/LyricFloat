#!/usr/bin/env python3
"""Bake a smooth glyph atlas for Lyric Float: crisp glyphs + a blurred glow copy, same layout.
Output: font.png, glow.png (white + alpha), font.txt (one glyph per line: cp u v w h ox oy adv)."""
import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter
FONT, OUT = sys.argv[1], sys.argv[2]
SIZE, PAD, W, H = 112, 26, 4096, 2048
cps = list(range(32, 127)) + list(range(160, 256)) + list(range(0x400, 0x460)) + [0x2018, 0x2019, 0x201C, 0x201D, 0x2026, 0x2013, 0x2014]
f = ImageFont.truetype(FONT, SIZE)
asc, desc = f.getmetrics()
crisp = Image.new("L", (W, H), 0)
d = ImageDraw.Draw(crisp)
x = y = 0; rowh = 0; rows = []
for cp in cps:
    ch = chr(cp)
    adv = f.getlength(ch)
    l, t, r, b = f.getbbox(ch, anchor="ls")  # relative to pen at baseline
    if r <= l: l, t, r, b = 0, 0, 0, 0
    w, h = (r - l) + 2 * PAD, (b - t) + 2 * PAD
    if x + w > W: x = 0; y += rowh; rowh = 0
    if y + h > H: sys.exit("atlas full")
    d.text((x + PAD - l, y + PAD - t), ch, font=f, fill=255, anchor="ls")
    rows.append(f"{cp} {x} {y} {w} {h} {l - PAD} {t - PAD} {adv:.2f}")
    x += w; rowh = max(rowh, h)
H = ((y + rowh + 63) // 64) * 64          # crop to what is used (less video memory)
crisp = crisp.crop((0, 0, W, H))
glow = crisp.filter(ImageFilter.GaussianBlur(11)).point(lambda v: min(255, int(v * 2.6)))
white = Image.new("L", (W, H), 255)
Image.merge("RGBA", (white, white, white, crisp)).save(f"{OUT}/font.png", optimize=True)
Image.merge("RGBA", (white, white, white, glow)).save(f"{OUT}/glow.png", optimize=True)
open(f"{OUT}/font.txt", "w").write(f"size {SIZE} ascent {asc} descent {desc} w {W} h {H}\n" + "\n".join(rows) + "\n")
print("glyphs", len(rows), "rows used to y", y + rowh)
