#!/usr/bin/env python3
"""The Paradox mark: two interlocked diamonds.

Writes the SVG (tools/brand/logo.svg bare, site/favicon.svg on a tile), puts the bare mark into
the website's pages, and builds the app icon (app/res/paradox.ico) by rendering the tile version
with headless Microsoft Edge at each size.

    python tools/brand/logo.py

The app draws the same mark itself (BrandMarkAt in app/src/kit/widgets.cpp); keep the numbers
there in step with the ones here.
"""
import math
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
WORK = ROOT / ".work" / "brand"

# In a 32 x 32 box, centred on 16,16. R: half a diamond's diagonal, D: half the distance between
# the two centres, SW: line thickness, GAP: the clearance either side where one passes over.
R, D, SW, GAP = 9.0, 5.2, 2.6, 1.0
LIGHT, DEEP = "#4DB0FF", "#1A8BDD"       # the left and the right diamond
TILE, TILE_EDGE = "#0F151C", "#2A3440"   # the icon's tile (the app and the site show the mark bare)


def _strands():
    """The two open lines: each diamond starts and ends either side of the gap where the other
    one passes over it (left over right at the top crossing, right over left at the bottom)."""
    k = (SW / 2 + GAP) / math.sqrt(2)
    lx, rx, cy = 16 - D, 16 + D, 16.0
    x1 = (16.0, cy - (R - D))
    x2 = (16.0, cy + (R - D))
    right = [(x1[0] + k, x1[1] - k), (rx, cy - R), (rx + R, cy), (rx, cy + R), (rx - R, cy), (x1[0] - k, x1[1] + k)]
    left = [(x2[0] - k, x2[1] + k), (lx, cy + R), (lx - R, cy), (lx, cy - R), (lx + R, cy), (x2[0] + k, x2[1] - k)]
    return left, right


def _path(points):
    return "M" + "L".join("%.2f %.2f" % p for p in points)


def svg(tile=False, with_xmlns=True, cls=None):
    """tile=False: the bare mark, for dark backgrounds (the app, the website). tile=True: on a
    dark tile, for the icon and the favicon."""
    left, right = _strands()
    lines = ('<g fill="none" stroke-width="%s" stroke-linecap="round" stroke-linejoin="round">'
             '<path d="%s" stroke="%s"/><path d="%s" stroke="%s"/></g>' % (SW, _path(right), DEEP, _path(left), LIGHT))
    head = "<svg"
    if with_xmlns:
        head += ' xmlns="http://www.w3.org/2000/svg"'
    if cls:
        head += ' class="%s"' % cls
    if tile:
        head += ' viewBox="0 0 32 32"'
        body = ('<rect width="32" height="32" rx="8" fill="%s"/>'
                '<rect x=".5" y=".5" width="31" height="31" rx="7.5" fill="none" stroke="%s"/>'
                '<g transform="translate(16 16) scale(.78) translate(-16 -16)">%s</g>' % (TILE, TILE_EDGE, lines))
    else:
        head += ' viewBox="0 5 32 22"'
        body = lines
    if cls:
        head += ' aria-hidden="true" focusable="false"'
    return head + ">" + body + "</svg>"


def find_edge():
    for base in (os.environ.get("ProgramFiles(x86)"), os.environ.get("ProgramFiles")):
        if base:
            p = pathlib.Path(base) / "Microsoft" / "Edge" / "Application" / "msedge.exe"
            if p.exists():
                return str(p)
    return shutil.which("msedge")


def read_png_rgba(path):
    """Decode an 8-bit RGBA or RGB, non-interlaced PNG (what Edge writes) into rows of RGBA bytes."""
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    pos, idat, w, h, ctype = 8, b"", 0, 0, 6
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, lace = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and ctype in (2, 6) and lace == 0, (depth, ctype, lace)
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    bpp = 4 if ctype == 6 else 3
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + ((a + b) >> 1)) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        prev = line
        if bpp == 3:
            out = bytearray()
            for x in range(w):
                out += line[x * 3:x * 3 + 3] + b"\xff"
            rows.append(out)
        else:
            rows.append(line)
    return w, h, rows


def ico_entry_bmp(w, h, rows):
    """A 32-bit DIB for an .ico: BGRA rows bottom-up, then an (empty) 1-bit mask."""
    xor = bytearray()
    for row in reversed(rows):
        for x in range(w):
            r, g, b, a = row[x * 4:x * 4 + 4]
            xor += bytes((b, g, r, a))
    mask_stride = ((w + 31) // 32) * 4
    head = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, len(xor) + mask_stride * h, 0, 0, 0, 0)
    return head + bytes(xor) + bytes(mask_stride * h)


def build_ico(edge, out):
    WORK.mkdir(parents=True, exist_ok=True)
    (WORK / "logo.svg").write_text(svg(tile=True), encoding="ascii")
    entries = []
    for size in (16, 20, 24, 32, 40, 48, 64, 256):
        page = WORK / ("icon-%d.html" % size)
        page.write_text('<!doctype html><html><body style="margin:0;background:transparent;overflow:hidden">'
                        '<img src="logo.svg" width="%d" height="%d" style="display:block"></body></html>' % (size, size), encoding="ascii")
        png = WORK / ("icon-%d.png" % size)
        # Edge will not make a window narrower than a few hundred pixels: shoot a larger one and cut.
        win = max(size, 500)
        subprocess.run([edge, "--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
                        "--default-background-color=00000000", "--window-size=%d,%d" % (win, win), "--screenshot=%s" % png, page.as_uri()],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
        w, h, rows = read_png_rgba(png)
        rows = [bytes(r[:size * 4]) for r in rows[:size]]
        if size == 256:
            raw = b"".join(b"\x00" + r for r in rows)
            def chunk(kind, body):
                return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)
            blob = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
                    chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
        else:
            blob = ico_entry_bmp(size, size, rows)
        entries.append((size, blob))
    head = struct.pack("<HHH", 0, 1, len(entries))
    offset = 6 + 16 * len(entries)
    table, body = b"", b""
    for size, blob in entries:
        table += struct.pack("<BBBBHHII", size & 255, size & 255, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
        body += blob
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(head + table + body)
    print("wrote", out.relative_to(ROOT), "(%d bytes)" % out.stat().st_size)


def inline_marks():
    """Replace the brand mark drawn inline in the website's pages (class brand-mark or mark)."""
    import re
    pat = re.compile(r'<svg class="(brand-mark|mark)"[^>]*>.*?</svg>', re.S)
    for page in sorted((ROOT / "site").glob("*.html")):
        raw = page.read_bytes().decode("utf-8")
        out, n = pat.subn(lambda m: svg(with_xmlns=False, cls=m.group(1)), raw)
        if n:
            page.write_bytes(out.encode("utf-8"))
            print("  %s: %d mark(s)" % (page.name, n))


def main():
    (ROOT / "tools" / "brand" / "logo.svg").write_text(svg() + "\n", encoding="ascii", newline="\n")
    (ROOT / "site" / "favicon.svg").write_text(svg(tile=True) + "\n", encoding="ascii", newline="\n")
    print("wrote tools/brand/logo.svg and site/favicon.svg")
    if "--site" in sys.argv:
        inline_marks()
    edge = find_edge()
    if not edge:
        raise SystemExit("Microsoft Edge was not found (needed for the .ico)")
    build_ico(edge, ROOT / "app" / "res" / "paradox.ico")
    return 0


if __name__ == "__main__":
    sys.exit(main())
