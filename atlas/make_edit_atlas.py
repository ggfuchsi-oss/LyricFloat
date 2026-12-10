#!/usr/bin/env python3
"""Bake the "Edit style" atlas: tall heavy font (Anton) with a scratched-metal texture inside the letters.
Output dir gets: font.png (RGB = metal texture, A = glyph), glow.png (soft white halo, same layout),
font.txt (same format as make_atlas.py), ring.png (soft glow ring for the ball, hole in the middle).
The plugin tints these with SetColor, so white text shows the bare metal and a colour tints it."""
import sys, random
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageChops

FONT, OUT = sys.argv[1], sys.argv[2]
SIZE, PAD, W = 190, 30, 4096
random.seed(7)
cps = list(range(32, 127)) + list(range(160, 256)) + [0x2018, 0x2019, 0x201C, 0x201D, 0x2026, 0x2013, 0x2014]
f = ImageFont.truetype(FONT, SIZE)
cps = [c for c in cps if c == 32 or f.getbbox(chr(c))[2] > 0]
asc, desc = f.getmetrics()
cap = -f.getbbox("H", anchor="ls")[1]          # cap height in px

# layout pass
x = y = 0; rowh = 0; boxes = []
for cp in cps:
    l, t, r, b = f.getbbox(chr(cp), anchor="ls")
    if r <= l: l, t, r, b = 0, 0, 0, 0
    w, h = (r - l) + 2 * PAD, (b - t) + 2 * PAD
    if x + w > W: x = 0; y += rowh; rowh = 0
    boxes.append((cp, x, y, w, h, l, t))
    x += w; rowh = max(rowh, h)
H = ((y + rowh + 63) // 64) * 64

alpha = Image.new("L", (W, H), 0)
d = ImageDraw.Draw(alpha)
tex = Image.new("L", (W, H), 0)
rows = []

# grunge: blotchy noise at two scales + scratches, shared by every glyph (each glyph samples a random patch)
def noise(w, h, cell, blur):
    small = Image.effect_noise((max(1, w // cell), max(1, h // cell)), 64).resize((w, h), Image.BICUBIC)
    return small.filter(ImageFilter.GaussianBlur(blur))
GW, GH = 1024, 1024
grunge = ImageChops.multiply(noise(GW, GH, 12, 6), noise(GW, GH, 3, 1)).point(lambda v: min(255, int(v * 1.9)))
sc = Image.new("L", (GW, GH), 0); sd = ImageDraw.Draw(sc)
for _ in range(260):
    x0, y0 = random.randrange(GW), random.randrange(GH)
    ln = random.randrange(20, 160); ang = random.uniform(-0.5, 0.5)
    sd.line((x0, y0, x0 + ln, y0 + ln * ang), fill=random.randrange(90, 200), width=random.choice((1, 1, 2)))
sc = sc.filter(ImageFilter.GaussianBlur(0.6))

def chrome(v):
    # v: 0 at baseline, 1 at cap top. Bright top, dark band just under the middle, bright again, darker foot.
    import math
    return 0.86 + 0.14 * math.cos(v * 2.2 * math.pi + 0.3)

grad_cache = {}
for cp, x, y, w, h, l, t in boxes:
    ch = chr(cp)
    d.text((x + PAD - l, y + PAD - t), ch, font=f, fill=255, anchor="ls")
    adv = f.getlength(ch)
    rows.append(f"{cp} {x} {y} {w} {h} {l - PAD} {t - PAD} {adv:.2f}")
    if w <= 0 or h <= 0: continue
    base = y + PAD - t                       # baseline row in the atlas
    g = Image.new("L", (w, h))
    gp = g.load()
    for yy in range(h):
        v = (base - (y + yy)) / cap
        val = int(255 * max(0.35, min(1.0, chrome(max(-0.2, min(1.2, v))))))
        for xx in range(w): gp[xx, yy] = val
    px, py = random.randrange(GW - w if GW > w else 1), random.randrange(GH - h if GH > h else 1)
    gr = grunge.crop((px, py, px + w, py + h)); s = sc.crop((px, py, px + w, py + h))
    # darken by grunge (up to 30%) and scratches (up to 45%)
    # clean look: no grunge, no scratches (old dirty version: make_edit_atlas.grunge.py)
    tex.paste(g, (x, y))

# thin dark inner edge so letters read on bright scenes
edge = alpha.filter(ImageFilter.MinFilter(5))
rim = ImageChops.subtract(alpha, edge).point(lambda v: int(v * 0.30))
tex = ImageChops.subtract(tex, rim)

Image.merge("RGBA", (tex, tex, tex, alpha)).save(f"{OUT}/font.png", optimize=True)
glow = alpha.filter(ImageFilter.GaussianBlur(14)).point(lambda v: min(255, int(v * 2.4)))
white = Image.new("L", (W, H), 255)
Image.merge("RGBA", (white, white, white, glow)).save(f"{OUT}/glow.png", optimize=True)
open(f"{OUT}/font.txt", "w").write(f"size {SIZE} ascent {asc} descent {desc} w {W} h {H} cap {cap}\n" + "\n".join(rows) + "\n")

# ring.png: 512x512, ball edge at radius 0.25 of the size (so draw it 4x the ball radius wide)
import math
R = 512; ring = Image.new("L", (R, R), 0); rp = ring.load()
for yy in range(R):
    for xx in range(R):
        r = math.hypot(xx - R / 2 + 0.5, yy - R / 2 + 0.5) / R      # 0..0.7
        if r < 0.235: a = 0.0
        elif r < 0.25: a = (r - 0.235) / 0.015                    # crisp rim hugging the ball
        else: a = math.exp(-(r - 0.25) * 16)                       # soft fade outwards
        rp[xx, yy] = int(255 * max(0, min(1, a)))
wr = Image.new("L", (R, R), 255)
Image.merge("RGBA", (wr, wr, wr, ring)).save(f"{OUT}/ring.png", optimize=True)
print("glyphs", len(rows), "atlas", W, "x", H, "cap", cap)
