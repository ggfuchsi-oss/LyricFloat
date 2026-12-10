# Lyric Float

A BakkesMod plugin for Rocket League: the lyrics of the song you play on Spotify float around the pitch, word by word, in time with the music.

![Lyric Float in action: words in the arena, then a trip into space](media/lyricfloat-demo.gif)

| | |
|---|---|
| ![Space world](media/space.jpg) | ![Edit style in the arena](media/arena.jpg) |
| ![Reality crack](media/cracks.jpg) | ![Wormhole](media/wormhole.jpg) |

Full-quality clip: [media/lyricfloat-demo.mp4](media/lyricfloat-demo.mp4)

**Download:** two ways, both on the [Releases](../../releases) page:
- with [bakkesplugins.com](https://bakkesplugins.com): click **Install** on the Lyric Float page there, then get the small `LyricFloat-setup-1.1.1.zip` (lyrics server + Spotify bridge). On its first start the server downloads the fonts and space pictures (about 26 MB) from the 1.1 release here and checks their SHA-256.
- by hand: `LyricFloat-1.1.1.zip` has everything; the steps are below.

> Not yet tested on Windows itself (built and tested on Linux with Proton). Reports welcome in Issues.

```
LYRIC FLOAT - Spotify lyrics flying around the Rocket League pitch
====================================================================

The lyrics of the song you play on Spotify float in the arena, word by word, in time with the music.
Two styles: Classic (whole line) and Edit style (one huge word at a time, like a montage edit).
On the chorus you travel into space (black void, white stars, Milky Ways, Saturn, Jupiter, Earth and more)
and back out when the chorus ends. Four ways in and out, picked at random or locked in the menu:
black hole, reality crack, wormhole and supernova.
Works with any language (Russian, Arabic, Hindi, Korean, ...) when your PC has a font for it.

You need: BakkesMod, Spotify desktop with Spicetify, and Python 3.


INSTALL (Windows)
-----------------
1. BakkesMod: open the folder %APPDATA%\bakkesmod\bakkesmod
   (paste that into the Explorer address bar) and copy the "plugins" and "data" folders
   from this zip's "bakkesmod" folder into it. Say yes if it asks to merge folders.

2. Python: install Python 3 from python.org (tick "Add python.exe to PATH").

3. Spotify bridge (tells the plugin what is playing and where in the song you are):
   - Install Spicetify (spicetify.app) if you do not have it.
   - Copy spicetify\lyric-float-bridge.js into %APPDATA%\spicetify\Extensions
   - In a terminal:  spicetify config extensions lyric-float-bridge.js
                     spicetify apply
   - Optional: the "Spicy Lyrics" extension from the Spicetify Marketplace gives word-by-word timing.

4. Every time you play: double-click server\start-server.bat and leave that window open.
   The first start needs internet once: it installs Pillow and fontTools for Python and, if the plugin's
   fonts and space pictures are missing, downloads them (about 26 MB) from the Lyric Float release on
   GitHub. Wait for "Fonts and space pictures ready".

5. Start Rocket League, play a song on Spotify. Settings: F2 > Plugins > Lyric Float.


INSTALL (Linux, Steam/Proton)
-----------------------------
Same as Windows, but the BakkesMod folder is
  ~/.local/share/Steam/steamapps/compatdata/252950/pfx/drive_c/users/steamuser/AppData/Roaming/bakkesmod/bakkesmod
the Spicetify folder is ~/.config/spicetify/Extensions, and you run server/start-server.sh
(needs: pip install pillow fonttools). Without Spicetify it falls back to playerctl.


CONSOLE (F6)
------------
  lyricfloat_portal          open the way into space now (type it again to jump in / leave)
  lyricfloat_dim_trans crack the way in: random / blackhole / crack / wormhole / supernova
  lyricfloat_style edit      Edit style      (classic = whole lines)
  lyricfloat_dimension off   no space trips  (auto = on every chorus)
  lyricfloat_offset 0.3      lyrics later by 0.3 s (use minus for earlier)


PRIVACY
-------
The server only listens on your own PC (127.0.0.1). It sends the artist, title, album and length of the
song to lrclib.net to find synced lyrics when Spotify has none. Lyrics are kept in memory. The only file it
writes is a picture of the current song's non-English words in the BakkesMod data folder, replaced on the
next song.


TROUBLESHOOTING
---------------
No lyrics: is the server window open? Open http://127.0.0.1:8765/rl in a browser: the first line
should show "Playing" and the song. If it says "Stopped", Spicetify is not running the bridge
(run "spicetify apply" again).
Korean/Chinese/Japanese words missing on Linux: install a CJK font (e.g. noto-fonts-cjk).


Fonts: Anton, Abril Fatface, Pirata One (SIL OFL 1.1), Permanent Marker (Apache 2.0). See licenses/.
```

## Building from source

The plugin is cross-built on Linux with clang-cl + lld-link, the MSVC CRT/SDK from [xwin](https://github.com/Jake-Shadle/xwin) and the [BakkesMod SDK](https://github.com/bakkesmodorg/BakkesModSDK); see `build.sh` (it expects them in `xwin/` and `sdk/` next to it; the settings window also needs the ImGui sources from the BakkesMod plugin template in `sdk/imgui/`).

`plugin/octane_mesh.h` is **not included**: it holds the Octane car shape, taken from Rocket League's own game files, which belong to Psyonix/Epic and are not mine to share. The released DLL already contains it, so the zip works as is; to build yourself you need to generate that header from your own copy of the game.

`atlas/` holds the scripts that bake the font and space images in the zip's `data/lyricfloat` folder; `server/` is the small local Python server; `spicetify/` the Spotify bridge.
