#!/usr/bin/env python3
"""The Paradox mark: two linked rings on a blue tile.

Writes the SVG (tools/brand/logo.svg, site/favicon.svg), prints the inline markup the website
uses, and builds the app icon (app/res/paradox.ico) by rendering the SVG with headless Microsoft
Edge at each size.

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

# In a 32 x 32 box. r: ring radius, d: half the distance between the ring centres, sw: ring
# thickness, gap: the cut on each side where one ring passes over the other.
R, D, SW, GAP = 6.3, 3.55, 2.5, 1.0
TOP, BOTTOM = "#3F7FF5", "#2A62DB"   # the tile, top to bottom (one hue)


def _arc(cx, ang, half):
    a0, a1 = math.radians(ang - half), math.radians(ang + half)
    return "M%.2f %.2fA%s %s 0 0 1 %.2f %.2f" % (cx + R * math.cos(a0), 16 + R * math.sin(a0), R, R, cx + R * math.cos(a1), 16 + R * math.sin(a1))


def svg(with_xmlns=True, cls=None):
    lx, rx = 16 - D, 16 + D
    h = math.sqrt(R * R - D * D)
    up = math.degrees(math.atan2(-h, D))     # the top crossing, seen from the left ring's centre
    low = math.degrees(math.atan2(h, -D))    # the bottom crossing, seen from the right ring's centre
    # The left ring passes over at the top, the right ring at the bottom: a cut in the tile's own
    # colour, then the ring again on top (a longer piece, so the cut's ends are covered).
    over = ""
    for cx, ang in ((lx, up), (rx, low)):
        over += '<path d="%s" stroke="url(#pt)" stroke-width="%s"/><path d="%s"/>' % (_arc(cx, ang, 28), SW + 2 * GAP, _arc(cx, ang, 44))
    head = "<svg"
    if with_xmlns:
        head += ' xmlns="http://www.w3.org/2000/svg"'
    if cls:
        head += ' class="%s"' % cls
    head += ' viewBox="0 0 32 32"'
    if cls:
        head += ' aria-hidden="true" focusable="false"'
    return (head + ">"
            '<defs><linearGradient id="pt" x1="0" y1="0" x2="0" y2="32" gradientUnits="userSpaceOnUse">'
            '<stop offset="0" stop-color="%s"/><stop offset="1" stop-color="%s"/></linearGradient></defs>'
            '<rect width="32" height="32" rx="9" fill="url(#pt)"/>'
            '<g fill="none" stroke="#FFFFFF" stroke-width="%s">'
            '<circle cx="%.2f" cy="16" r="%s"/><circle cx="%.2f" cy="16" r="%s"/>%s</g></svg>'
            % (TOP, BOTTOM, SW, lx, R, rx, R, over))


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
    (WORK / "logo.svg").write_text(svg(), encoding="ascii")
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


def main():
    (ROOT / "tools" / "brand" / "logo.svg").write_text(svg() + "\n", encoding="ascii", newline="\n")
    (ROOT / "site" / "favicon.svg").write_text(svg() + "\n", encoding="ascii", newline="\n")
    print("wrote tools/brand/logo.svg and site/favicon.svg")
    edge = find_edge()
    if not edge:
        raise SystemExit("Microsoft Edge was not found (needed for the .ico)")
    build_ico(edge, ROOT / "app" / "res" / "paradox.ico")
    print("inline markup for the website:")
    print(svg(with_xmlns=False, cls="brand-mark"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
