#!/usr/bin/env python3
"""Lyric Float local server: serves the preview, reports what Spotify plays, fetches synced lyrics from LRCLIB.
Binds 127.0.0.1 only. Sends only artist/title/album/duration to lrclib.net. Lyrics are kept in memory. On the first start it downloads the plugin's fonts and space pictures once from the
Lyric Float GitHub release (fixed SHA-256) into the BakkesMod data folder. Otherwise the only thing written to disk is the current song's word atlas for other scripts (picture of the non-Latin words, see
bakkes/atlas/word_atlas.py) in the BakkesMod data folder, replaced on the next song."""
import hashlib, json, os, shutil, subprocess, sys, threading, time, urllib.parse, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
ROOT = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, "bakkes", "atlas"))
try: import word_atlas
except Exception: word_atlas = None
# BakkesMod data folder: Windows = %APPDATA%, Linux = the Rocket League (Steam/Proton) Wine prefix
DATA = os.environ.get("LYRICFLOAT_DATA") or (
    os.path.join(os.environ.get("APPDATA", ""), "bakkesmod", "bakkesmod", "data", "lyricfloat") if os.name == "nt" else
    os.path.expanduser("~/.local/share/Steam/steamapps/compatdata/252950/pfx/drive_c/users/steamuser/AppData/Roaming/bakkesmod/bakkesmod/data/lyricfloat"))
atlas = {"lrc": None, "id": ""}          # word atlas of the current lyrics (id = folder name under DATA)
atlas_lock = threading.Lock()

def atlas_id(lrc):
    """Folder name of the word atlas for these lyrics ("" while building or when not needed). Starts the build."""
    if not word_atlas or not lrc or not os.path.isdir(DATA): return ""
    with atlas_lock:
        if atlas["lrc"] == lrc: return atlas["id"]
        atlas["lrc"] = lrc; atlas["id"] = ""
    def work():
        name = "x" + hashlib.sha1(lrc.encode()).hexdigest()[:10]
        try: n = word_atlas.build(lrc, os.path.join(DATA, name))
        except Exception: n = 0
        with atlas_lock:
            if atlas["lrc"] != lrc: return
            atlas["id"] = name if n else ""
        for d in os.listdir(DATA):           # only the current song's atlas stays on disk
            if d.startswith("x") and d != name and len(d) == 11: shutil.rmtree(os.path.join(DATA, d), ignore_errors=True)
    threading.Thread(target=work, daemon=True).start()
    return ""
UA = {"User-Agent": "lyric-float-local/0.1"}
cache = {}
bridge = {}   # latest state from the Spotify (Spicetify) bridge, in memory only

# Fonts and space pictures are too big for the bakkesplugins.com upload, so they come from the GitHub release.
ASSET_URL = "https://github.com/ggfuchsi-oss/LyricFloat/releases/download/v1.1/LyricFloat-1.1.zip"
ASSET_SHA256 = "8377036445c453aa2d985e6cbcfc1912c653d52b2b73735facb54fa95ed107eb"
ASSET_PREFIX = "LyricFloat/bakkesmod/data/lyricfloat/"
ASSETS = ["font.png", "font.txt", "glow.png", "space/milkyway.png", "space/planets.png", "space/star.png", "e0/ring.png"] + \
    [f"{d}/{n}" for d in ("f0", "f1", "f2", "f3", "e0", "e1", "e2", "e3") for n in ("font.png", "font.txt", "glow.png")]

def ensure_assets():
    """Download the missing fonts/space pictures once. Writes assets.ok last: the plugin loads them when it sees that file."""
    if not os.path.isdir(os.path.dirname(os.path.dirname(DATA))):
        print("BakkesMod folder not found (%s): install BakkesMod and the plugin first." % os.path.dirname(os.path.dirname(DATA)), flush=True)
        return
    missing = [a for a in ASSETS if not os.path.isfile(os.path.join(DATA, a))]
    ok = os.path.join(DATA, "assets.ok")
    if not missing:
        if not os.path.exists(ok): open(ok, "w").close()
        return
    import io, zipfile
    print("First start: downloading fonts and space pictures (about 26 MB, only once) ...", flush=True)
    try:
        req = urllib.request.Request(ASSET_URL, headers=UA)
        buf = io.BytesIO()
        with urllib.request.urlopen(req, timeout=60) as r:
            while True:
                b = r.read(1 << 20)
                if not b: break
                buf.write(b)
                if buf.tell() > 60_000_000: raise ValueError("download too big")
        if hashlib.sha256(buf.getvalue()).hexdigest() != ASSET_SHA256: raise ValueError("download does not match the expected file")
        with zipfile.ZipFile(buf) as z:
            for a in missing:
                dst = os.path.join(DATA, *a.split("/"))
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                with open(dst + ".part", "wb") as f: f.write(z.read(ASSET_PREFIX + a))
                os.replace(dst + ".part", dst)
        open(ok, "w").close()
        print("Fonts and space pictures ready (%d files). If Rocket League is already running, they load in a few seconds." % len(missing), flush=True)
    except Exception as e:
        print("Could not download the fonts (%s). Check your internet and start the server again." % e, flush=True)

def bridge_now():
    """Fresh bridge state (< 3 s old) -> (status, position, artist, title, lrc) or None."""
    b = bridge
    if not b or time.time() - b.get("_recv", 0) > 3: return None
    pos = float(b.get("position", 0))
    if b.get("playing"): pos += time.time() - b["_recv"]
    return ("Playing" if b.get("playing") else "Paused", pos, b.get("artist", ""), b.get("title", ""), b.get("lrc", ""))

def pc(*args):
    """Linux without the Spicetify bridge: ask Spotify through playerctl. Elsewhere / not installed: nothing."""
    try: r = subprocess.run(["playerctl", "-p", "spotify", *args], capture_output=True, text=True, timeout=2)
    except Exception: return ""
    return r.stdout.strip()

def now():
    meta = pc("metadata", "--format", "{{artist}}\t{{title}}\t{{album}}\t{{mpris:length}}\t{{status}}")
    if not meta: return {}
    artist, title, album, length, status = (meta.split("\t") + [""] * 5)[:5]
    try: pos = float(pc("position") or 0)
    except ValueError: pos = 0.0
    return {"artist": artist, "title": title, "album": album,
            "length": (int(length) / 1e6) if length.isdigit() else 0, "position": pos, "status": status}

def get_json(url):
    try:
        with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=8) as r:
            return json.load(r)
    except Exception:
        return None

def lyrics(q):
    k = (q.get("artist", ""), q.get("title", ""))
    if k in cache: return cache[k]
    p = {"artist_name": k[0], "track_name": k[1]}
    if q.get("album"): p["album_name"] = q["album"]
    if q.get("duration"): p["duration"] = q["duration"]
    d = get_json("https://lrclib.net/api/get?" + urllib.parse.urlencode(p))
    synced = (d or {}).get("syncedLyrics")
    if not synced:
        res = get_json("https://lrclib.net/api/search?" + urllib.parse.urlencode({"artist_name": k[0], "track_name": k[1]})) or []
        synced = next((x.get("syncedLyrics") for x in res if x.get("syncedLyrics")), None)
    cache[k] = {"synced": synced}
    return cache[k]

class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send(self, code, body, ctype):
        self.send_response(code); self.send_header("Content-Type", ctype); self.send_header("Cache-Control", "no-store")
        self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        u = urllib.parse.urlparse(self.path); q = dict(urllib.parse.parse_qsl(u.query))
        if u.path in ("/", "/index.html"):
            self.send(200, open(os.path.join(ROOT, "index.html"), "rb").read(), "text/html; charset=utf-8")
        elif u.path == "/now":
            self.send(200, json.dumps(now()).encode(), "application/json")
        elif u.path == "/rl":
            # Plain text for the BakkesMod plugin: line 1 = status<TAB>position<TAB>artist<TAB>title, then the synced LRC.
            bn = bridge_now()
            if bn:
                st, pos, ar, ti, lrc = bn
                self.send(200, ("\t".join([st, "%.3f" % pos, ar, ti, atlas_id(lrc)]) + "\n" + lrc).encode(), "text/plain; charset=utf-8")
                return
            n = now()
            head = "\t".join([n.get("status", ""), "%.3f" % n.get("position", 0), n.get("artist", ""), n.get("title", "")]) if n else "Stopped\t0\t\t"
            body = ""
            if n and n.get("title"):
                body = lyrics({"artist": n["artist"], "title": n["title"], "album": n.get("album", ""),
                               "duration": str(round(n["length"])) if n.get("length") else ""}).get("synced") or ""
            self.send(200, (head + "\t" + atlas_id(body) + "\n" + body).encode(), "text/plain; charset=utf-8")
        elif u.path == "/lyrics":
            self.send(200, json.dumps(lyrics(q)).encode(), "application/json")
        else:
            self.send(404, b"not found", "text/plain")

def _cors(h):
    h.send_header("Access-Control-Allow-Origin", "*")
    h.send_header("Access-Control-Allow-Headers", "Content-Type")
    h.send_header("Access-Control-Allow-Private-Network", "true")

def do_OPTIONS(self):
    self.send_response(204); _cors(self); self.end_headers()

def do_POST(self):
    if urllib.parse.urlparse(self.path).path != "/bridge":
        self.send(404, b"not found", "text/plain"); return
    try:
        d = json.loads(self.rfile.read(min(int(self.headers.get("Content-Length", 0)), 2_000_000)) or b"{}")
    except Exception:
        self.send_response(400); _cors(self); self.end_headers(); return
    global bridge
    keep = bridge.get("lrc", "") if bridge.get("uri") == d.get("uri") and bridge.get("source") == d.get("source") else ""
    d["lrc"] = d.get("lrc") or keep
    d["_recv"] = time.time()
    bridge = d
    self.send_response(204); _cors(self); self.end_headers()

H.do_OPTIONS = do_OPTIONS
H.do_POST = do_POST

if __name__ == "__main__":
    print("Lyric Float server on http://127.0.0.1:%s  (keep this window open while you play)" % os.environ.get("PORT", 8765), flush=True)
    threading.Thread(target=ensure_assets, daemon=True).start()
    ThreadingHTTPServer(("127.0.0.1", int(os.environ.get("PORT", 8765))), H).serve_forever()
