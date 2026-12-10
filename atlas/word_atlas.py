#!/usr/bin/env python3
"""Per-song word atlas for words the edit font (Anton) cannot draw: Cyrillic, Greek, Arabic, Hebrew, Hindi, Thai,
Korean, Chinese, Japanese, ... any script a font on this PC has.

Each such word is rendered WHOLE (real text shaping: Arabic joining, right-to-left, Indic conjuncts) with the
same metal look as the edit atlas, then cut into as many vertical slices as the word has letters. Each slice is
a glyph on a private-use code point (U+F0000 up), so the plugin draws the word with its normal letter loop and
the word keeps its length (emphasis, type-on effect).

Output dir: font.png, glow.png, font.txt (same format as make_edit_atlas.py, cap = Anton's cap) and words.txt:
    "<hex cp>,<hex cp>,...<TAB><slice cp> <slice cp> ..."   (key = the word's code points after punctuation strip)
Only words that need it are rendered; an all-English song makes no atlas."""
import math, os, re, subprocess, unicodedata
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageChops
from fontTools.ttLib import TTFont

HERE = os.path.dirname(os.path.abspath(__file__))
ANTON = os.path.join(HERE, "fonts", "Anton-Regular.ttf")
NOTO = "/usr/share/fonts/noto"
SIZE, CAP, PAD, W, PUA0 = 190, 164, 30, 4096, 0xF0000
EDIT_CPS = set(range(32, 127)) | set(range(160, 256)) | {0x2018, 0x2019, 0x201C, 0x201D, 0x2026, 0x2013, 0x2014}
PUNCT = set(map(ord, ',.!?;:"()')) | {0x201C, 0x201D, 0x2026}
SCRIPT_FONTS = ["NotoSans-Black", "NotoSansArabic-Black", "NotoSansHebrew-Black", "NotoSansDevanagari-Black",
                "NotoSansBengali-Black", "NotoSansTamil-Black", "NotoSansTelugu-Black", "NotoSansKannada-Black",
                "NotoSansMalayalam-Black", "NotoSansGujarati-Black", "NotoSansGurmukhi-Black", "NotoSansThai-Black",
                "NotoSansLao-Black", "NotoSansKhmer-Black", "NotoSansMyanmar-Black", "NotoSansSinhala-Black",
                "NotoSansGeorgian-Black", "NotoSansArmenian-Black", "NotoSansEthiopic-Black"]
SCRIPT_FONTS = [p for p in (os.path.join(NOTO, n + ".ttf") for n in SCRIPT_FONTS) if os.path.exists(p)]
if os.name == "nt":                             # Windows: the fonts every Windows 10/11 has
    WF = os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts")
    SCRIPT_FONTS += [p for p in (os.path.join(WF, n) for n in ("arialbd.ttf", "seguibl.ttf", "Nirmala.ttc", "leelauib.ttf",
                     "malgunbd.ttf", "YuGothB.ttc", "msyhbd.ttc", "msjhbd.ttc", "ebrima.ttf", "seguisym.ttf")) if os.path.exists(p)]
# reference letter per script and how tall it should stand compared to Anton's capitals
REF = [((0x0600, 0x06FF), "ا", 0.95), ((0x0590, 0x05FF), "ה", 0.80), ((0x0900, 0x097F), "क", 0.92),
       ((0x0980, 0x09FF), "ক", 0.92), ((0x0E00, 0x0E7F), "ก", 0.72), ((0x10A0, 0x10FF), "ა", 0.72),
       ((0x3040, 0x30FF), "国", 1.02), ((0x3400, 0x9FFF), "国", 1.02), ((0xAC00, 0xD7AF), "한", 1.02)]
RTL = ((0x0590, 0x08FF), (0xFB1D, 0xFDFF), (0xFE70, 0xFEFF))

from PIL import features
LAYOUT = ImageFont.Layout.RAQM if features.check("raqm") else ImageFont.Layout.BASIC   # no raqm: Arabic/Hindi unjoined
_cmap, _fc, _fonts = {}, {}, {}
def cmap(path):
    if path not in _cmap:
        try: _cmap[path] = set(TTFont(path, lazy=True, fontNumber=0).getBestCmap())
        except Exception: _cmap[path] = set()
    return _cmap[path]

def fc_font(cp):
    """Any installed font that has this character (heaviest fontconfig can find)."""
    if cp not in _fc:
        try:
            p = subprocess.run(["fc-match", "-f", "%{file}", ":charset=%x:weight=210" % cp], capture_output=True, text=True, timeout=3).stdout
        except Exception: p = ""
        _fc[cp] = p if p and os.path.exists(p) and cp in cmap(p) else None
    return _fc[cp]

def font(path, size):
    k = (path, size)
    if k not in _fonts: _fonts[k] = ImageFont.truetype(path, size, layout_engine=LAYOUT)
    return _fonts[k]

def pick_font(cps):
    for p in [ANTON] + SCRIPT_FONTS:
        if all(c in cmap(p) for c in cps): return p
    for c in cps:
        if c not in cmap(ANTON):
            p = fc_font(c)
            if p and all(c in cmap(p) or c in cmap(ANTON) for c in cps): return p
    return None                                 # no font on this PC has these letters: skip the word

def ref_height(path, ch):
    f = font(path, SIZE)
    l, t, r, b = f.getbbox(ch, anchor="ls")
    return max(1, b - t) if ch != "H" else max(1, -t)

def scale_for(path, text):
    for (a, b), ch, k in REF:
        if any(a <= ord(c) <= b for c in text) and ord(ch) in cmap(path):
            return CAP * k / ref_height(path, ch)
    if ord("H") in cmap(path) and any(c.isupper() for c in text):
        return CAP / ref_height(path, "H")
    f = font(path, SIZE); l, t, r, b = f.getbbox(text, anchor="ls")      # unknown script: word as tall as a capital
    return CAP / max(1, -t)

def chrome(v):
    return 0.86 + 0.14 * math.cos(v * 2.2 * math.pi + 0.3)

def words_of(lrc):
    out = []
    for row in lrc.splitlines():
        text = re.sub(r"^(\[[^\]]*\])+", "", row.strip())
        text = re.sub(r"<\d+:\d+(?:\.\d+)?>", " ", text)
        for w in text.split(" "):
            cps = [ord(c) for c in w]
            while cps and cps[-1] in PUNCT: cps.pop()
            while cps and cps[0] in PUNCT: cps.pop(0)
            if cps and any(c not in EDIT_CPS for c in cps): out.append(cps)
    return out

def build(lrc, out_dir):
    """Render the song's non-Latin words into out_dir. Returns the number of words (0 = nothing written)."""
    seen, todo = set(), []
    for cps in words_of(lrc):
        k = "".join("%x," % c for c in cps)
        if k not in seen: seen.add(k); todo.append((k, cps))
    if not todo: return 0
    imgs = []                                   # (key, n slices, L image, adv, ox, oy)
    for k, cps in todo[:400]:
        text = "".join(map(chr, cps)).upper()
        path = pick_font(cps)
        if not path: continue
        if any(0x370 <= c <= 0x3FF for c in cps):            # Greek capitals drop the accents
            text = "".join(ch for ch in unicodedata.normalize("NFD", text) if unicodedata.category(ch) != "Mn")
        rtl = any(a <= c <= b for c in cps for a, b in RTL)
        sx = 1.0 if path == ANTON else 0.80 if path.endswith("NotoSans-Black.ttf") else 0.92
        try:
            f = font(path, max(8, round(SIZE * scale_for(path, text))))
            kw = {"direction": "rtl"} if rtl else {}
            l, t, r, b = f.getbbox(text, anchor="ls", **kw)
            if r <= l: continue
            im = Image.new("L", (r - l + 2 * PAD, b - t + 2 * PAD), 0)
            ImageDraw.Draw(im).text((PAD - l, PAD - t), text, font=f, fill=255, anchor="ls", **kw)
            adv = f.getlength(text, **kw)
        except Exception:
            continue
        if sx != 1.0:
            im = im.resize((max(1, round(im.width * sx)), im.height), Image.LANCZOS)
            adv *= sx; l *= sx
        n = max(1, min(len(cps), im.width))
        imgs.append((k, n, im, adv, l - PAD, t - PAD))
    if not imgs: return 0
    # pack rows
    x = y = rowh = 0; place = []
    for it in imgs:
        im = it[2]
        if x + im.width > W: x = 0; y += rowh; rowh = 0
        place.append((x, y)); x += im.width; rowh = max(rowh, im.height)
    H = ((y + rowh + 63) // 64) * 64
    alpha = Image.new("L", (W, H), 0); tex = Image.new("L", (W, H), 0)
    rows, words, cp = [], [], PUA0
    for (k, n, im, adv, ox, oy), (px, py) in zip(imgs, place):
        alpha.paste(im, (px, py))
        base = -oy                              # baseline row inside the word image
        g = Image.new("L", im.size); gp = g.load()
        for yy in range(im.height):
            val = int(255 * max(0.35, min(1.0, chrome(max(-0.2, min(1.2, (base - yy) / CAP))))))
            for xx in range(im.width): gp[xx, yy] = val
        tex.paste(g, (px, py))
        sw = math.ceil(im.width / n); slices = []
        for i in range(n):
            u = i * sw; w = min(sw, im.width - u)
            if w <= 0: break
            a = sw if i < n - 1 else adv - sw * (n - 1)
            rows.append(f"{cp} {px + u} {py} {w} {im.height} {ox:.2f} {oy} {a:.2f}")
            slices.append(str(cp)); cp += 1
        words.append(k + "\t" + " ".join(slices))
    edge = alpha.filter(ImageFilter.MinFilter(5))
    tex = ImageChops.subtract(tex, ImageChops.subtract(alpha, edge).point(lambda v: int(v * 0.30)))
    os.makedirs(out_dir, exist_ok=True)
    Image.merge("RGBA", (tex, tex, tex, alpha)).save(os.path.join(out_dir, "font.png"), optimize=True)
    glow = alpha.filter(ImageFilter.GaussianBlur(14)).point(lambda v: min(255, int(v * 2.4)))
    white = Image.new("L", (W, H), 255)
    Image.merge("RGBA", (white, white, white, glow)).save(os.path.join(out_dir, "glow.png"), optimize=True)
    open(os.path.join(out_dir, "words.txt"), "w", encoding="utf-8").write("\n".join(words) + "\n")
    # font.txt last: the plugin only loads a folder once this file exists
    open(os.path.join(out_dir, "font.txt"), "w").write(f"size {SIZE} ascent 224 descent 63 w {W} h {H} cap {CAP}\n" + "\n".join(rows) + "\n")
    return len(words)

if __name__ == "__main__":
    import sys
    print(build(open(sys.argv[1], encoding="utf-8").read(), sys.argv[2]))
