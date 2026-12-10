#!/usr/bin/env python3
"""Bake the space world: planets.png (atlas of lit planets, light from the upper left) and nebula.png.
Usage: make_space.py OUT_DIR
planets.png 2048x1024, cells (x, y, w, h), planet disc radius = 0.46 * 512 px in every cell:
  saturn 0,0,1024,512 (rings)   jupiter 1024,0   earth 1536,0
  neptune 0,512   mars 512,512   moon 1024,512   rose (pink gas giant) 1536,512"""
import sys, math
import numpy as np
from PIL import Image, ImageFilter

OUT = sys.argv[1]
rng = np.random.default_rng(11)
S, R = 512, 0.46 * 512
L = np.array([-0.62, -0.42, 0.66]); L /= np.linalg.norm(L)

def vnoise(shape, cells, seed):
    g = np.random.default_rng(seed).random((cells[0] + 3, cells[1] + 3))
    h, w = shape
    ys = np.linspace(0, cells[0], h, endpoint=False); xs = np.linspace(0, cells[1], w, endpoint=False)
    y0 = ys.astype(int); x0 = xs.astype(int); fy = ys - y0; fx = xs - x0
    fy = fy * fy * (3 - 2 * fy); fx = fx * fx * (3 - 2 * fx)
    a = g[y0][:, x0]; b = g[y0][:, x0 + 1]; c = g[y0 + 1][:, x0]; d = g[y0 + 1][:, x0 + 1]
    return (a * (1 - fx) + b * fx) * (1 - fy)[:, None] + (c * (1 - fx) + d * fx) * fy[:, None]

def fbm(shape, base, octaves, seed):
    o = np.zeros(shape); amp = 1; tot = 0
    for i in range(octaves):
        o += amp * vnoise(shape, (base[0] * 2 ** i, base[1] * 2 ** i), seed + i); tot += amp; amp *= 0.5
    return o / tot

def sample(tex, u, v):
    """tex HxW(x3), u lon 0..1, v lat 0..1 -> nearest sample"""
    h, w = tex.shape[:2]
    return tex[np.clip((v * (h - 1)).astype(int), 0, h - 1), np.clip((u * (w - 1)).astype(int), 0, w - 1)]

def sphere(w, h, cx, cy, tilt=0.0):
    y, x = np.mgrid[0:h, 0:w].astype(float)
    nx = (x + 0.5 - cx) / R; ny = (y + 0.5 - cy) / R
    d = np.sqrt(nx * nx + ny * ny)
    nz = np.sqrt(np.clip(1 - d * d, 0, 1))
    ct, st = math.cos(tilt), math.sin(tilt)
    tx, ty = nx * ct + ny * st, -nx * st + ny * ct          # planet frame (tilted)
    lat = np.arcsin(np.clip(-ty, -1, 1)); lon = np.arctan2(tx, nz)
    lam = np.clip(nx * L[0] + ny * L[1] + nz * L[2], 0, 1)
    edge = np.clip((1 - d) * R + 0.5, 0, 1)
    return dict(nx=nx, ny=ny, d=d, nz=nz, lat=lat, lon=lon, lam=lam, edge=edge, u=(lon / math.pi + 1) / 2, v=(1 - lat / (math.pi / 2)) / 2)

def light(sp, col, limb=0.4, amb=0.03, spec=0.0):
    sh = amb + (1 - amb) * sp["lam"] ** 0.85
    sh = sh * ((1 - limb) + limb * sp["nz"] ** 0.6)
    out = col * sh[..., None]
    if spec:
        hv = L + np.array([0, 0, 1.0]); hv /= np.linalg.norm(hv)
        s = np.clip(sp["nx"] * hv[0] + sp["ny"] * hv[1] + sp["nz"] * hv[2], 0, 1) ** 40 * spec
        out = out + s[..., None] * 255
    return out

def atmosphere(sp, rgb, strength, width):
    """glow outside the disc + bright rim on the lit side"""
    d, nx, ny = sp["d"], sp["nx"], sp["ny"]
    side = np.clip(0.35 + 0.65 * ((nx * L[0] + ny * L[1]) / np.maximum(d, 1e-3) * 0.5 + 0.5), 0, 1)
    out_a = np.where(d > 1, np.exp(-(d - 1) * R / width) * strength * side, 0)
    rim = np.where(d <= 1, np.exp(-(1 - d) * R / (width * 0.6)) * strength * 0.8 * side, 0)
    return out_a, rim

def compose(sp, col, atm_rgb, atm_s, atm_w):
    oa, rim = atmosphere(sp, atm_rgb, atm_s, atm_w)
    a = sp["edge"]
    rgb = col * (1 - rim[..., None]) + np.array(atm_rgb) * rim[..., None]
    A = np.clip(a + oa * (1 - a), 0, 1)
    rgb = np.where((a > 0)[..., None], rgb, np.array(atm_rgb))
    rgb = (rgb * a[..., None] + np.array(atm_rgb) * (oa * (1 - a))[..., None]) / np.maximum(A, 1e-4)[..., None]
    return np.dstack([np.clip(rgb, 0, 255), A * 255]).astype(np.uint8)

def palette(stops, t):
    t = np.clip(t, 0, 1); xs = [s[0] for s in stops]
    return np.dstack([np.interp(t, xs, [s[1][k] for s in stops]) for k in range(3)])

def gas(sp, stops, seed, turb=0.06, freq=1.0, spot=None):
    n = fbm((256, 512), (3, 6), 4, seed)
    v = sp["v"] + (sample(n, sp["u"], sp["v"]) - 0.5) * turb
    t = 0.5 + 0.5 * np.sin(v * math.pi * 14 * freq + np.sin(v * 37 * freq) * 1.4) * (0.6 + 0.4 * np.sin(v * 5.3))
    t = t * 0.85 + sample(fbm((256, 512), (8, 32), 3, seed + 9), sp["u"], sp["v"]) * 0.15
    col = palette(stops, t)
    if spot:
        su, sv, rad, c = spot
        dd = np.sqrt(((sp["u"] - su) * 2.2) ** 2 + (sp["v"] - sv) ** 2) / rad
        f = np.clip(1 - dd, 0, 1) ** 0.7
        col = col * (1 - f[..., None]) + np.array(c) * f[..., None]
    return col

cells = {}
# --- saturn (with rings) ---
w, h = 1024, 512; cx, cy = 512, 256; tilt = 0.32
sp = sphere(w, h, cx, cy, tilt)
col = gas(sp, [(0, (196, 160, 104)), (0.4, (226, 200, 150)), (0.7, (240, 222, 178)), (1, (205, 172, 118))], 3, 0.03, 0.8)
planet = compose(sp, light(sp, col, 0.5), (255, 220, 170), 0.25, 9).astype(float)
y, x = np.mgrid[0:h, 0:w].astype(float)
rx, ry = (x + 0.5 - cx) / R, (y + 0.5 - cy) / R
ct, st = math.cos(tilt), math.sin(tilt)
px, py = rx * ct + ry * st, -rx * st + ry * ct
open_k = 0.30
rr = np.sqrt(px * px + (py / open_k) ** 2)
prof = np.interp(rr, [1.22, 1.3, 1.45, 1.62, 1.78, 1.92, 1.95, 2.02, 2.05, 2.2, 2.28, 2.3],
                 [0, 0.35, 0.55, 0.9, 0.95, 0.8, 0.05, 0.05, 0.7, 0.6, 0.3, 0])
prof = prof * (0.82 + 0.18 * np.sin(rr * 90) * np.sin(rr * 37))
rcol = palette([(0, (150, 128, 100)), (0.5, (225, 205, 165)), (1, (245, 232, 200))], (rr - 1.2) / 1.1)
rlight = 0.55 + 0.45 * np.clip(-px * 0.6 - py * 0.3 + 0.5, 0, 1)
# planet's shadow falls on the rings behind it, away from the light
shadow = (py < 0) & (np.abs(px - (-L[0]) * 0.0) < 1.0) & (px > -0.2) & (rr > 1.2)
rlight = np.where(shadow, rlight * 0.25, rlight)
ring = np.dstack([rcol[..., k] * rlight for k in range(3)] + [prof * 230])
front = py > 0                                              # near half of the ring (lower on screen)
pa = planet[..., 3] / 255
behind = (~front) & (sp["d"] < 1)
ra = np.where(behind, 0, ring[..., 3] / 255)
# ring over planet where front; planet over ring where behind
out = np.zeros((h, w, 4))
# order: back ring, planet, front ring
back_a = np.where(front, 0, ra); front_a = np.where(front, ra, 0)
def over(dst, rgb, a):
    A = a + dst[..., 3] * (1 - a)
    c = (rgb * a[..., None] + dst[..., :3] * (dst[..., 3] * (1 - a))[..., None]) / np.maximum(A, 1e-4)[..., None]
    return np.dstack([c, A])
dst = np.zeros((h, w, 4))
dst = over(dst, ring[..., :3], back_a)
dst = over(dst, planet[..., :3], pa)
# ring shadow on the planet: a thin dark band just above the front ring
band = (sp["d"] < 1) & (np.abs(rr - 1.7) < 0.45) & (py < 0) & (py > -0.25)
dst[..., :3] = np.where(band[..., None], dst[..., :3] * 0.55, dst[..., :3])
dst = over(dst, ring[..., :3], front_a)
cells["saturn"] = np.dstack([dst[..., :3], dst[..., 3] * 255]).astype(np.uint8)

# --- jupiter ---
sp = sphere(S, S, 256, 256, 0.05)
col = gas(sp, [(0, (150, 95, 65)), (0.3, (205, 150, 105)), (0.55, (238, 215, 185)), (0.8, (200, 140, 95)), (1, (245, 230, 210))], 5, 0.08, 1.0,
          spot=(0.62, 0.62, 0.07, (200, 90, 60)))
cells["jupiter"] = compose(sp, light(sp, col, 0.45), (255, 215, 175), 0.22, 8)

# --- earth ---
sp = sphere(S, S, 256, 256, 0.4)
land = sample(fbm((512, 1024), (4, 8), 6, 21), sp["u"], sp["v"])
cl = sample(fbm((512, 1024), (5, 14), 6, 33), sp["u"], sp["v"])
ocean = palette([(0, (10, 40, 110)), (1, (30, 90, 170))], sp["nz"])
ground = palette([(0, (40, 110, 50)), (0.5, (95, 130, 60)), (1, (160, 140, 95))], (land - 0.55) * 4)
col = np.where((land > 0.55)[..., None], ground, ocean)
ice = np.clip((np.abs(sp["lat"]) - 1.18 + (land - 0.5) * 0.3) * 6, 0, 1)
col = col * (1 - ice[..., None]) + np.array([235, 240, 250]) * ice[..., None]
cf = np.clip((cl - 0.5) * 3.2, 0, 0.9)
col = col * (1 - cf[..., None]) + 245 * cf[..., None]
cells["earth"] = compose(sp, light(sp, col, 0.3, spec=0.25), (120, 180, 255), 0.55, 11)

# --- neptune ---
sp = sphere(S, S, 256, 256, 0.15)
col = gas(sp, [(0, (30, 70, 190)), (0.5, (55, 110, 225)), (1, (90, 150, 240))], 8, 0.05, 0.6, spot=(0.42, 0.62, 0.06, (20, 40, 120)))
cells["neptune"] = compose(sp, light(sp, col, 0.35), (120, 170, 255), 0.45, 10)

# --- mars ---
sp = sphere(S, S, 256, 256, 0.1)
n = sample(fbm((512, 1024), (5, 10), 6, 41), sp["u"], sp["v"])
col = palette([(0, (110, 45, 25)), (0.45, (185, 85, 45)), (0.7, (215, 120, 70)), (1, (235, 160, 110))], n * 1.3 - 0.15)
cap = np.clip((sp["lat"] - 1.22 + (n - 0.5) * 0.25) * 7, 0, 1)
col = col * (1 - cap[..., None]) + np.array([240, 235, 230]) * cap[..., None]
cells["mars"] = compose(sp, light(sp, col, 0.25), (255, 160, 120), 0.2, 7)

# --- moon ---
sp = sphere(S, S, 256, 256, 0)
n = sample(fbm((512, 1024), (6, 12), 6, 51), sp["u"], sp["v"])
g = 120 + 90 * n
mare = sample(fbm((256, 512), (3, 6), 3, 57), sp["u"], sp["v"]) > 0.6
g = np.where(mare, g * 0.62, g)
cr = np.random.default_rng(5)
for _ in range(70):
    u0, v0, rad = cr.random(), 0.15 + cr.random() * 0.7, 0.008 + cr.random() ** 3 * 0.06
    dd = np.sqrt(((sp["u"] - u0) * 2) ** 2 + (sp["v"] - v0) ** 2) / rad
    g = np.where(dd < 1, g * (0.72 + 0.2 * dd), g)
    g = np.where((dd >= 1) & (dd < 1.25), g * 1.12, g)
col = np.dstack([g * 1.0, g * 0.98, g * 0.95])
cells["moon"] = compose(sp, light(sp, col, 0.1), (220, 220, 230), 0.08, 5)

# --- rose: pink alien gas giant ---
sp = sphere(S, S, 256, 256, -0.25)
col = gas(sp, [(0, (120, 40, 110)), (0.35, (215, 90, 160)), (0.65, (250, 170, 200)), (1, (170, 70, 170))], 13, 0.1, 1.3)
cells["rose"] = compose(sp, light(sp, col, 0.45), (255, 140, 220), 0.4, 10)

atlas = np.zeros((1024, 2048, 4), np.uint8)
for name, (x0, y0) in {"saturn": (0, 0), "jupiter": (1024, 0), "earth": (1536, 0), "neptune": (0, 512),
                       "mars": (512, 512), "moon": (1024, 512), "rose": (1536, 512)}.items():
    c = cells[name]; atlas[y0:y0 + c.shape[0], x0:x0 + c.shape[1]] = c
Image.fromarray(atlas, "RGBA").save(f"{OUT}/planets.png", optimize=True)

# --- nebula: soft coloured clouds, fading out to the edges ---
h, w = 1024, 2048
n1 = fbm((h, w), (3, 6), 6, 71); n2 = fbm((h, w), (4, 8), 6, 83); n3 = fbm((h, w), (6, 12), 5, 97)
y, x = np.mgrid[0:h, 0:w].astype(float)
vig = np.clip(1 - (np.abs(x / w - 0.5) * 2) ** 2, 0, 1) * np.clip(1 - (np.abs(y / h - 0.5) * 2) ** 2, 0, 1)
dens = np.clip((n1 - 0.36) * 2.3, 0, 1) ** 1.3 * vig
c = palette([(0, (60, 40, 160)), (0.45, (150, 50, 190)), (0.75, (240, 80, 160)), (1, (80, 180, 255))], n2 * 1.3 - 0.1)
dark = np.clip((n3 - 0.55) * 3, 0, 0.8)                        # dust lanes
a = np.clip(dens * (1 - dark) * 1.1, 0, 0.9)
c = np.clip(c * 1.25 + 20, 0, 255)
Image.fromarray(np.dstack([c[..., 0], c[..., 1], c[..., 2], a * 255]).astype(np.uint8), "RGBA").save(f"{OUT}/nebula.png", optimize=True)
print("ok")
