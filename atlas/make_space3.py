#!/usr/bin/env python3
"""Space world v3: white milky ways only (planets + star sprite reused from v2). Usage: make_space3.py OUT_DIR
planets.png 4096x2048, planet disc radius = 0.46 * 1024 px in every cell:
  saturn 0,0,2048,1024 (rings)  jupiter 2048,0  earth 3072,0
  neptune 0,1024  mars 1024,1024  moon 2048,1024  rose 3072,1024
nebula.png  4096x2048  domain-warped gas, dust lanes, embedded stars
milkyway.png 6144x1536  360 deg x 90 deg panorama (elevation +70 at the top, -20 at the bottom)
star.png    256x256    white star sprite: core, halo, 4 spikes (tinted in the plugin)"""
import sys, math
import numpy as np
from PIL import Image, ImageFilter

OUT = sys.argv[1]
F = np.float32
L = np.array([-0.62, -0.42, 0.66]); L /= np.linalg.norm(L)

# ---------------- noise on arbitrary coordinates (periodic in x when px is given) ----------------
PERM = {}
def _perm(seed):
    if seed not in PERM:
        r = np.random.default_rng(seed)
        PERM[seed] = (r.permutation(4096).astype(np.int64), r.random(4096).astype(F))
    return PERM[seed]

def noise(x, y, seed, px=None):
    p, v = _perm(seed)
    xi = np.floor(x).astype(np.int64); yi = np.floor(y).astype(np.int64)
    fx = (x - xi).astype(F); fy = (y - yi).astype(F)
    fx = fx * fx * fx * (fx * (fx * 6 - 15) + 10); fy = fy * fy * fy * (fy * (fy * 6 - 15) + 10)
    x0 = xi; x1 = xi + 1
    if px: x0 = x0 % px; x1 = x1 % px
    def h(a, b): return v[(p[a & 4095] + b) & 4095]
    a = h(x0, yi); b = h(x1, yi); c = h(x0, yi + 1); d = h(x1, yi + 1)
    return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy

def fbm(x, y, oct, seed, px=None, gain=0.5, ridged=False):
    o = np.zeros(np.shape(x), F); amp = 1.0; tot = 0.0; f = 1.0
    for i in range(oct):
        n = noise(x * f, y * f, seed + i * 31, px * int(f) if px else None)
        if ridged: n = 1 - np.abs(n * 2 - 1); n = n * n
        o += amp * n; tot += amp; amp *= gain; f *= 2
    return o / tot

def palette(stops, t):
    t = np.clip(t, 0, 1); xs = [s[0] for s in stops]
    return np.dstack([np.interp(t, xs, [s[1][k] for s in stops]).astype(F) for k in range(3)])

def sstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1); return t * t * (3 - 2 * t)


def splat(img, xs, ys, cols, sig):
    h, w = img.shape[:2]
    for s in np.unique(sig):
        m = sig == s; r = int(math.ceil(s * 3))
        k = np.arange(-r, r + 1); kx, ky = np.meshgrid(k, k)
        ker = np.exp(-(kx * kx + ky * ky) / (2 * s * s)).astype(F)
        for dy in range(-r, r + 1):
            for dx in range(-r, r + 1):
                wv = ker[dy + r, dx + r]
                if wv < 0.01: continue
                X = (xs[m] + dx) % w; Y = np.clip(ys[m] + dy, 0, h - 1)
                np.add.at(img, (Y, X), cols[m] * wv)

def white_cols(n, rng):
    """almost white: a faint cool or warm hint only"""
    t = rng.random(n)
    pal = np.array([[225, 232, 255], [242, 246, 255], [255, 255, 255], [255, 252, 244], [255, 244, 228]], F)
    return pal[np.clip((t * 5).astype(int), 0, 4)] / 255

# ---------------- milky ways panorama: 360 x 90 deg, top = +70 elevation ----------------
print("milkyway", flush=True)
h, w = 1536, 6144
y, x = np.mgrid[0:h, 0:w].astype(F)
lon = x / w; el = 70 - y / h * 90
U, V = lon * 24, el / 90 * 6
rgb = np.zeros((h, w, 3), F); dens_all = np.zeros((h, w), F); dark_all = np.zeros((h, w), F)
# band 1: the main milky way, a tilted great circle (smooth, no wave), bright core near lon 0.3
# band 2: a second, thinner and fainter one crossing it ("milky ways")
for (base, amp, ph, wid0, strength, core_lon, seed) in [(20, 16, 0.8, 10, 1.0, 0.30, 90), (28, 34, 2.2, 4, 0.38, 0.78, 190)]:
    centre = base + amp * np.sin(lon * 2 * math.pi + ph) + 2.5 * (fbm(lon * 6, lon * 0, 3, seed, px=6) - 0.5)
    wid = wid0 * (1 + 0.25 * np.sin(lon * 4 * math.pi + 2)) + wid0 * 0.6 * np.exp(-((lon - core_lon) / 0.07) ** 2)
    dd = (el - centre) / wid
    cloud = fbm(U + 0.5 * fbm(U * 2, V * 2, 4, seed + 1, px=48), V, 7, seed + 2, px=24)
    glow = np.exp(-dd * dd * 1.4) * (0.35 + 0.8 * cloud)
    glow = glow * (1 + 0.9 * np.exp(-((lon - core_lon) / 0.05) ** 2) * np.exp(-dd * dd * 3))
    lane = fbm(U * 0.75 + 0.8 * cloud, V * 1.6, 6, seed + 3, px=18, ridged=True)   # 24*0.75=18: wraps, no seam
    dark = sstep(0.45, 0.85, lane) * np.exp(-((dd - 0.05) / 0.4) ** 2) * 0.7
    glow = glow * (1 - dark) * strength
    warm = np.exp(-((lon - core_lon) / 0.08) ** 2) * np.exp(-dd * dd * 2) * 0.6
    gcol = np.array([225, 230, 245], F) * (1 - warm)[..., None] + np.array([255, 238, 210], F) * warm[..., None]
    rgb += gcol * (glow * 0.6)[..., None]
    dens_all = np.maximum(dens_all, np.exp(-dd * dd * 1.2) * strength); dark_all = np.maximum(dark_all, dark)
# white star dots: dense in the bands, a sprinkle everywhere
rng = np.random.default_rng(94)
n = 160000
sx = rng.integers(0, w, n); sy = rng.integers(0, h, n)
keep = rng.random(n) < (dens_all[sy, sx] * (1 - dark_all[sy, sx]) * 0.9 + 0.06); sx, sy = sx[keep], sy[keep]
st = np.zeros((h, w, 3), F)
br = rng.random(len(sx)) ** 4
splat(st, sx, sy, white_cols(len(sx), rng) * (0.25 + 1.4 * br)[:, None], np.where(br > 0.7, 0.9, 0.55).astype(F))
rgb = rgb + st * 255
lum = np.clip(rgb.max(axis=2) / 255, 0, 1)
a = np.clip(lum * 1.1, 0, 1) * sstep(-20, -12, el) * sstep(70, 62, el)
rgbn = np.clip(rgb / np.maximum(lum, 1e-3)[..., None], 0, 255)
Image.fromarray(np.dstack([rgbn, a[..., None] * 255]).astype(np.uint8), "RGBA").save(f"{OUT}/milkyway.png", optimize=True)
Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).resize((3072, 768)).save(f"{OUT}/prev_milkyway.jpg", quality=88)
print("ok")
