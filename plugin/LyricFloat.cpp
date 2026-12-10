#include <set>
#include <array>
// Lyric Float: synced Spotify lyrics floating in the Rocket League arena (offline / no-EAC only).
// Reads http://127.0.0.1:8765/rl from the local Linux lyric server (Wine shares localhost):
//   line 1: status \t position \t artist \t title     then the synced LRC text.
// Lyrics live only in memory; nothing is written to disk.
#include "bakkesmod/plugin/bakkesmodplugin.h"
#include "bakkesmod/wrappers/canvaswrapper.h"
#include "bakkesmod/wrappers/GameWrapper.h"
#include "bakkesmod/wrappers/GameEvent/ServerWrapper.h"
#include "bakkesmod/wrappers/GameObject/BallWrapper.h"
#include "bakkesmod/wrappers/GameObject/CarWrapper.h"
#include "bakkesmod/wrappers/GameObject/CameraWrapper.h"
#include "bakkesmod/wrappers/http/HttpWrapper.h"
#include "bakkesmod/wrappers/ReplayServerWrapper.h"
#include "bakkesmod/wrappers/arraywrapper.h"
#include "bakkesmod/wrappers/ImageWrapper.h"
#include <fstream>
#include <ctime>
#include <memory>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <functional>
#include <cctype>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include "octane_mesh.h"

namespace {

double nowSec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

struct Line {
    double t = 0, end = 0;
    std::string text;
    std::vector<std::pair<size_t, size_t>> words; // [start, len) byte spans
    std::vector<double> wordT;                    // when each word starts
    bool hook = false;
    bool repeat = false;   // this exact line was already sung earlier in the song
    int idx = 0;
};

std::string normalize(const std::string& s) {
    std::string o; bool sp = false;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c >= 0x80) { o += (char)std::tolower(c); sp = false; }
        else if (std::isspace(c)) { if (!sp && !o.empty()) o += ' '; sp = true; }
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}

std::vector<Line> parseLRC(const std::string& lrc) {
    std::vector<Line> out;
    std::istringstream in(lrc);
    std::string row;
    while (std::getline(in, row)) {
        if (!row.empty() && row.back() == '\r') row.pop_back();
        std::vector<double> stamps; size_t p = 0;
        while (p < row.size() && row[p] == '[') {
            size_t q = row.find(']', p); if (q == std::string::npos) break;
            int m = 0; double s = 0;
            if (sscanf(row.substr(p + 1, q - p - 1).c_str(), "%d:%lf", &m, &s) == 2) stamps.push_back(m * 60 + s);
            p = q + 1;
        }
        std::string text = row.substr(std::min(p, row.size()));
        // Enhanced LRC from the Spotify bridge: "<mm:ss.xx>word <mm:ss.xx>word" = real word timing.
        std::vector<double> wt;
        if (text.find('<') != std::string::npos) {
            std::string plain; size_t i = 0;
            while (i < text.size()) {
                if (text[i] == '<') {
                    size_t q = text.find('>', i); int m = 0; double sec = 0;
                    if (q != std::string::npos && sscanf(text.substr(i + 1, q - i - 1).c_str(), "%d:%lf", &m, &sec) == 2) {
                        while (!plain.empty() && plain.back() == ' ') plain.pop_back();
                        if (!plain.empty()) plain += ' ';
                        wt.push_back(m * 60 + sec); i = q + 1; continue;
                    }
                }
                plain += text[i++];
            }
            text = plain;
        }
        while (!text.empty() && text.front() == ' ') text.erase(0, 1);
        while (!text.empty() && text.back() == ' ') text.pop_back();
        for (double t : stamps) { Line l; l.t = t; l.text = text; l.wordT = wt; out.push_back(l); }
    }
    std::sort(out.begin(), out.end(), [](const Line& a, const Line& b) { return a.t < b.t; });
    out.erase(std::remove_if(out.begin(), out.end(), [](const Line& l) { return l.text.empty(); }), out.end());
    // Hooks = the most repeated lines (count >= 2 and >= max-1), same rule as the preview.
    std::map<std::string, int> cnt; int mx = 0;
    for (auto& l : out) mx = std::max(mx, ++cnt[normalize(l.text)]);
    std::set<std::string> seen;
    for (size_t i = 0; i < out.size(); ++i) {
        Line& l = out[i];
        l.idx = (int)i;
        l.repeat = !seen.insert(normalize(l.text)).second;
        int c = cnt[normalize(l.text)];
        l.hook = c >= 2 && c >= mx - 1;
        l.end = (i + 1 < out.size()) ? std::min(out[i + 1].t, l.t + 8.0) : l.t + 5.0;
        // word spans, timing weighted by length
        size_t a = 0;
        while (a < l.text.size()) {
            while (a < l.text.size() && l.text[a] == ' ') ++a;
            size_t b = a; while (b < l.text.size() && l.text[b] != ' ') ++b;
            if (b > a) l.words.push_back({a, b - a});
            a = b;
        }
        if (!l.wordT.empty() && l.wordT.size() == l.words.size()) {
            // real timing: let the line last until its last word has had its time
            l.end = std::max(l.end, l.wordT.back() + 0.6);
            continue;
        }
        l.wordT.clear();
        double total = 0; for (auto& w : l.words) total += (double)w.second + 1.5;
        double sing = std::max(0.4, (l.end - l.t) * 0.85), acc = 0;
        for (auto& w : l.words) { l.wordT.push_back(l.t + sing * acc / std::max(1.0, total)); acc += (double)w.second + 1.5; }
    }
    return out;
}

std::vector<uint32_t> utf8(const std::string& s) {
    std::vector<uint32_t> o;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        uint32_t cp = c; int n = 0;
        if (c >= 0xF0) { cp = c & 7; n = 3; } else if (c >= 0xE0) { cp = c & 15; n = 2; } else if (c >= 0xC0) { cp = c & 31; n = 1; }
        ++i;
        for (int k = 0; k < n && i < s.size(); ++k, ++i) cp = (cp << 6) | (s[i] & 63);
        o.push_back(cp);
    }
    return o;
}
uint32_t upperCp(uint32_t c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    if (c >= 0x430 && c <= 0x44F) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c;
}
struct Glyph { float u, v, w, h, ox, oy, adv; };
// flat word layout (screen-like px around cx,cy) -> a world plane (the backboard), so the word lies flat on it
struct Warp { float ox, oy, oz, ux, uy, uz, dx, dy, dz, k, cx, cy, camx, camy, camz, fx, fy, fz; };

Vector V(float x, float y, float z) { Vector v; v.X = x; v.Y = y; v.Z = z; return v; }
Vector add(Vector a, Vector b) { return V(a.X + b.X, a.Y + b.Y, a.Z + b.Z); }
Vector sub(Vector a, Vector b) { return V(a.X - b.X, a.Y - b.Y, a.Z - b.Z); }
Vector mul(Vector a, float k) { return V(a.X * k, a.Y * k, a.Z * k); }
float dot(Vector a, Vector b) { return a.X * b.X + a.Y * b.Y + a.Z * b.Z; }
Vector lerpV(Vector a, Vector b, float t) { return add(a, mul(sub(b, a), t)); }
Vector fwdOf(Rotator r) {
    const float k = 3.14159265f / 32768.f;
    float p = r.Pitch * k, y = r.Yaw * k;
    return V(std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), std::sin(p));
}

struct Col { float r, g, b; };
const Col NEON[] = {{255, 46, 196}, {0, 229, 255}, {183, 255, 0}, {255, 176, 0}, {155, 92, 255}, {255, 70, 70}};

// ---- hand-built low-poly Octane (car-local uu: X forward, Y right, Z up; origin = car location) ----
struct OctaneMesh {
    std::vector<Vector> v; std::vector<std::array<int, 3>> tri; std::vector<Vector> n;
    std::vector<std::array<int, 4>> edges;   // v0, v1, face a, face b
};
Vector crossV(Vector a, Vector b) { return V(a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X); }
OctaneMesh buildOctane() {
    OctaneMesh M;
    std::vector<Vector> refs;   // per triangle: a point inside the part, to point normals outwards
    auto addTri = [&](int a, int b, int c, Vector ref) { M.tri.push_back({a, b, c}); refs.push_back(ref); };
    // body: the real Octane mesh (octane_mesh.h)
    for (int i = 0; i < OCT_NV; ++i) M.v.push_back(V(OCT_V[3 * i] * 0.1f, OCT_V[3 * i + 1] * 0.1f, OCT_V[3 * i + 2] * 0.1f));
    for (int i = 0; i < OCT_NT; ++i) addTri(OCT_T[3 * i], OCT_T[3 * i + 1], OCT_T[3 * i + 2], V(8, 0, 15));
    // wheels: front r 12.5 at x 51, rear r 15 at x -34; axis along Y
    struct Wh { float x, y, z, r, w; };
    const Wh WH[] = {{51, 31, -5, 12.5f, 11}, {51, -31, -5, 12.5f, 11}, {-34, 32, -2, 15, 13}, {-34, -32, -2, 15, 13}};
    const int WS = 14;
    for (auto& w : WH) {
        int b0 = (int)M.v.size();
        for (int side = 0; side < 2; ++side)
            for (int k = 0; k < WS; ++k) {
                float an = k * 6.2831853f / WS;
                M.v.push_back(V(w.x + w.r * std::cos(an), w.y + (side ? w.w / 2 : -w.w / 2), w.z + w.r * std::sin(an)));
            }
        Vector ref = V(w.x, w.y, w.z);
        for (int k = 0; k < WS; ++k) {
            int a = b0 + k, b = b0 + (k + 1) % WS, c = b0 + WS + (k + 1) % WS, d = b0 + WS + k;
            addTri(a, b, c, ref); addTri(a, c, d, ref);
        }
        for (int side = 0; side < 2; ++side) {
            int ci = (int)M.v.size(); M.v.push_back(V(w.x, w.y + (side ? w.w / 2 : -w.w / 2), w.z));
            for (int k = 0; k < WS; ++k) addTri(ci, b0 + side * WS + k, b0 + side * WS + (k + 1) % WS, ref);
        }
    }
    // outward normals + edge adjacency
    std::map<std::pair<int, int>, std::vector<int>> adj;
    for (size_t i = 0; i < M.tri.size(); ++i) {
        auto& t = M.tri[i];
        Vector a = M.v[t[0]], b = M.v[t[1]], c = M.v[t[2]];
        Vector n = crossV(sub(b, a), sub(c, a));
        Vector ctr = mul(add(add(a, b), c), 1.f / 3.f);
        if (dot(n, sub(ctr, refs[i])) < 0) n = mul(n, -1.f);
        M.n.push_back(n);
        for (int e = 0; e < 3; ++e) { int p = t[e], q = t[(e + 1) % 3]; adj[{std::min(p, q), std::max(p, q)}].push_back((int)i); }
    }
    for (auto& kv : adj) if (kv.second.size() == 2) M.edges.push_back({kv.first.first, kv.first.second, kv.second[0], kv.second[1]});
    return M;
}

} // namespace

class LyricFloat : public BakkesMod::Plugin::BakkesModPlugin {
public:
    void onLoad() override;
    void onUnload() override { alive_ = false; }

private:
    enum Spot { NONE, BALL, BACKBOARD, AIR };
    struct Placement { Spot spot = NONE; Vector pos{}; float scale = 1; float sign = 1; double offSince = -1; int line = -1; };

    void poll();
    void onHttp(int code, std::string body);
    void draw(CanvasWrapper canvas);
    double songTime();
    bool cv(const char* n) { return cvarManager->getCvar(n).getBoolValue(); }
    float cvf(const char* n) { return cvarManager->getCvar(n).getFloatValue(); }
    std::string cvs(const char* n) { return cvarManager->getCvar(n).getStringValue(); }

    bool alive_ = true;
    bool inflight_ = false;
    std::mutex mu_;
    std::string trackKey_;
    std::vector<Line> lines_;
    bool playing_ = false;
    double pos_ = 0, posAt_ = 0;
    Placement pl_;
    double lastFrame_ = 0;
    Spot want_ = NONE; double wantSince_ = 0;
    // smooth font atlas
    struct Font { std::shared_ptr<ImageWrapper> font, glow; std::map<uint32_t, Glyph> glyphs; float size = 112, cap = 80; };
    // ---- Edit style (one huge word, ball in front, glow aura) ----
    bool snapReq_ = false; int snapN_ = 0; double hideUntil_ = 0;
    void doSnap(CanvasWrapper& c);
    std::vector<Font> editFonts_; bool haveEdit_ = false; std::shared_ptr<ImageWrapper> ring_;
    struct EditWord { float whiten = 0.35f; long key = -1; std::vector<uint32_t> txt; Font* f = nullptr; float cx = 0, cy = 0, s = 1; Col col{255, 255, 255}; double born = 0, lastSeen = 0; bool board = false; bool emph = false; Warp wp{}; };
    EditWord ew_, ewPrev_;
    Vector2F anchor_{0, 0};
    int eSpot_ = 0, eWant_ = 0; double eWantSince_ = 0; float eScale_ = 1.f; Vector eAirPos_{0, 0, 0};   // edit style spot: 0 ball, 1 backboard, 2 air
    double flashAt_ = -10;
    std::string mapName_; double mapAt_ = -10;
    // dimensions (black-hole portal -> void / neon grid)
    struct CarMask { long frame = -1; bool ok = false; float dCar = 0, ox = 0, oy = 0, cs = 1; int gw = 0, gh = 0;
                     std::vector<unsigned char> m; std::vector<std::vector<std::pair<float, float>>> rows; } cm_;
    struct Circ { float x, y, r; };
    long frameN_ = 0; float auraAmt_ = 0;
    std::shared_ptr<ImageWrapper> planetsImg_, nebulaImg_;
    // word atlas for other scripts (built per song by the server): slices on private-use code points
    std::unique_ptr<Font> xf_; std::map<std::string, std::vector<uint32_t>> xw_; std::string xId_;
    bool readFont(const std::filesystem::path& dir, Font& f);
    void loadWordAtlas(const std::string& id);
    bool carMask(CanvasWrapper& c, CarWrapper& car, Vector camLoc, Vector fwd, float W, float& dCar);
    bool inCar(float x, float y);
    void fillMasked(CanvasWrapper& c, float W, float H, const Circ* region, bool carHole, const Circ* ballHole, float yA = -1e9f, float yB = 1e9f);
    int songMood();
    std::string moodKey_; int mood_ = 0;
    double stormAt_ = -10, stormNext_ = 0; std::vector<std::pair<Vector2F, Vector2F>> bolt_; Vector sunDir_{1, 0, 0};
    void dimension(CanvasWrapper& c, double t);
    void dimOverlay(CanvasWrapper& c);
    void drawLyrics(CanvasWrapper& canvas, double t);
    int dimPhase_ = 0, dimLook_ = 0, dimCount_ = 0, lastHookIdx_ = -1;
    bool portalReq_ = false, autoDim_ = false;
    Vector portalPos_{0, 0, 0}, prevBall_{0, 0, 0}, ballVel_{0, 0, 0};
    double portalAt_ = -10, dimSince_ = -10, dimFlash_ = -10, dimLeft_ = -10, dimLast_ = 0, dimEndSong_ = 0, dimStartSong_ = 0;
    std::vector<std::pair<double, Vector>> trail_;
    Col editColor(const Line& L);
    void editWord(CanvasWrapper& c, Font& F, const std::vector<uint32_t>& txt, size_t shown, float cx, float cy, float s,
                  Col col, float a, float glowA, float shadowA, Vector2F hole, float holeR, float whiten = 0.35f, const Warp* wp = nullptr);
    void drawEdit(CanvasWrapper& c, const Line& L, double t, Vector camLoc, Vector fwd, float focal, Vector2 scr,
                  const Vector* ballLoc, float ballR, CarWrapper& car);
    std::vector<Font> fonts_;
    std::shared_ptr<ImageWrapper> font_, glow_;
    std::map<uint32_t, Glyph> noGlyphs_;
    std::map<uint32_t, Glyph>* glyphs_ = &noGlyphs_;
    float fontSize_ = 112;
    void loadFont();
    bool loadFontDir(const std::filesystem::path& dir);
    void useFont(size_t i) {
        if (fonts_.empty()) return;
        Font& f = fonts_[i % fonts_.size()];
        font_ = f.font; glow_ = f.glow; glyphs_ = &f.glyphs; fontSize_ = f.size;
    }
    float textWidth(const std::vector<uint32_t>& t, float s);
    void drawGlyphs(CanvasWrapper& c, const std::vector<uint32_t>& t, float x, float baseY, float s, Col col, float a, float glow, float rollDeg);
};

BAKKESMOD_PLUGIN(LyricFloat, "Lyric Float", "0.1", PLUGINTYPE_FREEPLAY)

void LyricFloat::onLoad() {
    cvarManager->registerCvar("lyricfloat_enabled", "1", "Show floating lyrics", true, true, 0, true, 1);
    cvarManager->registerCvar("lyricfloat_size", "200", "Letter height in world units", true, true, 80, true, 900);
    cvarManager->registerCvar("lyricfloat_glow", "7", "Glow strength", true, true, 0, true, 12);
    cvarManager->registerCvar("lyricfloat_spot", "smart", "smart / ball / backboard / air");
    cvarManager->registerCvar("lyricfloat_karaoke", "hooks", "hooks / all / off");
    cvarManager->registerCvar("lyricfloat_offset", "0", "Lyrics timing offset in seconds (+ = later)", true, true, -5, true, 5);
    cvarManager->registerCvar("lyricfloat_style", "classic", "classic / edit");
    cvarManager->registerCvar("lyricfloat_edit_words", "all", "all / hooks (edit style only for the chorus)");
    cvarManager->registerCvar("lyricfloat_edit_color", "auto", "auto / white / gold / ice / lime / pink");
    cvarManager->registerCvar("lyricfloat_edit_mix", "1", "Mix fonts and make big words red (edit style)", true, true, 0, true, 1);
    cvarManager->registerCvar("lyricfloat_aura", "1", "Glow around ball and car in edit style: 0 off, 1 only on big words, 2 always", true, true, 0, true, 2);
    cvarManager->registerCvar("lyricfloat_server", "http://127.0.0.1:8765/rl", "Local lyric server");
    loadFont();
    cvarManager->registerNotifier("lyricfloat_snap", [this](std::vector<std::string>) { snapReq_ = true; },
        "Save camera + car pose for the outline preset, hides the plugin for 4 s (take a screenshot then)", PERMISSION_ALL);
    cvarManager->registerCvar("lyricfloat_dimension", "auto", "auto (black hole on each chorus) / manual / off");
    cvarManager->registerCvar("lyricfloat_dim_look", "space", "only one world now: space (planets, nebula)");
    cvarManager->registerCvar("lyricfloat_dim_len", "10", "Seconds a manual dimension lasts", true, true, 2, true, 60);
    cvarManager->registerNotifier("lyricfloat_portal", [this](std::vector<std::string>) { portalReq_ = true; },
        "Open a black hole near the ball (again: jump in now / leave the dimension)", PERMISSION_ALL);
    gameWrapper->RegisterDrawable([this](CanvasWrapper c) { draw(c); });
    poll();
    cvarManager->log("Lyric Float loaded");
}

bool LyricFloat::loadFontDir(const std::filesystem::path& dir) {
    Font f;
    if (!readFont(dir, f)) return false;
    fonts_.push_back(std::move(f));
    return true;
}

bool LyricFloat::readFont(const std::filesystem::path& dir, Font& f) {
    std::ifstream in(dir / "font.txt");
    if (!in) return false;
    std::string head; int sz = 112;
    if (in >> head >> sz) f.size = (float)sz;
    f.cap = f.size * 0.72f;
    std::string rest; std::getline(in, rest);
    { std::istringstream hs(rest); std::string k; float v; while (hs >> k >> v) if (k == "cap") f.cap = v; }
    uint32_t cp; Glyph g;
    while (in >> cp >> g.u >> g.v >> g.w >> g.h >> g.ox >> g.oy >> g.adv) f.glyphs[cp] = g;
    if (f.glyphs.empty()) return false;
    f.font = std::make_shared<ImageWrapper>(dir / "font.png", true, false);
    f.glow = std::make_shared<ImageWrapper>(dir / "glow.png", true, false);
    return true;
}

void LyricFloat::loadWordAtlas(const std::string& id) {
    xId_ = id; xf_.reset(); xw_.clear();
    if (id.empty() || id.find_first_of("/\\.") != std::string::npos) return;
    auto dir = gameWrapper->GetDataFolder() / "lyricfloat" / id;
    auto f = std::make_unique<Font>();
    if (!readFont(dir, *f)) { xId_.clear(); return; }      // not written yet: try again on the next poll
    std::ifstream in(dir / "words.txt"); std::string row;
    while (std::getline(in, row)) {
        size_t tab = row.find('\t'); if (tab == std::string::npos) continue;
        std::vector<uint32_t> v; std::istringstream ss(row.substr(tab + 1)); uint32_t cp;
        while (ss >> cp) v.push_back(cp);
        if (!v.empty()) xw_[row.substr(0, tab)] = v;
    }
    xf_ = std::move(f);
    cvarManager->log("[lyricfloat] word atlas: " + std::to_string(xw_.size()) + " words in other scripts");
}

void LyricFloat::loadFont() {
    auto dir = gameWrapper->GetDataFolder() / "lyricfloat";
    fonts_.clear();
    for (int i = 0; i < 8; ++i) loadFontDir(dir / ("f" + std::to_string(i)));   // f0 heavy, f1 italic, f2 serif italic, f3 serif
    if (fonts_.empty()) loadFontDir(dir);
    // edit fonts: e0 Anton (main), e1 heavy serif, e2 gothic, e3 brush marker
    editFonts_.clear();
    for (int i = 0; i < 4; ++i) {
        size_t before = fonts_.size();
        if (loadFontDir(dir / ("e" + std::to_string(i))) && fonts_.size() > before) { editFonts_.push_back(std::move(fonts_.back())); fonts_.pop_back(); }
        else if (i == 0) break;
    }
    haveEdit_ = !editFonts_.empty();
    if (haveEdit_) ring_ = std::make_shared<ImageWrapper>(dir / "e0" / "ring.png", true, false);
    if (std::filesystem::exists(dir / "space" / "planets.png")) planetsImg_ = std::make_shared<ImageWrapper>(dir / "space" / "planets.png", true, false);
    if (std::filesystem::exists(dir / "space" / "nebula.png")) nebulaImg_ = std::make_shared<ImageWrapper>(dir / "space" / "nebula.png", true, false);
    if (fonts_.empty()) { cvarManager->log("Lyric Float: font atlas missing in " + dir.string()); return; }
    useFont(0);
    cvarManager->log("Lyric Float: fonts loaded: " + std::to_string(fonts_.size()));
}

float LyricFloat::textWidth(const std::vector<uint32_t>& t, float s) {
    float w = 0;
    for (uint32_t c : t) { auto it = glyphs_->find(c); w += (it != glyphs_->end() ? it->second.adv : fontSize_ * 0.5f) * s; }
    return w;
}

// Draw glyphs with the pen on the baseline. s = screen px per atlas px. glow = 0..1. rollDeg tilts every letter.
void LyricFloat::drawGlyphs(CanvasWrapper& c, const std::vector<uint32_t>& t, float x, float baseY, float s, Col col, float a, float glow, float rollDeg) {
    if (!font_ || a <= 0.003f) return;
    Rotator rot{0, (int)(rollDeg * 65536.f / 360.f), 0};
    auto pass = [&](ImageWrapper* img, Col cc, float alpha) {
        float px = x;
        c.SetColor((char)(unsigned char)cc.r, (char)(unsigned char)cc.g, (char)(unsigned char)cc.b, (char)(unsigned char)std::clamp(alpha * 255.f, 0.f, 255.f));
        for (uint32_t ch : t) {
            auto it = glyphs_->find(ch);
            if (it == glyphs_->end()) { px += fontSize_ * 0.5f * s; continue; }
            const Glyph& g = it->second;
            if (ch != ' ') {
                c.SetPosition(Vector2F{px + g.ox * s, baseY + g.oy * s});
                c.DrawRotatedTile(img, rot, g.w * s, g.h * s, g.u, g.v, g.w, g.h, 0.5f, 0.5f);
            }
            px += g.adv * s;
        }
    };
    if (glow > 0 && glow_) { pass(glow_.get(), col, a * glow); if (glow > 0.6f) pass(glow_.get(), col, a * (glow - 0.6f)); }
    Col core{col.r + (255 - col.r) * 0.62f, col.g + (255 - col.g) * 0.62f, col.b + (255 - col.b) * 0.62f};
    pass(font_.get(), core, a);
}

void LyricFloat::poll() {
    if (!alive_) return;
    if (!inflight_ && cv("lyricfloat_enabled")) {
        inflight_ = true;
        CurlRequest req; req.url = cvs("lyricfloat_server"); req.verb = "GET";
        HttpWrapper::SendCurlRequest(req, [this](int code, std::string body) {
            gameWrapper->Execute([this, code, body](GameWrapper*) { onHttp(code, body); });
        });
    }
    gameWrapper->SetTimeout([this](GameWrapper*) { poll(); }, 1.0f);
}

void LyricFloat::onHttp(int code, std::string body) {
    inflight_ = false;
    if (code != 200) return;
    size_t nl = body.find('\n');
    std::string head = body.substr(0, nl), lrc = nl == std::string::npos ? "" : body.substr(nl + 1);
    std::vector<std::string> f; std::stringstream ss(head); std::string x;
    while (std::getline(ss, x, '\t')) f.push_back(x);
    f.resize(5);
    std::lock_guard<std::mutex> g(mu_);
    if (f[4] != xId_) loadWordAtlas(f[4]);
    playing_ = f[0] == "Playing";
    pos_ = atof(f[1].c_str()); posAt_ = nowSec();
    std::string key = f[2] + "\t" + f[3];
    static std::string lastLrc;
    if (key != trackKey_) { trackKey_ = key; lastLrc = lrc; lines_ = parseLRC(lrc); pl_ = Placement(); }
    else if (!lrc.empty() && lrc != lastLrc) { lastLrc = lrc; lines_ = parseLRC(lrc); } // better lyrics arrived (Spicy)
}

double LyricFloat::songTime() {
    return pos_ + (playing_ ? nowSec() - posAt_ : 0) - cvf("lyricfloat_offset");
}

void LyricFloat::draw(CanvasWrapper canvas) {
    if (snapReq_) { snapReq_ = false; doSnap(canvas); }
    if (nowSec() < hideUntil_) return;
    if (!cv("lyricfloat_enabled")) return;
    if (!(gameWrapper->IsInFreeplay() || gameWrapper->IsInGame() || gameWrapper->IsInReplay())) return;
    if (gameWrapper->IsInOnlineGame()) return;
    std::lock_guard<std::mutex> g(mu_);
    ++frameN_;
    double t = songTime();
    dimension(canvas, t);
    if (!lines_.empty()) drawLyrics(canvas, t);
    dimOverlay(canvas);
}

void LyricFloat::drawLyrics(CanvasWrapper& canvas, double t) {

    const Line* cur = nullptr;
    for (auto& l : lines_) if (t >= l.t - 0.15 && t < l.end + 0.9) cur = &l;
    if (!cur) { pl_.line = -1; return; }

    CameraWrapper cam = gameWrapper->GetCamera();
    if (cam.IsNull()) return;
    Vector camLoc = cam.GetLocation();
    Vector fwd = fwdOf(cam.GetRotation());
    Vector right = V(-fwd.Y, fwd.X, 0);
    float rl = std::sqrt(right.X * right.X + right.Y * right.Y); right = rl > 1e-3f ? mul(right, 1 / rl) : V(0, 1, 0);
    Vector2 scr = canvas.GetSize();
    float fov = cam.GetFOV(); if (fov < 20 || fov > 150) fov = 90;
    float focal = (scr.X * 0.5f) / std::tan(fov * 3.14159265f / 360.f);

    Vector ballLoc = camLoc; bool haveBall = false, aerial = false;
    ServerWrapper sv = gameWrapper->GetCurrentGameState();
    if (!sv.IsNull()) {
        BallWrapper ball = sv.GetBall();
        if (!ball.IsNull()) { ballLoc = ball.GetLocation(); haveBall = true; }
    }
    CarWrapper car = gameWrapper->GetLocalCar();
    if (!car.IsNull()) aerial = !car.IsOnGround() && !car.IsOnWall() && car.GetLocation().Z > 220;

    if (haveEdit_ && cvs("lyricfloat_style") == "edit" && (cvs("lyricfloat_edit_words") != "hooks" || cur->hook)) {
        float ballR = 92.75f;
        if (haveBall) { BallWrapper b = sv.GetBall(); float r = b.GetRadius(); if (r > 40 && r < 400) ballR = r; }
        drawEdit(canvas, *cur, t, camLoc, fwd, focal, scr, haveBall ? &ballLoc : nullptr, ballR, car);
        pl_.line = -1;
        return;
    }

    auto onScreen = [&](Vector P, float m) {
        float d = dot(sub(P, camLoc), fwd); if (d < 100) return false;
        Vector2F s = canvas.ProjectF(P);
        float mx = scr.X * (1 - m) / 2, my = scr.Y * (1 - m) / 2;
        return s.X > mx && s.X < scr.X - mx && s.Y > my && s.Y < scr.Y - my;
    };
    Vector airSpot = add(add(camLoc, mul(fwd, 2600)), V(0, 0, 60));
    Vector ballSpot = ballLoc.Z > 1450
        ? add(add(ballLoc, mul(right, 520)), V(0, 0, -330))      // ball on/near the ceiling: beside and under it
        : add(add(ballLoc, mul(right, 480)), V(0, 0, 360));
    ballSpot.Z = std::min(ballSpot.Z, 1780.f);
    airSpot.Z = std::clamp(airSpot.Z, 250.f, 1750.f);
    float gs = ballLoc.Y >= 0 ? 1.f : -1.f;
    Vector board = V(0, gs * (5120 - 40), 1250);

    // Spot is re-evaluated every frame (also mid-line), debounced, and the text glides to the new spot.
    std::string mode = cvs("lyricfloat_spot");
    double now = nowSec();
    float dt = (float)std::clamp(now - lastFrame_, 0.0, 0.1); lastFrame_ = now;
    bool boardVis = onScreen(board, 0.8f);
    Spot desired = AIR;
    if (mode == "ball") desired = haveBall ? BALL : AIR;
    else if (mode == "backboard") desired = BACKBOARD;
    else if (mode == "air") desired = AIR;
    else if (aerial && haveBall) desired = BALL;
    else if (haveBall && std::fabs(ballLoc.Y) > 3300 && (boardVis || (pl_.spot == BACKBOARD && onScreen(board, 0.95f)))) desired = BACKBOARD;
    if (pl_.line != cur->idx && pl_.line == -1) {           // first line after silence: appear in place
        pl_.spot = desired; pl_.pos = desired == BALL ? ballSpot : desired == BACKBOARD ? board : airSpot;
        pl_.scale = desired == BALL ? 0.55f : 1.f;
    }
    pl_.line = cur->idx;
    if (desired != want_) { want_ = desired; wantSince_ = now; }
    float hold = desired == BALL ? 0.15f : 0.45f;                // react fast to aerials, calmer otherwise
    if (want_ != pl_.spot && now - wantSince_ > hold) pl_.spot = want_;
    if (pl_.spot == BACKBOARD) pl_.sign = gs;
    Vector target = pl_.spot == BALL ? ballSpot : pl_.spot == BACKBOARD ? V(0, pl_.sign * (5120 - 40), 1250) : airSpot;
    float follow = pl_.spot == BALL ? 9.f : pl_.spot == AIR ? 2.2f : 5.f;
    float k = 1.f - std::exp(-dt * follow);
    pl_.pos = lerpV(pl_.pos, target, k);
    pl_.scale += ((pl_.spot == BALL ? 0.55f : 1.f) - pl_.scale) * (1.f - std::exp(-dt * 5.f));

    float depth = dot(sub(pl_.pos, camLoc), fwd);
    if (depth < 150) return;
    Vector2F c = canvas.ProjectF(pl_.pos);

    // ---------------- rendering: every letter is animated on its own ----------------
    std::string kmode = cvs("lyricfloat_karaoke");
    float glowS = std::clamp(cvf("lyricfloat_glow") / 7.f, 0.f, 1.6f);
    float maxW = (float)scr.X * 0.86f;
    float baseH = std::min(cvf("lyricfloat_size") * pl_.scale * focal / depth, (float)scr.Y * 0.075f);
    auto ease = [](float x) { x = std::clamp(x, 0.f, 1.f); return 1 - (1 - x) * (1 - x) * (1 - x); };
    auto back = [](float x) { x = std::clamp(x, 0.f, 1.f); float c1 = 1.9f, c3 = c1 + 1; return 1 + c3 * std::pow(x - 1, 3.f) + c1 * std::pow(x - 1, 2.f); };
    auto bounce = [](float x) {
        x = std::clamp(x, 0.f, 1.f); const float n = 7.5625f, d = 2.75f;
        if (x < 1 / d) return n * x * x;
        if (x < 2 / d) { x -= 1.5f / d; return n * x * x + 0.75f; }
        if (x < 2.5f / d) { x -= 2.25f / d; return n * x * x + 0.9375f; }
        x -= 2.625f / d; return n * x * x + 0.984375f;
    };
    auto mix = [](Col a, Col b, float k) { return Col{a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k}; };

    // one letter, scaled about its own centre, pen on the baseline
    auto letter = [&](uint32_t cp, float penX, float base, float sc, float k, Col col, float a, float gl, float roll) {
        auto it = glyphs_->find(cp);
        float adv = (it != glyphs_->end() ? it->second.adv : fontSize_ * 0.5f);
        float s2 = sc * k;
        float x = penX + adv * sc / 2 - adv * s2 / 2;
        float y = base + (k - 1) * fontSize_ * 0.72f * sc * 0.5f;
        std::vector<uint32_t> one{cp};
        drawGlyphs(canvas, one, x, y, s2, col, a, gl, roll);
    };

    // outP < 0: line is live. outP >= 0: seconds since it started leaving.
    auto render = [&](const Line& L, float outP) {
        size_t h = std::hash<std::string>{}(normalize(L.text));
        useFont(L.hook ? 0 : h % 4);                       // same lyric = same font every time
        int style = L.hook ? 2 : (int)((h / 7) % 4);       // 0 rise, 1 drop, 2 zoom, 3 wave
        bool kara = kmode == "all" || (kmode == "hooks" && !L.repeat);
        float since = (float)(t - L.t);
        float kick = 1.f + 0.12f * std::exp(-std::max(since, 0.f) * 6.f) * (since > 0);
        float pxH = std::min(baseH * (L.hook ? 1.18f : 1.f), (float)scr.Y * 0.085f) * kick;
        float sc = std::clamp(pxH / (fontSize_ * 0.72f), 0.03f, 4.f);
        std::vector<uint32_t> text = utf8(L.text);
        if (text.size() <= 14) for (auto& ch : text) ch = upperCp(ch);
        size_t n = text.size();
        if (!n) return;
        auto sub = [&](size_t a2, size_t b2) { return std::vector<uint32_t>(text.begin() + a2, text.begin() + b2); };

        // layout: one row, or two split at the middle space; shrink to fit the screen
        std::vector<std::pair<size_t, size_t>> rows{{0, n}};
        if (textWidth(text, sc) > maxW) {
            size_t best = 0; float bd = 1e9f;
            for (size_t k = 1; k + 1 < n; ++k)
                if (text[k] == ' ') { float d = std::fabs((float)k - n / 2.f); if (d < bd) { bd = d; best = k; } }
            if (best) rows = {{0, best}, {best + 1, n}};
        }
        float widest = 0;
        for (auto& r : rows) widest = std::max(widest, textWidth(sub(r.first, r.second), sc));
        if (widest > maxW) { float k = maxW / widest; sc *= k; pxH *= k; }

        // word spans + when each letter gets lit
        std::vector<std::pair<size_t, size_t>> spans;
        for (size_t i = 0; i < n;) {
            while (i < n && text[i] == ' ') ++i;
            size_t e = i; while (e < n && text[e] != ' ') ++e;
            if (e > i) spans.push_back({i, e - i});
            i = e;
        }
        bool timed = !L.wordT.empty() && L.wordT.size() == spans.size();
        std::vector<double> lt(n, 1e9);
        for (size_t wi = 0; wi < spans.size(); ++wi) {
            double ws = timed ? L.wordT[wi] : (wi < L.wordT.size() ? L.wordT[wi] : L.t);
            double nx = wi + 1 < spans.size() ? (timed ? L.wordT[wi + 1] : (wi + 1 < L.wordT.size() ? L.wordT[wi + 1] : ws + 0.3)) : std::max(ws + 0.25, L.end - 0.3);
            double dur = std::clamp(nx - ws, 0.06, 0.09 * spans[wi].second + 0.08);   // don't crawl through held notes
            for (size_t k = 0; k < spans[wi].second; ++k)
                lt[spans[wi].first + k] = kara ? ws + dur * k / std::max<size_t>(1, spans[wi].second) : ws;
        }

        Col c1 = NEON[L.idx % 6], c2 = NEON[(L.idx + 2) % 6];
        bool grad = style == 1 || style == 3;
        for (size_t r = 0; r < rows.size(); ++r) {
            float pen = c.X - textWidth(sub(rows[r].first, rows[r].second), sc) / 2;
            float base = c.Y + pxH / 2 + ((float)r - (rows.size() - 1) / 2.f) * pxH * 1.35f;
            for (size_t k = rows[r].first; k < rows[r].second; ++k) {
                uint32_t cp = text[k];
                auto it = glyphs_->find(cp);
                float adv = (it != glyphs_->end() ? it->second.adv : fontSize_ * 0.5f) * sc;
                if (cp == ' ') { pen += adv; continue; }
                float fk = (float)k / std::max<size_t>(1, n - 1);
                // line enters: letters slide in one after another (dim)
                float inP = ease((since + 0.15f - k * 0.014f) / 0.3f);
                // line leaves: letters float up, tilt and fade, one after another
                float q = outP < 0 ? 0.f : std::clamp((outP - k * 0.012f) / 0.4f, 0.f, 1.f);
                // the letter's own "lit" animation
                float raw = (float)(t - lt[k]);
                float p = std::clamp(raw / (kara ? 0.24f : 0.16f), 0.f, 1.f);
                float dx = 0, dy = (1 - inP) * pxH * 0.5f, k2 = 1, roll = 0;
                switch (style) {
                    case 0: dy += (1 - ease(p)) * pxH * 0.35f * (raw > 0); break;                       // rise
                    case 1: dy -= (1 - bounce(p)) * pxH * 0.55f * (raw > 0); break;                     // drop + bounce
                    case 2: k2 *= 1 + 0.55f * (1 - back(p)) * (raw > 0); break;                         // zoom punch
                    case 3: dy += std::sin((float)t * 5.5f + k * 0.55f) * pxH * 0.07f * p; break;       // wave
                }
                roll += ((k % 2) ? 7.f : -7.f) * (1 - ease(p)) * (raw > 0);
                // leaving
                dy -= q * q * pxH * 1.1f;
                dx += ((float)k - n / 2.f) * q * pxH * 0.05f;
                roll += ((k % 2) ? 14.f : -14.f) * q;
                k2 *= 1 - 0.25f * q;
                Col col = grad ? mix(c1, c2, fk) : c1;
                if (!kara) col = NEON[(L.idx + std::count(text.begin(), text.begin() + k, ' ')) % 6];
                float lit = kara ? 0.22f + 0.78f * ease(p) : ease(p);
                float a = inP * lit * (1 - q);
                float gl = glowS * ease(p) * (1 + 0.9f * (1 - p) * (raw > 0));   // glow burst when lit
                // RGB split flash while the letter lights up
                if (raw > 0 && p < 1 && a > 0.02f) {
                    float off = pxH * 0.09f * (1 - p);
                    letter(cp, pen + dx - off, base + dy, sc, k2, Col{255, 40, 80}, a * 0.55f * (1 - p), 0, roll);
                    letter(cp, pen + dx + off, base + dy, sc, k2, Col{0, 230, 255}, a * 0.55f * (1 - p), 0, roll);
                }
                letter(cp, pen + dx, base + dy, sc, k2, col, a, gl, roll);
                pen += adv;
            }
        }
    };

    const Line& L = *cur;
    // previous line morphs out while the new one comes in
    if (L.idx > 0) {
        const Line& P = lines_[L.idx - 1];
        float leave = (float)(t - (L.t - 0.15));
        if (leave >= 0 && leave < 1.0f && t < P.end + 0.9 + 1.0) render(P, std::max(leave, (float)(t - P.end)));
    }
    render(L, t > L.end ? (float)(t - L.end) : -1.f);
}

// ======================= Edit style =======================
Col LyricFloat::editColor(const Line& L) {
    std::string m = cvs("lyricfloat_edit_color");
    if (m == "white") return {255, 255, 255};
    if (m == "gold") return {255, 196, 80};
    if (m == "ice") return {120, 225, 255};
    if (m == "lime") return {200, 255, 70};
    if (m == "pink") return {255, 90, 200};
    double now = nowSec();
    if (now - mapAt_ > 3) {
        mapAt_ = now; mapName_ = gameWrapper->GetCurrentMap();
        for (auto& ch : mapName_) ch = (char)std::tolower((unsigned char)ch);
    }
    auto has = [&](const char* k) { return mapName_.find(k) != std::string::npos; };
    Col base{255, 255, 255}; bool gold = false;
    if (has("snow") || has("winter") || has("ice") || has("arctic") || has("frost")) base = {120, 225, 255};
    else if (has("dawn") || has("dusk") || has("sunset") || has("sunrise") || has("haunted") || has("halloween")) { base = {255, 196, 80}; gold = true; }
    else if (has("night") || has("dark") || has("neon") || has("music") || has("tokyo") || has("underwater") || has("storm")) base = {225, 232, 255};
    if (L.hook) return gold ? Col{255, 255, 255} : Col{200, 255, 70};   // chorus gets its own colour
    return base;
}

// One word, centred on (cx, cy) = middle of the capital letters. shown = letters typed so far.
// A round hole (the ball) is cut out of every pass, so the ball sits in front of the word.
void LyricFloat::editWord(CanvasWrapper& c, Font& F, const std::vector<uint32_t>& txt, size_t shown, float cx, float cy, float s,
                          Col col, float a, float glowA, float shadowA, Vector2F hole, float holeR, float whiten, const Warp* wp) {
    const float s0 = s;
    if (!F.font || a <= 0.003f) return;
    float w = 0;
    const float xq = xf_ ? F.cap / xf_->cap : 1.f;
    auto look = [&](uint32_t ch, const Font*& src) -> const Glyph* {      // own font, else the song's word atlas
        auto it = F.glyphs.find(ch); if (it != F.glyphs.end()) { src = &F; return &it->second; }
        if (xf_) { auto jt = xf_->glyphs.find(ch); if (jt != xf_->glyphs.end()) { src = xf_.get(); return &jt->second; } }
        return nullptr;
    };
    for (uint32_t ch : txt) { const Font* sf; const Glyph* g = look(ch, sf); w += (g ? g->adv * (sf == &F ? 1.f : xq) : F.size * 0.5f) * s; }
    float pen0 = cx - w / 2, base = cy + F.cap * s / 2;
    Rotator r0{0, 0, 0};
    // flat point -> screen (only used on the backboard); false when behind the camera
    auto warpPt = [&](float x, float y, Vector2F& o) {
        float bx = (x - wp->cx) * wp->k, by = (y - wp->cy) * wp->k;
        Vector P = V(wp->ox + wp->ux * bx + wp->dx * by, wp->oy + wp->uy * bx + wp->dy * by, wp->oz + wp->uz * bx + wp->dz * by);
        float d = (P.X - wp->camx) * wp->fx + (P.Y - wp->camy) * wp->fy + (P.Z - wp->camz) * wp->fz;
        if (d < 150) return false;
        o = c.ProjectF(P); return true;
    };
    auto quad = [&](ImageWrapper* img, float x, float y, float qw, float qh, float u, float v, float uw, float vh) {
        if (qw <= 0.3f || qh <= 0.3f) return;
        if (!wp) {
            c.SetPosition(Vector2F{x, y});
            c.DrawRotatedTile(img, r0, qw, qh, u, v, uw, vh, 0.5f, 0.5f);
            return;
        }
        // on the board: thin vertical strips, each placed by projecting its corners (perspective)
        Vector2F a0, b0;
        if (!warpPt(x, y, a0) || !warpPt(x + qw, y + qh, b0)) return;
        float span = std::fabs(b0.X - a0.X);
        int N = std::clamp((int)(span / 6.f), 1, 24);
        for (int j = 0; j < N; ++j) {
            float xa = x + qw * j / N, xb = x + qw * (j + 1) / N;
            Vector2F p0, p1, p2, p3;
            if (!warpPt(xa, y, p0) || !warpPt(xb, y, p1) || !warpPt(xa, y + qh, p2) || !warpPt(xb, y + qh, p3)) continue;
            float L = 0.5f * (p0.X + p2.X), R = 0.5f * (p1.X + p3.X);
            float T = 0.5f * (p0.Y + p1.Y), B = 0.5f * (p2.Y + p3.Y);
            if (R - L < 0.2f || B - T < 0.2f) continue;
            c.SetPosition(Vector2F{L, T});
            c.DrawRotatedTile(img, r0, R - L + 0.6f, B - T, u + uw * j / N, v, uw / N, vh, 0.5f, 0.5f);
        }
    };
    auto pass = [&](bool glowImg, Col cc, float al, float ox, float oy) {
        if (al <= 0.003f) return;
        c.SetColor((char)(unsigned char)cc.r, (char)(unsigned char)cc.g, (char)(unsigned char)cc.b,
                   (char)(unsigned char)std::clamp(al * 255.f, 0.f, 255.f));
        float pen = pen0;
        for (size_t i = 0; i < txt.size(); ++i) {
            const Font* sf = nullptr; const Glyph* gp = look(txt[i], sf);
            if (!gp) { pen += F.size * 0.5f * s; continue; }
            const Glyph& g = *gp;
            float s = sf == &F ? s0 : s0 * xq;                     // word-atlas slices: scale to this font's capitals
            ImageWrapper* img = glowImg ? sf->glow.get() : sf->font.get();
            if (!img) { pen += g.adv * s; continue; }
            if (i < shown && txt[i] != ' ' && g.w > 0) {
                float x = pen + g.ox * s + ox, y = base + g.oy * s + oy, gw = g.w * s, gh = g.h * s;
                bool cut = holeR > 1 && hole.X + holeR > x && hole.X - holeR < x + gw && hole.Y + holeR > y && hole.Y - holeR < y + gh;
                if (!cut) quad(img, x, y, gw, gh, g.u, g.v, g.w, g.h);
                else {
                    float k = 1.f / s;   // atlas px per screen px
                    float top = std::max(y, hole.Y - holeR), bot = std::min(y + gh, hole.Y + holeR);
                    quad(img, x, y, gw, top - y, g.u, g.v, g.w, (top - y) * k);
                    quad(img, x, bot, gw, y + gh - bot, g.u, g.v + (bot - y) * k, g.w, (y + gh - bot) * k);
                    int N = std::clamp((int)((bot - top) / 3.f), 6, 64);
                    for (int j = 0; j < N; ++j) {
                        float ya = top + (bot - top) * j / N, yb = top + (bot - top) * (j + 1) / N;
                        float dy = ya > hole.Y ? ya - hole.Y : (yb < hole.Y ? hole.Y - yb : 0.f);
                        float hw = dy < holeR ? std::sqrt(holeR * holeR - dy * dy) : 0.f;
                        float l = hole.X - hw, rr = hole.X + hw, sv = g.v + (ya - y) * k, sh = (yb - ya) * k;
                        if (l > x) { float ww = std::min(l, x + gw) - x; quad(img, x, ya, ww, yb - ya, g.u, sv, ww * k, sh); }
                        if (rr < x + gw) { float xs = std::max(rr, x), ww = x + gw - xs; quad(img, xs, ya, ww, yb - ya, g.u + (xs - x) * k, sv, ww * k, sh); }
                    }
                }
            }
            pen += g.adv * s;
        }
    };
    float capPx = F.cap * s;
    float sx = capPx * 0.035f, sy = capPx * 0.05f;
    pass(true, Col{0, 0, 0}, a * 0.85f * shadowA, sx, sy);                    // soft dark shadow
    pass(false, Col{0, 0, 0}, a * 0.55f * shadowA, sx, sy);                   // hard drop shadow
    pass(true, col, a * glowA, 0, 0);                                         // coloured glow edge
    Col core{col.r + (255 - col.r) * whiten, col.g + (255 - col.g) * whiten, col.b + (255 - col.b) * whiten};
    pass(false, core, a, 0, 0);                                               // metal letters, tinted
}

// ---------- dimensions: black-hole portal -> void (stars) or neon grid ----------
bool LyricFloat::carMask(CanvasWrapper& c, CarWrapper& car, Vector camLoc, Vector fwd, float W, float& dCar) {
    if (cm_.frame == frameN_) { dCar = cm_.dCar; return cm_.ok; }
    cm_.frame = frameN_; cm_.ok = false; cm_.dCar = 0; dCar = 0;
    if (car.IsNull()) return false;
    static OctaneMesh M = buildOctane();
    Vector ext = car.GetLocalCollisionExtent();
    if (ext.X < 20) ext = V(59.f, 42.1f, 18.1f); else if (ext.X > 90) ext = mul(ext, 0.5f);
    Vector sc = V(ext.X / 59.f, ext.Y / 42.1f, ext.Z / 18.1f);       // other hitboxes: stretch the Octane
    Rotator R = car.GetRotation();
    const float kk = 3.14159265f / 32768.f;
    float cp = std::cos(R.Pitch * kk), sp = std::sin(R.Pitch * kk), cyw = std::cos(R.Yaw * kk), syw = std::sin(R.Yaw * kk);
    float cr = std::cos(R.Roll * kk), sr = std::sin(R.Roll * kk);
    Vector ax = V(cp * cyw, cp * syw, sp);
    Vector ay = V(sr * sp * cyw - cr * syw, sr * sp * syw + cr * cyw, -sr * cp);
    Vector az = V(-(cr * sp * cyw + sr * syw), cyw * sr - cr * sp * syw, cr * cp);
    Vector P = car.GetLocation();
    dCar = cm_.dCar = dot(sub(P, camLoc), fwd);
    if (dCar <= 150) return false;
    std::vector<Vector2F> pv(M.v.size());
    for (size_t i = 0; i < M.v.size(); ++i) {
        Vector l = M.v[i];
        Vector w = add(P, add(mul(ax, l.X * sc.X), add(mul(ay, l.Y * sc.Y), mul(az, l.Z * sc.Z))));
        if (dot(sub(w, camLoc), fwd) < 60) return false;
        pv[i] = c.ProjectF(w);
    }
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (auto& p : pv) { x0 = std::min(x0, p.X); y0 = std::min(y0, p.Y); x1 = std::max(x1, p.X); y1 = std::max(y1, p.Y); }
    float span = std::max(x1 - x0, y1 - y0);
    if (!(span > 6 && span < 3 * W)) return false;
    float cs = std::max(span / 150.f, 1.5f);
    float ox = x0 - 2 * cs, oy = y0 - 2 * cs;
    int gw = (int)((x1 - x0) / cs) + 5, gh = (int)((y1 - y0) / cs) + 5;
    auto& m = cm_.m; m.assign((size_t)gw * gh, 0);
    for (auto& tr : M.tri) {
        float ax2 = (pv[tr[0]].X - ox) / cs, ay2 = (pv[tr[0]].Y - oy) / cs;
        float bx2 = (pv[tr[1]].X - ox) / cs, by2 = (pv[tr[1]].Y - oy) / cs;
        float cx2 = (pv[tr[2]].X - ox) / cs, cy2 = (pv[tr[2]].Y - oy) / cs;
        float area = (bx2 - ax2) * (cy2 - ay2) - (by2 - ay2) * (cx2 - ax2);
        if (std::fabs(area) < 1e-4f) continue;
        int i0 = std::max(0, (int)std::floor(std::min({ax2, bx2, cx2}))), i1 = std::min(gw - 1, (int)std::ceil(std::max({ax2, bx2, cx2})));
        int j0 = std::max(0, (int)std::floor(std::min({ay2, by2, cy2}))), j1 = std::min(gh - 1, (int)std::ceil(std::max({ay2, by2, cy2})));
        for (int j = j0; j <= j1; ++j) for (int i = i0; i <= i1; ++i) {
            float px = i + 0.5f, py = j + 0.5f;
            float w0 = (bx2 - ax2) * (py - ay2) - (by2 - ay2) * (px - ax2);
            float w1 = (cx2 - bx2) * (py - by2) - (cy2 - by2) * (px - bx2);
            float w2 = (ax2 - cx2) * (py - cy2) - (ay2 - cy2) * (px - cx2);
            if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0)) m[(size_t)j * gw + i] = 1;
        }
    }
    cm_.rows.assign(gh, {});
    for (int j = 0; j < gh; ++j) for (int i = 0; i < gw;) {
        if (!m[(size_t)j * gw + i]) { ++i; continue; }
        int a = i; while (i < gw && m[(size_t)j * gw + i]) ++i;
        cm_.rows[j].push_back({(float)a, (float)i});
    }
    cm_.ox = ox; cm_.oy = oy; cm_.cs = cs; cm_.gw = gw; cm_.gh = gh; cm_.ok = true;
    return true;
}

bool LyricFloat::inCar(float x, float y) {
    if (!cm_.ok || cm_.frame != frameN_) return false;
    int i = (int)std::floor((x - cm_.ox) / cm_.cs), j = (int)std::floor((y - cm_.oy) / cm_.cs);
    return i >= 0 && j >= 0 && i < cm_.gw && j < cm_.gh && cm_.m[(size_t)j * cm_.gw + i];
}

// fill the current colour over the screen (or a circle) except the car silhouette and the ball
void LyricFloat::fillMasked(CanvasWrapper& c, float W, float H, const Circ* region, bool carHole, const Circ* ballHole, float yA, float yB) {
    bool car = carHole && cm_.ok && cm_.frame == frameN_;
    float y0 = 0, y1 = H;
    if (region) { y0 = std::max(0.f, region->y - region->r); y1 = std::min(H, region->y + region->r); }
    y0 = std::max(y0, yA); y1 = std::min(y1, yB);
    if (y1 <= y0) return;
    float hy0 = 1e9f, hy1 = -1e9f;
    if (car) { hy0 = cm_.oy; hy1 = cm_.oy + cm_.gh * cm_.cs; }
    if (ballHole) { hy0 = std::min(hy0, ballHole->y - ballHole->r); hy1 = std::max(hy1, ballHole->y + ballHole->r); }
    auto box = [&](float xa, float ya, float xb, float yb) {
        if (xb - xa < 0.5f || yb - ya < 0.25f) return;
        c.SetPosition(Vector2F{xa, ya}); c.FillBox(Vector2F{xb - xa, yb - ya});
    };
    if (!region) {
        float a = std::clamp(hy0, y0, y1), b = std::clamp(hy1, y0, y1);
        if (hy1 < hy0 || b <= a) { box(0, y0, W, y1); return; }
        box(0, y0, W, a); box(0, b, W, y1); y0 = a; y1 = b;
    }
    float band = std::max(2.f, H / 420.f);
    std::vector<std::pair<float, float>> holes;
    for (float y = y0; y < y1; y += band) {
        float yb = std::min(y + band, y1), yc = (y + yb) * 0.5f;
        float xa = 0, xb = W;
        if (region) {
            float dy = yc - region->y, h2 = region->r * region->r - dy * dy;
            if (h2 <= 0) continue;
            float hw = std::sqrt(h2); xa = std::max(0.f, region->x - hw); xb = std::min(W, region->x + hw);
        }
        holes.clear();
        if (car) {
            int j = (int)std::floor((yc - cm_.oy) / cm_.cs);
            if (j >= 0 && j < cm_.gh) for (auto& s : cm_.rows[j]) holes.push_back({cm_.ox + s.first * cm_.cs, cm_.ox + s.second * cm_.cs});
        }
        if (ballHole) {
            float dy = yc - ballHole->y, h2 = ballHole->r * ballHole->r - dy * dy;
            if (h2 > 0) { float hw = std::sqrt(h2); holes.push_back({ballHole->x - hw, ballHole->x + hw}); }
        }
        std::sort(holes.begin(), holes.end());
        float x = xa;
        for (auto& h : holes) { if (h.first > x) box(x, y, std::min(h.first, xb), yb); x = std::max(x, h.second); if (x >= xb) break; }
        if (x < xb) box(x, y, xb, yb);
    }
}

static unsigned char ub(float v) { return (unsigned char)std::clamp(v, 0.f, 255.f); }

int LyricFloat::songMood() {
    if (moodKey_ == trackKey_) return mood_;
    moodKey_ = trackKey_;
    static const std::set<std::string> sad{"cry", "crying", "cried", "tears", "tear", "alone", "lonely", "sad", "pain", "hurt", "hurts", "hurting",
        "broken", "break", "breaking", "goodbye", "gone", "lost", "lose", "losing", "miss", "missing", "cold", "die", "dying", "dead", "death",
        "empty", "sorry", "regret", "without", "leave", "leaving", "left", "fall", "falling", "fading", "fade", "ghost", "scars", "scar", "bleed",
        "bleeding", "numb", "rain", "dark", "darkness", "heartbreak", "heartbroken", "lie", "lies", "lying", "suffer", "grave", "funeral",
        "drown", "drowning", "sink", "sinking", "nobody", "never", "forget", "forgot", "memories", "memory", "ashes", "hollow", "pills", "demons"};
    static const std::set<std::string> vibe{"vibe", "vibes", "vibin", "vibing", "summer", "sun", "sunset", "sunshine", "night", "nights", "tonight",
        "drive", "driving", "ride", "riding", "cruise", "cruisin", "chill", "dance", "dancing", "high", "smoke", "slow", "wave", "waves", "city",
        "lights", "beach", "ocean", "sky", "stars", "moon", "party", "gold", "golden", "paradise", "dream", "dreams", "dreaming", "kiss", "sweet",
        "honey", "wine", "roll", "rollin", "glow", "neon", "bounce", "groove", "body", "move", "shine", "shining", "fly", "flying", "float", "breeze"};
    static const std::set<std::string> love{"love", "loving", "lovin", "lover", "loved", "heart", "baby", "babe", "darling", "honey", "hold",
        "touch", "forever", "beautiful", "pretty", "cherry", "blossom", "petals", "flower", "flowers", "spring", "romance", "together", "mine", "yours"};
    int ns = 0, nv = 0, n = 0, nl = 0;
    for (auto& L : lines_) {
        std::string w;
        for (size_t i = 0; i <= L.text.size(); ++i) {
            char ch = i < L.text.size() ? L.text[i] : ' ';
            if (std::isalpha((unsigned char)ch) || ch == '\'') { if (ch != '\'') w += (char)std::tolower((unsigned char)ch); continue; }
            if (w.empty()) continue;
            ++n; if (sad.count(w)) ++ns; if (vibe.count(w)) ++nv; if (love.count(w)) ++nl;
            w.clear();
        }
    }
    mood_ = n < 20 ? 0 : (ns > nv * 1.2f && ns > nl && ns * 100 >= n * 2) ? 2 : (nl * 100 >= n * 3 && nl >= nv) ? 1 : (nv * 100 >= n * 2.5f && nv >= ns) ? 3 : 0;
    static const char* names[4] = {"void", "sakura", "storm", "sunset"};
    cvarManager->log("[lyricfloat] song mood: " + std::string(names[mood_]) + " (sad words " + std::to_string(ns) + ", vibe words " + std::to_string(nv) + ", love words " + std::to_string(nl) + " of " + std::to_string(n) + ")");
    return mood_;
}

void LyricFloat::dimension(CanvasWrapper& c, double t) {
    double now = nowSec();
    float dt = (float)std::clamp(now - dimLast_, 0.0, 0.1); dimLast_ = now;
    std::string mode = cvs("lyricfloat_dimension");
    if (mode == "off") { dimPhase_ = 0; trail_.clear(); portalReq_ = false; return; }
    CameraWrapper cam = gameWrapper->GetCamera();
    if (cam.IsNull()) return;
    Vector camLoc = cam.GetLocation(), fwd = fwdOf(cam.GetRotation());
    Vector2 scr = c.GetSize(); float W = (float)scr.X, H = (float)scr.Y;
    float fov = cam.GetFOV(); if (fov < 20 || fov > 150) fov = 90;
    float focal = (W * 0.5f) / std::tan(fov * 3.14159265f / 360.f);

    bool haveBall = false; Vector bl = camLoc; float ballR = 92.75f;
    ServerWrapper sv = gameWrapper->GetCurrentGameState();
    if (!sv.IsNull()) {
        BallWrapper b = sv.GetBall();
        if (!b.IsNull()) { bl = b.GetLocation(); haveBall = true; float r = b.GetRadius(); if (r > 40 && r < 400) ballR = r; }
    }
    if (haveBall) {
        Vector d = sub(bl, prevBall_);
        if (dt > 0.0005f && dot(d, d) < 1500.f * 1500.f) ballVel_ = lerpV(ballVel_, mul(d, 1.f / dt), 0.35f);
        else { ballVel_ = V(0, 0, 0); trail_.clear(); }          // reset / goal: no streak across the map
        prevBall_ = bl;
    }

    // --- triggers ---
    auto openPortal = [&]() {
        if (!haveBall) return;
        float sp = std::sqrt(dot(ballVel_, ballVel_));
        Vector P;
        if (sp > 350) { float k = std::clamp(0.55f, 450.f / sp, 1500.f / sp); P = add(bl, mul(ballVel_, k)); }
        else { Vector away = sub(bl, camLoc); away.Z = 0; float l = std::sqrt(dot(away, away)); away = l > 1 ? mul(away, 1 / l) : V(1, 0, 0); P = add(add(bl, mul(away, 650)), V(0, 0, 180)); }
        P.X = std::clamp(P.X, -3700.f, 3700.f); P.Y = std::clamp(P.Y, -4700.f, 4700.f); P.Z = std::clamp(P.Z, 260.f, 1750.f);
        portalPos_ = P; portalAt_ = now; dimPhase_ = 1;
        dimLook_ = 0;                                              // one world: space
        cvarManager->log("[lyricfloat] black hole -> space");
    };
    auto enter = [&]() {
        dimPhase_ = 2; dimSince_ = now; dimFlash_ = now; trail_.clear(); stormNext_ = now + 0.6;
        Vector hf = V(fwd.X, fwd.Y, 0); float l = std::sqrt(dot(hf, hf)); hf = l > 0.05f ? mul(hf, 1 / l) : V(1, 0, 0);
        sunDir_ = add(mul(hf, 0.995f), V(0, 0, 0.07f));          // sun ahead, just over the horizon
    };
    auto leave = [&]() { dimPhase_ = 0; dimFlash_ = now; dimLeft_ = now; trail_.clear(); autoDim_ = false; };
    if (portalReq_) {
        portalReq_ = false;
        if (dimPhase_ == 0) { openPortal(); autoDim_ = false; }
        else if (dimPhase_ == 1) enter();
        else leave();
    }
    if (mode == "auto" && !lines_.empty()) {
        if (dimPhase_ == 0 && now - dimLeft_ > 2.0) {
            for (size_t i = 0; i < lines_.size(); ++i) {
                const Line& L = lines_[i];
                if (!L.hook || (i > 0 && lines_[i - 1].hook)) continue;          // chorus start only
                if (t >= L.t - 1.4 && t < L.t - 0.5 && lastHookIdx_ != L.idx) {
                    lastHookIdx_ = L.idx;
                    size_t k = i; while (k + 1 < lines_.size() && lines_[k + 1].hook) ++k;
                    dimEndSong_ = lines_[k].end; dimStartSong_ = L.t;
                    openPortal(); autoDim_ = dimPhase_ == 1;
                    break;
                }
            }
        }
        if (dimPhase_ == 2 && autoDim_ && (t > dimEndSong_ + 0.2 || t < dimStartSong_ - 4.0)) leave();
    }
    if (dimPhase_ == 2 && !autoDim_ && now - dimSince_ > cvf("lyricfloat_dim_len")) leave();
    if (dimPhase_ == 2 && now - dimSince_ > 30) leave();

    // --- portal moves onto the ball's path, the ball enters ---
    const float PR = 260.f;
    float pr = 0;
    if (dimPhase_ == 1) {
        float age = (float)(now - portalAt_);
        pr = PR * (1 - std::pow(1 - std::clamp(age / 0.5f, 0.f, 1.f), 3.f));
        if (haveBall) {
            if (age > 0.5f) {
                Vector goal = add(bl, mul(ballVel_, 0.12f));
                float k = 1 - std::exp(-dt * (0.6f + 3.f * (age - 0.5f)));
                portalPos_ = lerpV(portalPos_, goal, k);
            }
            Vector d = sub(bl, portalPos_);
            if (age > 0.25f && dot(d, d) < (pr * 0.75f) * (pr * 0.75f)) enter();
        }
        if (age > 4.5f) enter();
    }
    if (dimPhase_ == 0) return;

    // --- screen positions ---
    Circ ball{0, 0, 0}; bool ballVis = false;
    if (haveBall) {
        float d = dot(sub(bl, camLoc), fwd);
        if (d > 120) { Vector2F p = c.ProjectF(bl); ball = {p.X, p.Y, ballR * focal / d}; ballVis = p.X > -ball.r && p.X < W + ball.r && p.Y > -ball.r && p.Y < H + ball.r; }
    }
    CarWrapper car = gameWrapper->GetLocalCar();
    float dCar = 0; carMask(c, car, camLoc, fwd, W, dCar);
    Rotator r0{0, 0, 0};

    if (dimPhase_ == 1) {
        float d = dot(sub(portalPos_, camLoc), fwd);
        if (d < 150) return;
        Vector2F p = c.ProjectF(portalPos_);
        float r = pr * focal / d;
        if (r < 2 || p.X < -3 * r || p.X > W + 3 * r || p.Y < -3 * r || p.Y > H + 3 * r) return;
        float age = (float)(now - portalAt_);
        // outer haze
        if (ring_) {
            c.SetColor((char)ub(235), (char)ub(240), (char)255, (char)ub(150));
            float sz = r * 4.f * 1.5f; c.SetPosition(Vector2F{p.X - sz / 2, p.Y - sz / 2});
            c.DrawRotatedTile(ring_.get(), r0, sz, sz, 0, 0, 512, 512, 0.5f, 0.5f);
        }
        auto ell = [&](float a, float b, float from, float to, float w, unsigned char al, float wob) {
            c.SetColor((char)255, (char)255, (char)255, (char)al);
            const int N = 48; Vector2F prev{};
            for (int i = 0; i <= N; ++i) {
                float an = from + (to - from) * i / N;
                float k = 1 + wob * std::sin(an * 7 + age * 9.f);
                Vector2F q{p.X + a * k * std::cos(an), p.Y + b * k * std::sin(an)};
                if (i) c.DrawLine(prev, q, std::max(1.f, w));
                prev = q;
            }
        };
        const float PI = 3.14159265f;
        // back half of the disk (hidden behind the hole where it crosses it)
        for (int g = 0; g < 3; ++g) ell(r * 2.3f, r * 0.34f, PI, 2 * PI, r * (0.5f - 0.15f * g), (unsigned char)(40 + 60 * g), 0.04f);
        // the hole
        c.SetColor((char)0, (char)0, (char)0, (char)255);
        Circ hole{p.X, p.Y, r};
        float dBall = haveBall ? dot(sub(bl, camLoc), fwd) : 1e9f;
        fillMasked(c, W, H, &hole, cm_.ok && dCar < d, ballVis && dBall < d ? &ball : nullptr);
        // lensed arch over the top
        for (int g = 0; g < 3; ++g) ell(r * 1.16f, r * 1.16f, PI * 1.03f, PI * 1.97f, r * (0.32f - 0.1f * g), (unsigned char)(50 + 70 * g), 0.02f);
        // photon ring hugging the hole
        if (ring_) {
            c.SetColor((char)255, (char)255, (char)255, (char)255);
            float sz = r * 4.f; c.SetPosition(Vector2F{p.X - sz / 2, p.Y - sz / 2});
            c.DrawRotatedTile(ring_.get(), r0, sz, sz, 0, 0, 512, 512, 0.5f, 0.5f);
        }
        // front half of the disk
        for (int g = 0; g < 3; ++g) ell(r * 2.3f, r * 0.34f, 0, PI, r * (0.5f - 0.15f * g), (unsigned char)(50 + 70 * g), 0.04f);
        // crackle: white lightning off the rim, new shape every 60 ms
        unsigned s = (unsigned)(now * 16.0) * 2654435761u;
        auto rnd = [&]() { s = s * 1664525u + 1013904223u; return (s >> 8) / 16777216.f; };
        for (int b = 0; b < 7; ++b) {
            float an = rnd() * 2 * PI, len = r * (0.25f + 0.55f * rnd());
            Vector2F q{p.X + r * 1.02f * std::cos(an), p.Y + r * 1.02f * std::sin(an)};
            for (int k = 0; k < 5; ++k) {
                float a2 = an + (rnd() - 0.5f) * 1.3f, st = len / 5;
                Vector2F n{q.X + st * std::cos(a2), q.Y + st * std::sin(a2)};
                c.SetColor((char)200, (char)225, (char)255, (char)60); c.DrawLine(q, n, std::max(2.f, r * 0.06f));
                c.SetColor((char)255, (char)255, (char)255, (char)230); c.DrawLine(q, n, std::max(1.f, r * 0.015f));
                q = n;
            }
        }
        return;
    }

    // --- inside: everything but the car and the ball is gone ---
    auto inHole = [&](float x, float y) {
        if (ballVis) { float dx = x - ball.x, dy = y - ball.y; if (dx * dx + dy * dy < ball.r * ball.r) return true; }
        return inCar(x, y);
    };
    auto band = [&](float ya, float yb, Col col, float a) {
        c.SetColor((char)ub(col.r), (char)ub(col.g), (char)ub(col.b), (char)ub(a));
        fillMasked(c, W, H, nullptr, true, ballVis ? &ball : nullptr, ya, yb);
    };
    auto mix = [](Col a, Col b, float f) { f = std::clamp(f, 0.f, 1.f); return Col{a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f}; };
    struct Run { Vector2F a, b; int kind; };
    std::vector<Run> runs;
    auto addLine2 = [&](Vector2F a, Vector2F b, int kind) {       // clip to the screen, skip the car and ball
        float t0 = 0, t1 = 1, dx = b.X - a.X, dy = b.Y - a.Y;
        auto clip = [&](float p, float q) {
            if (std::fabs(p) < 1e-6f) return q >= 0;
            float r = q / p;
            if (p < 0) { if (r > t1) return false; if (r > t0) t0 = r; }
            else { if (r < t0) return false; if (r < t1) t1 = r; }
            return true;
        };
        if (!clip(-dx, a.X) || !clip(dx, W - a.X) || !clip(-dy, a.Y) || !clip(dy, H - a.Y)) return;
        Vector2F p0{a.X + dx * t0, a.Y + dy * t0}, p1{a.X + dx * t1, a.Y + dy * t1};
        float len = std::hypot(p1.X - p0.X, p1.Y - p0.Y);
        int n = std::max(1, (int)(len / 5.f)), start = -1;
        for (int i = 0; i <= n; ++i) {
            float f = (float)i / n;
            bool h = inHole(p0.X + (p1.X - p0.X) * f, p0.Y + (p1.Y - p0.Y) * f);
            if (!h && start < 0) start = i;
            if ((h || i == n) && start >= 0) {
                int end = h ? i - 1 : i;
                float fa = (float)start / n, fb = (float)end / n;
                if (end > start) runs.push_back({{p0.X + (p1.X - p0.X) * fa, p0.Y + (p1.Y - p0.Y) * fa}, {p0.X + (p1.X - p0.X) * fb, p0.Y + (p1.Y - p0.Y) * fb}, kind});
                start = -1;
            }
        }
    };
    auto addSeg = [&](Vector A, Vector B, int kind) {                // 3D line, cut at the near plane
        float da = dot(sub(A, camLoc), fwd), db = dot(sub(B, camLoc), fwd);
        const float nr = 40;
        if (da < nr && db < nr) return;
        if (da < nr) A = lerpV(A, B, (nr - da) / (db - da));
        else if (db < nr) B = lerpV(B, A, (nr - db) / (da - db));
        addLine2(c.ProjectF(A), c.ProjectF(B), kind);
    };
    float u = std::max(1.f, H / 1080.f);
    auto drawRuns = [&](const Col* kc, int nk, float wGlow, float wCore, float aGlow, float aCore) {
        for (int pass = 0; pass < 2; ++pass)
            for (int k = 0; k < nk; ++k) {
                Col cc = kc[k];
                if (pass == 0) c.SetColor((char)ub(cc.r), (char)ub(cc.g), (char)ub(cc.b), (char)ub(aGlow));
                else c.SetColor((char)ub(cc.r * 0.6f + 100), (char)ub(cc.g * 0.6f + 100), (char)ub(cc.b * 0.6f + 100), (char)ub(aCore));
                for (auto& rn : runs) if (rn.kind == k) c.DrawLine(rn.a, rn.b, (pass == 0 ? wGlow : wCore) * u);
            }
    };
    static std::vector<std::pair<Vector, float>> stars = [] {
        std::vector<std::pair<Vector, float>> o; unsigned s = 12345u;
        auto rnd = [&]() { s = s * 1664525u + 1013904223u; return (s >> 8) / 16777216.f; };
        for (int i = 0; i < 520; ++i) {
            float z = rnd() * 2 - 1, a = rnd() * 6.2831853f, q = std::sqrt(1 - z * z);
            o.push_back({V(q * std::cos(a), q * std::sin(a), z), rnd()});
        }
        return o;
    }();
    auto drawStars = [&](float minZ, float k) {
        for (size_t i = 0; i < stars.size(); ++i) {
            const Vector& dir = stars[i].first; float b = stars[i].second;
            if (dot(dir, fwd) < 0.1f || dir.Z < minZ) continue;
            Vector2F p = c.ProjectF(add(camLoc, mul(dir, 40000.f)));
            if (p.X < 0 || p.Y < 0 || p.X > W || p.Y > H || inHole(p.X, p.Y)) continue;
            float tw = 0.65f + 0.35f * std::sin((float)now * (1.5f + 3 * b) + i);
            float sz = (b > 0.93f ? 3.f : b > 0.7f ? 2.f : 1.2f) * u;
            c.SetColor((char)ub(200 + 55 * b), (char)ub(210 + 45 * b), (char)255, (char)ub(255 * k * tw * (0.35f + 0.65f * b)));
            c.SetPosition(Vector2F{p.X - sz / 2, p.Y - sz / 2}); c.FillBox(Vector2F{sz, sz});
        }
    };
    auto hash = [](unsigned i, unsigned k) { unsigned h = i * 374761393u + k * 668265263u; h = (h ^ (h >> 13)) * 1274126177u; return ((h ^ (h >> 16)) & 0xffffff) / 16777216.f; };

    if (dimLook_ == 0) {
        band(0, H, Col{0, 0, 0}, 255);
        // image drawn over the void, cut around the car and the ball (strips where they overlap)
        auto tile = [&](ImageWrapper* img, float x, float y, float w, float h, float u0, float v0, float uw, float vh, Col col, float al) {
            if (!img || w < 1 || h < 1 || x > W || y > H || x + w < 0 || y + h < 0) return;
            c.SetColor((char)ub(col.r), (char)ub(col.g), (char)ub(col.b), (char)ub(al));
            auto put = [&](float xa, float ya, float xb, float yb) {
                if (xb - xa < 0.5f || yb - ya < 0.25f) return;
                c.SetPosition(Vector2F{xa, ya});
                c.DrawRotatedTile(img, r0, xb - xa, yb - ya, u0 + (xa - x) / w * uw, v0 + (ya - y) / h * vh, (xb - xa) / w * uw, (yb - ya) / h * vh, 0.5f, 0.5f);
            };
            float X0 = std::max(x, 0.f), Y0 = std::max(y, 0.f), X1 = std::min(x + w, W), Y1 = std::min(y + h, H);
            bool car = cm_.ok && cm_.frame == frameN_;
            float hx0 = 1e9f, hx1 = -1e9f, hy0 = 1e9f, hy1 = -1e9f;
            if (car) { hx0 = cm_.ox; hx1 = cm_.ox + cm_.gw * cm_.cs; hy0 = cm_.oy; hy1 = cm_.oy + cm_.gh * cm_.cs; }
            if (ballVis) { hx0 = std::min(hx0, ball.x - ball.r); hx1 = std::max(hx1, ball.x + ball.r); hy0 = std::min(hy0, ball.y - ball.r); hy1 = std::max(hy1, ball.y + ball.r); }
            if (hy1 < Y0 || hy0 > Y1 || hx1 < X0 || hx0 > X1) { put(X0, Y0, X1, Y1); return; }
            float a = std::clamp(hy0, Y0, Y1), b = std::clamp(hy1, Y0, Y1);
            put(X0, Y0, X1, a); put(X0, b, X1, Y1);
            float bh = std::max(2.f, H / 420.f);
            std::vector<std::pair<float, float>> holes;
            for (float yy = a; yy < b; yy += bh) {
                float yb = std::min(yy + bh, b), yc = (yy + yb) * 0.5f;
                holes.clear();
                if (car) { int j = (int)std::floor((yc - cm_.oy) / cm_.cs); if (j >= 0 && j < cm_.gh) for (auto& s : cm_.rows[j]) holes.push_back({cm_.ox + s.first * cm_.cs, cm_.ox + s.second * cm_.cs}); }
                if (ballVis) { float dy = yc - ball.y, h2 = ball.r * ball.r - dy * dy; if (h2 > 0) { float hw = std::sqrt(h2); holes.push_back({ball.x - hw, ball.x + hw}); } }
                std::sort(holes.begin(), holes.end());
                float xx = X0;
                for (auto& hl : holes) { if (hl.first > xx) put(xx, yy, std::min(hl.first, X1), yb); xx = std::max(xx, hl.second); if (xx >= X1) break; }
                if (xx < X1) put(xx, yy, X1, yb);
            }
        };
        float yaw0 = std::atan2(sunDir_.Y, sunDir_.X);
        auto skyDir = [&](float dyaw, float elevDeg) { float e = elevDeg / 57.2958f, y = yaw0 + dyaw; return V(std::cos(e) * std::cos(y), std::cos(e) * std::sin(y), std::sin(e)); };
        // nebulas (two, on opposite sides)
        if (nebulaImg_) {
            const float nb[2][3] = {{0.25f, 12.f, 0.f}, {3.3f, -4.f, 1.f}};
            for (auto& n : nb) {
                Vector d = skyDir(n[0], n[1]);
                if (dot(d, fwd) < 0.2f) continue;
                Vector2F p = c.ProjectF(add(camLoc, mul(d, 40000.f)));
                float w = focal * 2.1f, h = w * 0.5f;
                Col tint = n[2] > 0.5f ? Col{150, 200, 255} : Col{255, 255, 255};
                tile(nebulaImg_.get(), p.X - w / 2, p.Y - h / 2, w, h, n[2] > 0.5f ? 2048.f : 0.f, 0, n[2] > 0.5f ? -2048.f : 2048.f, 1024, tint, 235);
            }
        }
        drawStars(-2.f, 1.f);
        // planets (baked, light from the upper left): yaw from where you entered, elevation, size (degrees), atlas cell
        if (planetsImg_) {
            struct Pl { float dyaw, elev, rad, u, v, w, h; };
            static const Pl P[7] = {{0.42f, 13, 6.5f, 0, 0, 1024, 512},     // saturn
                                    {-0.70f, 21, 5.5f, 1024, 0, 512, 512},  // jupiter
                                    {1.30f, 9, 4.0f, 1536, 0, 512, 512},    // earth
                                    {-1.45f, 7, 3.2f, 0, 512, 512, 512},    // neptune
                                    {2.25f, 16, 2.4f, 512, 512, 512, 512},  // mars
                                    {-2.35f, 25, 2.8f, 1024, 512, 512, 512},// moon
                                    {3.05f, 12, 5.0f, 1536, 512, 512, 512}};// rose
            for (auto& pl : P) {
                Vector d = skyDir(pl.dyaw, pl.elev);
                if (dot(d, fwd) < 0.1f) continue;
                Vector2F p = c.ProjectF(add(camLoc, mul(d, 40000.f)));
                float k = focal * std::tan(pl.rad / 57.2958f) / (0.46f * 512.f);   // screen px per atlas px
                float w = pl.w * k, h = pl.h * k;
                tile(planetsImg_.get(), p.X - w / 2, p.Y - h / 2, w, h, pl.u, pl.v, pl.w, pl.h, Col{255, 255, 255}, 255);
            }
        }
        // blue trail behind the ball
        if (haveBall) { trail_.push_back({now, bl}); }
        while (!trail_.empty() && now - trail_.front().first > 0.55) trail_.erase(trail_.begin());
        std::vector<std::pair<Vector2F, float>> tp;   // point, age 0..1
        for (auto& e : trail_) {
            float d = dot(sub(e.second, camLoc), fwd);
            if (d < 150) { tp.clear(); continue; }
            tp.push_back({c.ProjectF(e.second), (float)((now - e.first) / 0.55)});
        }
        if (tp.size() >= 2 && ballVis) {
            const float wk[3] = {1.6f, 0.9f, 0.35f}; const unsigned char al[3] = {40, 90, 220};
            const Col cl[3] = {{40, 110, 255}, {70, 160, 255}, {200, 235, 255}};
            for (int g = 0; g < 3; ++g) {
                for (size_t i = 1; i < tp.size(); ++i) {
                    float f = 1 - tp[i].second;
                    Vector2F a = tp[i - 1].first, b = tp[i].first;
                    if (inCar((a.X + b.X) / 2, (a.Y + b.Y) / 2)) continue;
                    c.SetColor((char)ub(cl[g].r), (char)ub(cl[g].g), (char)ub(cl[g].b), (char)ub(al[g] * f));
                    c.DrawLine(a, b, std::max(1.f, ball.r * wk[g] * (0.25f + 0.75f * f)));
                }
            }
        }
    }
    // glowing rim on the ball
    if (ballVis && ring_) {
        Col rc = dimLook_ == 1 ? Col{255, 190, 215} : dimLook_ == 3 ? Col{255, 150, 200} : Col{200, 225, 255};
        c.SetColor((char)ub(rc.r), (char)ub(rc.g), (char)ub(rc.b), (char)170);
        float sz = ball.r * 4.f; c.SetPosition(Vector2F{ball.x - sz / 2, ball.y - sz / 2});
        c.DrawRotatedTile(ring_.get(), r0, sz, sz, 0, 0, 512, 512, 0.5f, 0.5f);
    }
}

// white flash on the way in and out (drawn over everything)
void LyricFloat::dimOverlay(CanvasWrapper& c) {
    float a = (float)std::exp(-(nowSec() - dimFlash_) * 5.5);
    if (a < 0.02f) return;
    Vector2 scr = c.GetSize();
    c.SetColor((char)255, (char)255, (char)255, (char)ub(255 * std::min(1.f, a * 1.1f)));
    c.SetPosition(Vector2F{0, 0}); c.FillBox(Vector2F{(float)scr.X, (float)scr.Y});
}

void LyricFloat::drawEdit(CanvasWrapper& c, const Line& L, double t, Vector camLoc, Vector fwd, float focal, Vector2 scr,
                          const Vector* ballLoc, float ballR, CarWrapper& car) {
    double now = nowSec();
    float dt = (float)std::clamp(now - lastFrame_, 0.0, 0.1); lastFrame_ = now;
    float W = (float)scr.X, H = (float)scr.Y;
    float glowS = std::clamp(cvf("lyricfloat_glow") / 7.f, 0.f, 1.6f);
    float sizeK = std::clamp(cvf("lyricfloat_size") / 200.f, 0.4f, 1.6f);
    float auraMode = cvf("lyricfloat_aura");
    bool aura = auraMode > 0.5f;

    // which word is being sung right now
    int wi = -1;
    for (size_t i = 0; i < L.wordT.size() && i < L.words.size(); ++i) if (t >= L.wordT[i] - 0.03) wi = (int)i;
    double wStart = 0, wEnd = 0;
    if (wi >= 0) {
        wStart = L.wordT[wi];
        wEnd = wi + 1 < (int)L.words.size() ? L.wordT[wi + 1] : L.end + 0.4;
        if (t >= wEnd) wi = -1;
    }

    // ball on screen
    bool ballVis = false; Vector2F bp{W * 0.5f, H * 0.45f}; float bR = 0;
    if (ballLoc) {
        float d = dot(sub(*ballLoc, camLoc), fwd);
        if (d > 120) {
            bp = c.ProjectF(*ballLoc); bR = ballR * focal / d;
            ballVis = bp.X > -bR && bp.X < W + bR && bp.Y > -bR && bp.Y < H + bR;
        }
    }

    if (wi >= 0) {
        long key = (long)L.idx * 1000 + wi;
        if (key != ew_.key) {
            if (ew_.key != -1 && now - ew_.lastSeen < 0.3) { ewPrev_ = ew_; ewPrev_.born = now; }   // old word flies out
            bool idle = ew_.key == -1 || now - ew_.lastSeen > 0.6;
            EditWord n; n.key = key; n.born = now;
            std::string raw = L.text.substr(L.words[wi].first, L.words[wi].second);
            auto txt = utf8(raw);
            auto punct = [](uint32_t ch) { return ch == ',' || ch == '.' || ch == '!' || ch == '?' || ch == ';' || ch == ':' || ch == '"' || ch == '(' || ch == ')' || ch == 0x201C || ch == 0x201D || ch == 0x2026; };
            while (!txt.empty() && punct(txt.back())) txt.pop_back();
            while (!txt.empty() && punct(txt.front())) txt.erase(txt.begin());
            if (txt.empty()) txt = utf8(raw);
            std::vector<uint32_t> xs;                                // other script: the song's word atlas has it whole
            if (xf_ && !editFonts_.empty()) {
                bool miss = false; for (uint32_t ch : txt) if (ch != ' ' && !editFonts_[0].glyphs.count(ch)) { miss = true; break; }
                if (miss) { std::string k; char b[16]; for (uint32_t ch : txt) { snprintf(b, sizeof b, "%x,", ch); k += b; }
                            auto it = xw_.find(k); if (it != xw_.end()) xs = it->second; }
            }
            // which font / colour: emphasis words (held long, or the line's longest word) go red in another font,
            // a few other words switch font too. Same word in the same song = same look every time.
            size_t fi = 0; bool emph = false;
            n.col = editColor(L);
            if (cv("lyricfloat_edit_mix") && editFonts_.size() > 1) {
                size_t longest = 0; for (auto& w : L.words) longest = std::max(longest, w.second);
                double dur = wEnd - wStart;
                size_t len = txt.size();
                emph = len >= 3 && (dur >= 0.55 || (len >= 6 && len == longest));
                size_t hh = std::hash<std::string>{}(normalize(raw)) ;
                if (emph) { fi = 1 + hh % (editFonts_.size() - 1); n.col = Col{255, 34, 46}; n.whiten = 0.06f; n.emph = true; }
                else if (hh % 5 == 0 && len >= 3) fi = 1 + (hh / 5) % (editFonts_.size() - 1);
            }
            if (fi == 2) { for (size_t q = 0; q < txt.size(); ++q) if (q == 0) txt[q] = upperCp(txt[q]); }   // gothic reads better in mixed case
            else for (auto& ch : txt) ch = upperCp(ch);
            n.txt = txt;
            n.f = &editFonts_[fi];
            if (!xs.empty()) { n.txt = xs; n.f = &editFonts_[0]; }
            else {
                for (uint32_t ch : txt) if (!n.f->glyphs.count(ch)) { n.f = &editFonts_[0]; break; }
                for (uint32_t ch : txt) if (!n.f->glyphs.count(ch)) { if (!fonts_.empty()) n.f = &fonts_[0]; break; }   // no atlas yet
            }
            ew_ = n;
            flashAt_ = now;
            if (idle) anchor_ = ballVis ? bp : Vector2F{W * 0.5f, H * 0.45f};   // refined below by the spot
        }
        ew_.lastSeen = now;
    } else if (ew_.key != -1 && now - ew_.lastSeen > 0.05) {
        ewPrev_ = ew_; ewPrev_.born = now; ew_.key = -1;      // line over: the word flies out
    }
    float flash = (float)std::exp(-(now - flashAt_) * 7.0);

    // where the word sits: next to the ball (default), on the backboard when the play is at a goal,
    // or in the air a bit away from the car while it flies. Same "spot" setting as the classic style.
    auto proj = [&](Vector P, Vector2F& out, float m) {
        float d = dot(sub(P, camLoc), fwd); if (d < 150) return false;
        out = c.ProjectF(P);
        float mx = W * (1 - m) / 2, my = H * (1 - m) / 2;
        return out.X > mx && out.X < W - mx && out.Y > my && out.Y < H - my;
    };
    Vector right = V(-fwd.Y, fwd.X, 0);
    { float rl = std::sqrt(right.X * right.X + right.Y * right.Y); right = rl > 1e-3f ? mul(right, 1 / rl) : V(0, 1, 0); }
    bool aerial = false; Vector carLoc{0, 0, 0};
    if (!car.IsNull()) { carLoc = car.GetLocation(); aerial = !car.IsOnGround() && !car.IsOnWall() && carLoc.Z > 220; }
    float gs = fwd.Y >= 0 ? 1.f : -1.f;                     // the backboard the camera looks at
    Vector board = V(0, gs * (5120 - 20), 1300);
    Vector2F boardP{}, airP{};
    bool boardOk = proj(board, boardP, eSpot_ == 1 ? 0.95f : 0.8f);
    // air spot: beside the car on the side away from the ball, a little above it (so the car flies "into" the word)
    float side = 1.f;
    if (ballLoc) side = dot(sub(*ballLoc, carLoc), right) > 0 ? -1.f : 1.f;
    Vector airTarget = add(add(carLoc, mul(right, side * 650.f)), V(0, 0, 260));
    airTarget.Z = std::clamp(airTarget.Z, 200.f, 1800.f);
    if (eSpot_ != 2) eAirPos_ = airTarget;
    eAirPos_ = lerpV(eAirPos_, airTarget, 1.f - std::exp(-dt * 6.f));
    bool airOk = !car.IsNull() && proj(eAirPos_, airP, 1.0f);
    std::string mode = cvs("lyricfloat_spot");
    int desired = 0;
    if (mode == "backboard") desired = boardOk ? 1 : 0;
    else if (mode == "air") desired = airOk ? 2 : 0;
    else if (mode == "ball") desired = 0;
    else if (aerial && airOk) desired = 2;
    else if (boardOk && std::fabs(fwd.Y) > 0.5f && (!ballVis || std::fabs(ballLoc->Y - board.Y) < 2800)) desired = 1;   // looking at a goal, ball near it (or no ball)
    if (desired != eWant_) { eWant_ = desired; eWantSince_ = now; }
    if (eWant_ != eSpot_ && now - eWantSince_ > (eWant_ == 2 ? 0.15 : 0.45)) eSpot_ = eWant_;
    if (eSpot_ == 1 && !boardOk) eSpot_ = 0;
    if (eSpot_ == 2 && !airOk) eSpot_ = 0;
    Vector2F target = eSpot_ == 1 ? boardP : eSpot_ == 2 ? airP : ballVis ? bp : Vector2F{W * 0.5f, H * 0.45f};
    float wantScale = eSpot_ == 0 ? 1.f : 0.8f;
    eScale_ += (wantScale - eScale_) * (1.f - std::exp(-dt * 5.f));
    float kf = 1.f - std::exp(-dt * (eSpot_ == 2 ? 6.f : 3.f));
    anchor_.X += (target.X - anchor_.X) * kf; anchor_.Y += (target.Y - anchor_.Y) * kf;

    if (ew_.key != -1 && ew_.f) {
        Font& F = *ew_.f;
        float w1 = 0; for (uint32_t ch : ew_.txt) { auto it = F.glyphs.find(ch); w1 += it != F.glyphs.end() ? it->second.adv : F.size * 0.5f; }
        float s = std::min(0.66f * W / std::max(1.f, w1), 0.30f * H / std::max(1.f, F.cap)) * sizeK * eScale_;
        s = std::min(s, 0.94f * W / std::max(1.f, w1));
        float half = w1 * s / 2, capH = F.cap * s;
        float cx = half > 0.47f * W ? W / 2 : std::clamp(anchor_.X, half + 0.03f * W, W - half - 0.03f * W);
        float cy = std::clamp(anchor_.Y, capH / 2 + 0.05f * H, H - capH / 2 - 0.08f * H);
        float since = (float)(now - ew_.born);
        float settle = 1.f + 0.12f * std::exp(-since * 14.f);                 // instant cut-in, tiny scale settle
        size_t n = ew_.txt.size(), shown = n;
        if (n >= 7) {                                                          // long words type on
            float typeDur = (float)std::min(0.24, std::max(0.08, (wEnd - wStart) * 0.5));
            shown = (size_t)std::ceil(n * std::clamp(since / typeDur, 0.f, 1.f));
            shown = std::max<size_t>(shown, std::min<size_t>(n, 3));
        }
        ew_.board = eSpot_ == 1;
        if (ew_.board) {
            // flat on the backboard: lay the word out in atlas px around (0,0), k = world units per atlas px
            float capW = std::min(560.f * sizeK, 3400.f * F.cap / std::max(1.f, w1));   // cap height on the wall (uu)
            Warp& wp = ew_.wp;
            wp = Warp{0, gs * (5120 - 20), 1300, -gs, 0, 0, 0, 0, -1, capW / std::max(1.f, F.cap), 0, 0,
                      camLoc.X, camLoc.Y, camLoc.Z, fwd.X, fwd.Y, fwd.Z};
            // ball in front of the board: cut the hole where the ball covers the word
            Vector2F hole{0, 0}; float holeR = 0;
            if (ballLoc && ballVis) {
                float dy = ballLoc->Y - camLoc.Y;
                if (std::fabs(dy) > 1) {
                    float tt = (wp.oy - camLoc.Y) / dy;
                    if (tt > 1) {
                        Vector P = add(camLoc, mul(sub(*ballLoc, camLoc), tt));
                        hole = Vector2F{(P.X - wp.ox) * wp.ux / wp.k, -(P.Z - wp.oz) / wp.k};
                        holeR = ballR * tt / wp.k * 0.98f;
                    }
                }
            }
            ew_.cx = 0; ew_.cy = 0; ew_.s = settle;
            editWord(c, F, ew_.txt, shown, 0, 0, settle, ew_.col, 1.f, ew_.emph ? glowS * (0.45f + 0.55f * flash) : 0.f, 1.f,
                     hole, holeR, ew_.whiten, &wp);
        } else {
            ew_.cx = cx; ew_.cy = cy; ew_.s = s * settle;
            editWord(c, F, ew_.txt, shown, cx, cy, s * settle, ew_.col, 1.f, ew_.emph ? glowS * (0.45f + 0.55f * flash) : 0.f, 1.f,
                     bp, ballVis ? bR * 0.98f : 0.f, ew_.whiten);
        }
    }

    // previous word: zoom-blur out (stretched, fading copies)
    if (ewPrev_.key != -1 && ewPrev_.f) {
        float p = (float)(now - ewPrev_.born) / 0.25f;
        if (p >= 1) ewPrev_.key = -1;
        else {
            float a = (1 - p) * (1 - p);
            for (int i = 3; i >= 0; --i) {
                float sc = ewPrev_.s * (1 + (0.06f + 0.09f * i) * (0.3f + p * 2.2f));
                editWord(c, *ewPrev_.f, ewPrev_.txt, ewPrev_.txt.size(), ewPrev_.cx, ewPrev_.cy, sc, ewPrev_.col,
                         a * (i == 0 ? 0.7f : 0.35f / i), 0.f, i == 0 ? 0.5f : 0.f, bp, ewPrev_.board ? 0.f : (ballVis ? bR * 0.98f : 0.f), ewPrev_.whiten,
                         ewPrev_.board ? &ewPrev_.wp : nullptr);
            }
        }
    }

    // glow on car + ball: only on big words (lyricfloat_aura 1), always (2), never (0); fades in and out
    {
        bool on = aura && (auraMode > 1.5f || (ew_.key != -1 && ew_.emph && now - ew_.lastSeen < 0.15));
        auraAmt_ += ((on ? 1.f : 0.f) - auraAmt_) * (1.f - std::exp(-dt * (on ? 14.f : 5.f)));
    }
    if (!aura || auraAmt_ < 0.02f) return;
    Col ac = ew_.key != -1 ? ew_.col : editColor(L);
    // ball: soft ring hugging the ball
    if (ballVis && ring_) {
        float sz = bR * 4.f;
        c.SetColor((char)(unsigned char)ac.r, (char)(unsigned char)ac.g, (char)(unsigned char)ac.b,
                   (char)(unsigned char)std::clamp((0.40f + 0.60f * flash) * auraAmt_ * 255.f, 0.f, 255.f));
        Rotator r0{0, 0, 0};
        c.SetPosition(Vector2F{bp.X - sz / 2, bp.Y - sz / 2});
        c.DrawRotatedTile(ring_.get(), r0, sz, sz, 0, 0, 512, 512, 0.5f, 0.5f);
    }
    // car: glowing outline that follows the Octane's silhouette (real Octane mesh + wheels)
    if (!car.IsNull()) {
        float dCar = 0;
        if (carMask(c, car, camLoc, fwd, W, dCar)) {
            std::vector<std::vector<Vector2F>> loops;
            {
                float ox = cm_.ox, oy = cm_.oy, cs = cm_.cs; int gw = cm_.gw, gh = cm_.gh; const auto& m = cm_.m;
                auto filled = [&](int i, int j) { return i >= 0 && j >= 0 && i < gw && j < gh && m[(size_t)j * gw + i]; };
                int VW = gw + 1;
                std::vector<std::vector<int>> outE((size_t)VW * (gh + 1));
                for (int j = 0; j < gh; ++j) for (int i = 0; i < gw; ++i) if (filled(i, j)) {
                    if (!filled(i, j - 1)) outE[j * VW + i].push_back(j * VW + i + 1);
                    if (!filled(i + 1, j)) outE[j * VW + i + 1].push_back((j + 1) * VW + i + 1);
                    if (!filled(i, j + 1)) outE[(j + 1) * VW + i + 1].push_back((j + 1) * VW + i);
                    if (!filled(i - 1, j)) outE[(j + 1) * VW + i].push_back(j * VW + i);
                }
                for (size_t st = 0; st < outE.size(); ++st) while (!outE[st].empty()) {
                    std::vector<Vector2F> lp; int v = (int)st, guard = 0;
                    while (!outE[v].empty() && guard++ < 20000) {
                        int nx = outE[v].back(); outE[v].pop_back();
                        lp.push_back({(float)(v % VW), (float)(v / VW)}); v = nx;
                    }
                    if (lp.size() < 12) continue;
                    // simplify the staircase (Douglas-Peucker), then round it (Chaikin)
                    std::vector<char> keep(lp.size(), 0); keep[0] = 1; keep[lp.size() - 1] = 1;
                    std::vector<std::pair<size_t, size_t>> stack{{0, lp.size() - 1}};
                    while (!stack.empty()) {
                        auto [ia, ib] = stack.back(); stack.pop_back();
                        float dx = lp[ib].X - lp[ia].X, dy = lp[ib].Y - lp[ia].Y, L2 = std::sqrt(dx * dx + dy * dy) + 1e-6f;
                        float best = 0; size_t bi = 0;
                        for (size_t q = ia + 1; q < ib; ++q) {
                            float d = std::fabs(dy * (lp[q].X - lp[ia].X) - dx * (lp[q].Y - lp[ia].Y)) / L2;
                            if (ib == lp.size() - 1 && ia == 0) d = std::max(d, std::hypot(lp[q].X - lp[ia].X, lp[q].Y - lp[ia].Y) * 0.5f);
                            if (d > best) { best = d; bi = q; }
                        }
                        if (best > 0.9f && bi) { keep[bi] = 1; stack.push_back({ia, bi}); stack.push_back({bi, ib}); }
                    }
                    std::vector<Vector2F> sp2; for (size_t q = 0; q < lp.size(); ++q) if (keep[q]) sp2.push_back(lp[q]);
                    for (int it = 0; it < 2 && sp2.size() >= 3; ++it) {
                        std::vector<Vector2F> r2;
                        for (size_t q = 0; q < sp2.size(); ++q) {
                            Vector2F p0 = sp2[q], p1 = sp2[(q + 1) % sp2.size()];
                            r2.push_back({p0.X * 0.75f + p1.X * 0.25f, p0.Y * 0.75f + p1.Y * 0.25f});
                            r2.push_back({p0.X * 0.25f + p1.X * 0.75f, p0.Y * 0.25f + p1.Y * 0.75f});
                        }
                        sp2.swap(r2);
                    }
                    for (auto& q : sp2) q = Vector2F{ox + q.X * cs, oy + q.Y * cs};
                    loops.push_back(std::move(sp2));
                }
            }
            std::vector<std::pair<Vector2F, Vector2F>> segs;
            for (auto& lp : loops) for (size_t q = 0; q < lp.size(); ++q) segs.push_back({lp[q], lp[(q + 1) % lp.size()]});
            float wpx = std::clamp(22.f * focal / dCar, 2.f, 50.f);
            float boost = 0.5f + 0.5f * flash;
            const float wid[4] = {2.2f, 1.2f, 0.45f, 0.14f}, al[4] = {0.07f, 0.14f, 0.38f, 0.9f};
            for (int pI = 0; pI < 4; ++pI) {
                c.SetColor((char)(unsigned char)ac.r, (char)(unsigned char)ac.g, (char)(unsigned char)ac.b,
                           (char)(unsigned char)std::clamp(al[pI] * boost * auraAmt_ * 255.f, 0.f, 255.f));
                for (auto& sgm : segs) c.DrawLine(sgm.first, sgm.second, std::max(1.f, wid[pI] * wpx));
            }
        }
    }
}

void LyricFloat::doSnap(CanvasWrapper& c) {
    hideUntil_ = nowSec() + 4.0;
    CameraWrapper cam = gameWrapper->GetCamera();
    if (cam.IsNull()) { cvarManager->log("Lyric Float snap: no camera"); return; }
    ServerWrapper sv = gameWrapper->IsInReplay() ? (ServerWrapper)gameWrapper->GetGameEventAsReplay() : gameWrapper->GetCurrentGameState();
    if (sv.IsNull()) { cvarManager->log("Lyric Float snap: no game"); return; }
    auto dir = gameWrapper->GetDataFolder() / "lyricfloat";
    std::ofstream o(dir / "snaps.txt", std::ios::app);
    ++snapN_;
    Vector2 scr = c.GetSize();
    Vector cl = cam.GetLocation(); Rotator cr = cam.GetRotation();
    char buf[512];
    snprintf(buf, sizeof buf, "snap %d %lld\ncam %.3f %.3f %.3f %d %d %d fov %.4f scr %d %d\n", snapN_, (long long)std::time(nullptr),
             cl.X, cl.Y, cl.Z, cr.Pitch, cr.Yaw, cr.Roll, cam.GetFOV(), scr.X, scr.Y);
    o << buf;
    ArrayWrapper<CarWrapper> cars = sv.GetCars();
    for (int i = 0; i < cars.Count(); ++i) {
        CarWrapper car = cars.Get(i);
        if (car.IsNull()) continue;
        Vector l = car.GetLocation(); Rotator r = car.GetRotation();
        Vector e = car.GetLocalCollisionExtent(), of = car.GetLocalCollisionOffset();
        Vector2F p0 = c.ProjectF(l), px = c.ProjectF(add(l, V(100, 0, 0))), py = c.ProjectF(add(l, V(0, 100, 0))), pz = c.ProjectF(add(l, V(0, 0, 100)));
        snprintf(buf, sizeof buf, "car %d body %d loc %.3f %.3f %.3f rot %d %d %d ext %.3f %.3f %.3f off %.3f %.3f %.3f proj %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f\n",
                 i, car.GetLoadoutBody(), l.X, l.Y, l.Z, r.Pitch, r.Yaw, r.Roll, e.X, e.Y, e.Z, of.X, of.Y, of.Z,
                 p0.X, p0.Y, px.X, px.Y, py.X, py.Y, pz.X, pz.Y);
        o << buf;
    }
    cvarManager->log("Lyric Float snap " + std::to_string(snapN_) + " saved. Take the screenshot NOW (F12), plugin hidden for 4 s.");
}
