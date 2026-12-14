#!/usr/bin/env python3
"""Build the website's posters and share image (site/assets/img/poster-*.png, og.png) from real app screenshots.

Each poster is a small HTML page (headline, one cropped app screen) rendered to a 1080x1350 PNG
with headless Microsoft Edge. The screens come from app/tools/screenshots.ps1, which writes
double-size shots named poster-*-2x.png into .work/screenshots.

    powershell -ExecutionPolicy Bypass -File app\\tools\\screenshots.ps1
    python tools/site/posters.py

Nothing here is drawn by hand: a poster shows only what the app rendered.
"""
import argparse
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SHOTS = ROOT / ".work" / "screenshots"
WORK = ROOT / ".work" / "posters"
OUT = ROOT / "site" / "assets" / "img"

W, H = 1080, 1350

# shot: file in .work/screenshots (the 800x560 layout rendered at 2x). zoom: poster px per app px.
# x, y: the app-layout point shown at the top left of the frame. The frame is 960 px wide and runs
# off the bottom edge of the poster.
POSTERS = [
    {
        "name": "poster-hotkeys",
        "offset": "+0x00",
        "title": "Hotkeys on every cheat",
        "text": "Press a key in the game, or use the switch on its row. Keys are yours to change.",
        "shot": "poster-trainer-2x.png",
        "zoom": 1.2, "x": 0, "y": 196,
    },
    {
        "name": "poster-presets",
        "offset": "+0x08",
        "title": "Presets you save and apply",
        "text": "Name a set of switches once. One click turns it on and everything else off.",
        "shot": "poster-presets-2x.png",
        "zoom": 1.8, "x": 128, "y": 290,
    },
    {
        "name": "poster-checks",
        "offset": "+0x10",
        "title": "Checked before it writes",
        "text": "Paradox matches the trainer to your exact game version and finds every address first.",
        "shot": "poster-checks-2x.png",
        "zoom": 1.45, "x": 70, "y": 100,
    },
    {
        "name": "poster-library",
        "offset": "+0x18",
        "title": "Only the games you own",
        "text": "The library lists the games installed on your PC that have a trainer. Nothing else.",
        "shot": "poster-library-2x.png",
        "zoom": 1.3, "x": 60, "y": 60,
    },
]

CSS = """
html,body{margin:0;width:%(W)dpx;height:%(H)dpx;overflow:hidden;background:#363944;
  font-family:"Segoe UI",system-ui,sans-serif;color:#F8F8FB}
.bg{position:absolute;inset:0;background:
  radial-gradient(760px 620px at 100%% 0%%,rgba(61,123,255,.16),transparent 70%%),
  radial-gradient(620px 520px at 0%% 100%%,rgba(127,182,255,.08),transparent 70%%),
  linear-gradient(180deg,#3A3D49,#31343E)}
.grid{position:absolute;inset:0;background-image:
  linear-gradient(rgba(230,238,255,.03) 1px,transparent 1px),
  linear-gradient(90deg,rgba(230,238,255,.03) 1px,transparent 1px);
  background-size:36px 36px;-webkit-mask-image:radial-gradient(900px 700px at 100%% 0%%,#000,transparent 75%%)}
.brand{position:absolute;left:60px;top:60px;display:flex;align-items:center;gap:16px;font-size:28px;font-weight:600}
.mark{width:48px;height:48px;display:block;filter:drop-shadow(0 3px 8px rgba(18,19,25,.35))}
.off{position:absolute;left:60px;top:176px;font:22px/28px "Cascadia Mono",Consolas,monospace;color:#9AC2FF}
h1{position:absolute;left:60px;top:216px;width:960px;margin:0;font-size:72px;line-height:80px;font-weight:600}
p{position:absolute;left:60px;top:%(ptop)dpx;width:820px;margin:0;font-size:30px;line-height:42px;color:#CDCFDA}
.frame{position:absolute;left:60px;top:%(ft)dpx;width:958px;height:%(fh)dpx;border-radius:24px 24px 0 0;
  border:1px solid rgba(255,255,255,.12);border-bottom:0;overflow:hidden;background:#444755;
  box-shadow:0 2px 4px rgba(18,19,25,.25),0 28px 64px rgba(18,19,25,.38)}
.frame img{position:absolute;left:%(il)dpx;top:%(it)dpx;width:%(iw)dpx;height:auto}
.fade{position:absolute;left:0;right:0;bottom:0;height:140px;background:linear-gradient(180deg,rgba(49,52,62,0),rgba(49,52,62,.9))}
"""

HTML = """<!doctype html><html><head><meta charset="utf-8"><style>%(css)s</style></head><body>
<div class="bg"></div><div class="grid"></div>
<div class="brand"><img class="mark" src="logo.svg" alt="">Paradox</div>
<div class="off">%(offset)s</div>
<h1>%(title)s</h1>
<p>%(text)s</p>
<div class="frame"><img src="%(src)s" alt=""></div>
<div class="fade"></div>
</body></html>
"""


OG_CSS = """
html,body{margin:0;width:1200px;height:630px;overflow:hidden;background:#363944;
  font-family:"Segoe UI",system-ui,sans-serif;color:#F8F8FB}
.bg{position:absolute;inset:0;background:
  radial-gradient(700px 520px at 92% 0%,rgba(61,123,255,.16),transparent 70%),
  radial-gradient(600px 460px at 0% 100%,rgba(127,182,255,.08),transparent 70%),
  linear-gradient(180deg,#3A3D49,#31343E)}
.l{position:absolute;left:72px;top:150px;width:470px}
.brand{display:flex;align-items:center;gap:20px;font-size:44px;font-weight:600}
.mark{width:64px;height:64px;display:block;filter:drop-shadow(0 4px 10px rgba(18,19,25,.35))}
.by{margin:8px 0 0 84px;font-size:20px;color:#A6A9B9}
h1{margin:44px 0 0;font-size:44px;line-height:54px;font-weight:600}
h1 span{color:#9AC2FF}
p{margin:24px 0 0;font-size:23px;line-height:34px;color:#CDCFDA}
.shot{position:absolute;left:600px;top:96px;width:760px;border-radius:16px;border:1px solid rgba(255,255,255,.12);
  overflow:hidden;background:#444755;box-shadow:0 2px 4px rgba(18,19,25,.25),0 24px 56px rgba(18,19,25,.38)}
.shot img{display:block;width:100%}
"""

OG_HTML = """<!doctype html><html><head><meta charset="utf-8"><style>%(css)s</style></head><body><div class="bg"></div>
<div class="l"><div class="brand"><img class="mark" src="logo.svg" alt="">Paradox</div><div class="by">by thefarawaydev</div>
<h1>Free trainers for your <span>PC games</span></h1><p>No account, no ads. Synced multiplayer in supported games. Windows 10 and 11.</p></div>
<div class="shot"><img src="%(src)s" alt=""></div></body></html>
"""


def find_edge():
    for base in (os.environ.get("ProgramFiles(x86)"), os.environ.get("ProgramFiles")):
        if base:
            p = pathlib.Path(base) / "Microsoft" / "Edge" / "Application" / "msedge.exe"
            if p.exists():
                return str(p)
    return shutil.which("msedge")


def shot_width(path):
    with open(path, "rb") as f:
        head = f.read(24)
    if head[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit("not a PNG: %s" % path)
    return int.from_bytes(head[16:20], "big")


def build(p, edge):
    src = SHOTS / p["shot"]
    if not src.exists():
        raise SystemExit("missing %s: run app\\tools\\screenshots.ps1 first" % src)
    shutil.copyfile(src, WORK / p["shot"])
    shutil.copyfile(ROOT / "tools" / "brand" / "logo.svg", WORK / "logo.svg")
    lines = 1 if len(p["title"]) <= 26 else 2
    ptop = 216 + 80 * lines + 24
    ft = ptop + 2 * 42 + 56
    # The shot is 2 px per app px; the poster shows zoom px per app px.
    iw = round(shot_width(src) / 2 * p["zoom"])
    css = CSS % {
        "W": W, "H": H, "ptop": ptop, "ft": ft, "fh": H - ft + 2,
        "il": -round(p["x"] * p["zoom"]), "it": -round(p["y"] * p["zoom"]), "iw": iw,
    }
    html = HTML % {"css": css, "offset": p["offset"], "title": p["title"], "text": p["text"], "src": p["shot"]}
    page = WORK / (p["name"] + ".html")
    page.write_text(html, encoding="utf-8")
    render(edge, page, OUT / (p["name"] + ".png"), W, H)


def render(edge, page, out, w, h):
    subprocess.run(
        [edge, "--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
         "--window-size=%d,%d" % (w, h), "--screenshot=%s" % out, page.as_uri()],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
    print("wrote", out.relative_to(ROOT))


def build_og(edge):
    shot = "attached-1280x800.png"
    src = SHOTS / shot
    if not src.exists():
        raise SystemExit("missing %s: run app\\tools\\screenshots.ps1 first" % src)
    shutil.copyfile(src, WORK / shot)
    shutil.copyfile(ROOT / "tools" / "brand" / "logo.svg", WORK / "logo.svg")
    page = WORK / "og.html"
    page.write_text(OG_HTML % {"css": OG_CSS, "src": shot}, encoding="utf-8")
    render(edge, page, OUT / "og.png", 1200, 630)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("names", nargs="*", help="what to build: poster names, og (default: everything)")
    args = ap.parse_args()
    edge = find_edge()
    if not edge:
        raise SystemExit("Microsoft Edge was not found")
    WORK.mkdir(parents=True, exist_ok=True)
    for p in POSTERS:
        if not args.names or p["name"] in args.names:
            build(p, edge)
    if not args.names or "og" in args.names:
        build_og(edge)
    return 0


if __name__ == "__main__":
    sys.exit(main())
