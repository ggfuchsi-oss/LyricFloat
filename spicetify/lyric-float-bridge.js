// Lyric Float bridge (Spicetify extension).
// Sends what Spotify plays to the local Lyric Float server (127.0.0.1 only):
//   - exact play position from the Spotify client
//   - the same lyrics Spicy Lyrics shows (read from its cache "SpicyLyrics_LyricsStore_g1"),
//     with word/syllable timing when Spicy has it; fallback: Spotify's own synced lyrics.
// Nothing leaves this computer.
(async function LyricFloatBridge() {
  const S = window.Spicetify;
  if (!S?.Player?.data || !S?.CosmosAsync) { setTimeout(LyricFloatBridge, 300); return; }
  const SERVER = "http://127.0.0.1:8765/bridge";
  let sentUri = "", lyricsUri = "", lines = null, source = "", tries = 0, busy = false;

  const fmt = (t) => {
    t = Math.max(0, t);
    const m = Math.floor(t / 60), s = t - m * 60;
    return String(m).padStart(2, "0") + ":" + s.toFixed(2).padStart(5, "0");
  };

  // Spicy Lyrics object -> [{t, end, words:[{t, text}]}]  (seconds)
  function fromSpicy(c) {
    if (!c || typeof c !== "object") return null;
    const out = [];
    if (c.Type === "Syllable" && Array.isArray(c.Content)) {
      for (const v of c.Content) {
        const lead = v.Lead || v;
        const syl = lead.Syllables || [];
        if (!syl.length) continue;
        // IsPartOfWord = this syllable continues into the next one (no space between them)
        const words = [];
        let open = false;
        for (const s of syl) {
          const text = String(s.Text ?? "");
          if (open && words.length) words[words.length - 1].text += text;
          else words.push({ t: +s.StartTime, text });
          open = s.IsPartOfWord === true;
        }
        out.push({ t: +lead.StartTime || +syl[0].StartTime, end: +lead.EndTime || 0, words });
      }
    } else if (c.Type === "Line" && Array.isArray(c.Content)) {
      for (const v of c.Content) {
        const text = String(v.Text ?? v.Lead?.Text ?? "");
        if (text.trim()) out.push({ t: +v.StartTime, end: +v.EndTime || 0, text });
      }
    } else return null;
    return out.length ? out : null;
  }

  async function spicyCached(id) {
    try {
      const r = await (await caches.open("SpicyLyrics_LyricsStore_g1")).match("/" + id);
      if (!r) return null;
      const d = await r.json();
      return fromSpicy(d?.Content);
    } catch (e) { return null; }
  }

  async function spotifyLyrics(id) {
    try {
      const d = await S.CosmosAsync.get(`https://spclient.wg.spotify.com/color-lyrics/v2/track/${id}?format=json&vocalRemoval=false&market=from_token`);
      const L = d?.lyrics;
      if (!L || L.syncType !== "LINE_SYNCED" || !Array.isArray(L.lines)) return null;
      const out = L.lines.filter(l => l.words && l.words.trim() && l.words !== "♪")
        .map(l => ({ t: +l.startTimeMs / 1000, end: +l.endTimeMs / 1000 || 0, text: l.words }));
      return out.length ? out : null;
    } catch (e) { return null; }
  }

  // [{...}] -> enhanced LRC: "[mm:ss.xx]<mm:ss.xx>word <mm:ss.xx>word"
  function toLRC(ls) {
    return ls.map(l => {
      if (l.words) return `[${fmt(l.t)}]` + l.words.map(w => `<${fmt(w.t)}>${w.text.trim()}`).filter(x => !x.endsWith(">")).join(" ");
      return `[${fmt(l.t)}]${l.text}`;
    }).join("\n");
  }

  async function tick() {
    if (busy) return; busy = true;
    try {
      const d = S.Player.data, item = d?.item;
      const uri = item?.uri || "";
      const id = uri.startsWith("spotify:track:") ? uri.split(":")[2] : "";
      if (uri !== lyricsUri) { lyricsUri = uri; lines = null; source = ""; tries = 0; }
      // Spicy writes its cache a moment after the song starts: keep looking for ~20 s, then fall back.
      if (id && (!lines || source === "spotify") && tries < 40) {
        tries++;
        const sp = await spicyCached(id);
        if (sp) { lines = sp; source = "spicy"; }
        else if (!lines && tries >= 6) { const so = await spotifyLyrics(id); if (so) { lines = so; source = "spotify"; } }
      }
      const md = item?.metadata || {};
      const body = {
        uri,
        artist: md.artist_name || "",
        title: md.title || item?.name || "",
        playing: !S.Player.data.isPaused,
        position: S.Player.getProgress() / 1000,
        sent_ms: Date.now(),
        source,
      };
      if (lines && sentUri !== uri + source) { body.lrc = toLRC(lines); }
      const r = await fetch(SERVER, { method: "POST", headers: { "Content-Type": "text/plain" }, body: JSON.stringify(body) });
      if (r.ok && body.lrc) sentUri = uri + source;
      if (!r.ok) sentUri = "";
    } catch (e) {
      sentUri = ""; // server not running: resend lyrics when it is back
    } finally { busy = false; }
  }

  setInterval(tick, 500);
  S.Player.addEventListener?.("songchange", () => setTimeout(tick, 50));
  S.Player.addEventListener?.("onplaypause", () => setTimeout(tick, 20));
  console.info("[lyric-float-bridge] running");
})();
