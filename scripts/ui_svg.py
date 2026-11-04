#!/usr/bin/env python3
"""Redraw an MD-7 page as SVG from the live LVGL object tree.

The firmware's "tre" console command walks the active screen and prints one
record per object (type, absolute geometry, colours, radius, text, fonts).
This script turns those records into an SVG with real <text> elements and
real vector shapes, so the page stays sharp at any zoom instead of being a
traced bitmap.

Usage:
    python3 scripts/ui_svg.py --port /dev/cu.usbmodem2101 -o page.svg
    python3 scripts/ui_svg.py --dump tree.txt -o page.svg
    python3 scripts/ui_svg.py --port ... -o page.svg --png page.png --compare

--png captures a PNG (via capture_now.py) *before* dumping the tree, so the
SVG and the PNG describe the same UI state; --compare then renders the SVG
with headless Chrome and prints a pixel diff against that PNG.
"""

import argparse
import base64
import os
import re
import shutil
import subprocess
import sys
import tempfile

W, H = 428, 142                      # NV3007 panel

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FONT_TTF = os.path.join(
    ROOT, "managed_components/lvgl__lvgl/scripts/built_in_font/Montserrat-Medium.ttf")

# LVGL draws a label's baseline (line_height - base_line) below the box top.
# Values read from lv_font_montserrat_N.c (line_height, base_line).
FONT_METRICS = {
    "m10": (10, 11, 2), "m12": (12, 15, 3), "m14": (14, 16, 3),
    "m16": (16, 18, 3), "m18": (18, 21, 4), "m20": (20, 22, 4),
    "m22": (22, 24, 4), "m24": (24, 27, 5), "m28": (28, 30, 5),
}
CHROME = "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"


# ── firmware records ────────────────────────────────────────────────
class Obj:
    __slots__ = ("idx", "parent", "cls", "x1", "y1", "x2", "y2", "rad", "bw",
                 "bc", "bopa", "bg", "bgopa", "opa", "font", "tcol", "talign",
                 "clip_corner", "extras", "text", "pts")

    def __init__(self, f):
        (self.idx, self.parent, self.cls) = (int(f[1]), int(f[2]), f[3])
        self.x1, self.y1, self.x2, self.y2 = (int(f[i]) for i in range(4, 8))
        self.rad, self.bw = int(f[8]), int(f[9])
        self.bc, self.bopa = f[10], int(f[11])
        self.bg, self.bgopa = f[12], int(f[13])
        self.opa = int(f[14])
        self.font, self.tcol, self.talign = f[15], f[16], int(f[17])
        self.clip_corner = int(f[18]) if len(f) > 18 else 0
        self.extras = f[19].split(",") if len(f) > 19 and f[19] else []
        self.text = f[20] if len(f) > 20 else ""
        self.pts = []

    @property
    def w(self):
        return self.x2 - self.x1 + 1

    @property
    def h(self):
        return self.y2 - self.y1 + 1


def parse_dump(text):
    objs, by_idx = [], {}
    for line in text.splitlines():
        if line.startswith("#O|"):
            parts = line.rstrip("\n").split("|")
            if len(parts) < 19:
                continue
            o = Obj(parts)
            objs.append(o)
            by_idx[o.idx] = o
        elif line.startswith("#P|"):
            nums = [int(v) for v in line[3:].replace("\n", "").split(",") if v.strip()]
            idx = nums[0]
            if idx in by_idx:
                by_idx[idx].pts.extend(zip(nums[1::2], nums[2::2]))
    return objs


def read_dump(port, budget_s=20.0):
    import serial
    ser = serial.Serial(port, 115200, timeout=0.2)
    ser.write(b"\r\n")
    import time
    time.sleep(0.4)
    while ser.in_waiting:
        ser.readline()
    ser.write(b"tre\r\n")
    buf, t0 = "", time.time()
    while time.time() - t0 < budget_s:
        chunk = ser.read(65536)
        if chunk:
            buf += chunk.decode("utf-8", "replace")
            if "#ENDTREE" in buf:
                break
    ser.close()
    if "#ENDTREE" not in buf:
        raise RuntimeError("no #ENDTREE marker — is Board A running 'tre'?")
    return buf


# ── svg helpers ─────────────────────────────────────────────────────
def esc(s):
    return (s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;"))


def opa(v):
    return v / 255.0


def lvgl_rx(o):
    """LVGL radius -> SVG rx (LV_RADIUS_CIRCLE means fully rounded)."""
    if o.rad >= 0x4000:
        return min(o.w, o.h) / 2.0
    return min(o.rad, min(o.w, o.h) / 2.0)


def rect(o, indent="  "):
    """Background + border of a plain object."""
    out = []
    fill = "none" if o.bgopa == 0 else "#" + o.bg
    attrs = [f'x="{o.x1}"', f'y="{o.y1}"', f'width="{o.w}"',
             f'height="{o.h}"']
    rx = lvgl_rx(o)
    if rx:
        attrs.append(f'rx="{rx:.2f}"')
    attrs.append(f'fill="{fill}"')
    if o.bgopa not in (0, 255):
        attrs.append(f'fill-opacity="{opa(o.bgopa):.3f}"')
    if o.bw > 0 and o.bopa > 0:
        hb = o.bw / 2.0                     # LVGL strokes inside the box
        attrs[0] = f'x="{o.x1 + hb:.2f}"'
        attrs[1] = f'y="{o.y1 + hb:.2f}"'
        attrs[2] = f'width="{o.w - o.bw:.2f}"'
        attrs[3] = f'height="{o.h - o.bw:.2f}"'
        attrs.append(f'stroke="#{o.bc}"')
        attrs.append(f'stroke-width="{o.bw}"')
        if o.bopa < 255:
            attrs.append(f'stroke-opacity="{opa(o.bopa):.3f}"')
    out.append(indent + "<rect " + " ".join(attrs) + "/>")
    return out


def arc_path(cx, cy, r, a0, a1):
    import math
    if abs(a1 - a0) < 0.01:
        return None
    if a1 < a0:
        a0, a1 = a1, a0
    large = 1 if (a1 - a0) > 180 else 0
    p0 = (cx + r * math.cos(math.radians(a0)), cy + r * math.sin(math.radians(a0)))
    p1 = (cx + r * math.cos(math.radians(a1)), cy + r * math.sin(math.radians(a1)))
    return (f"M {p0[0]:.2f} {p0[1]:.2f} A {r:.2f} {r:.2f} 0 {large} 1 "
            f"{p1[0]:.2f} {p1[1]:.2f}")


def arc(o, indent="  "):
    try:
        ast, aen, bast, baen, rot, iwd, icol, iopa, mwd, mcol, mopa = o.extras
        ast, aen, bast, baen = int(ast), int(aen), int(bast), int(baen)
        rot, iwd, mwd, iopa, mopa = int(rot), int(iwd), int(mwd), int(iopa), int(mopa)
    except ValueError:
        return []
    # lv_arc_set_rotation() offsets both angle pairs
    ast, aen, bast, baen = ast + rot, aen + rot, bast + rot, baen + rot
    cx = o.x1 + o.w / 2.0
    cy = o.y1 + o.h / 2.0
    out = []
    if mwd > 0 and mopa > 0 and (baen - bast) > 0:
        r = min(o.w, o.h) / 2.0 - mwd / 2.0
        d = arc_path(cx, cy, r, bast, baen)
        if d:
            out.append(f'{indent}<path d="{d}" fill="none" stroke="#{mcol}" '
                       f'stroke-width="{mwd}" stroke-linecap="round" '
                       f'stroke-opacity="{opa(mopa):.3f}"/>')
    if iwd > 0 and iopa > 0 and (aen - ast) > 0:
        r = min(o.w, o.h) / 2.0 - iwd / 2.0
        d = arc_path(cx, cy, r, ast, aen)
        if d:
            out.append(f'{indent}<path d="{d}" fill="none" stroke="#{icol}" '
                       f'stroke-width="{iwd}" stroke-linecap="round" '
                       f'stroke-opacity="{opa(iopa):.3f}"/>')
    return out


def line(o, indent="  "):
    try:
        lwd, lcol, lround, lopa = (int(o.extras[1]), o.extras[2],
                                   o.extras[3], int(o.extras[4]))
    except (IndexError, ValueError):
        return []
    pts = o.pts
    if len(pts) < 2:
        return []
    xy = " ".join(f"{o.x1 + x},{o.y1 + y}" for x, y in pts)
    cap = 'stroke-linejoin="round" stroke-linecap="round" ' if lround == 1 else ""
    return [f'{indent}<polyline points="{xy}" fill="none" stroke="#{lcol}" '
            f'stroke-width="{lwd}" {cap}stroke-opacity="{opa(lopa):.3f}"/>']


def bar(o, indent="  "):
    try:
        val, vmin, vmax, icol = (int(o.extras[0]), int(o.extras[1]),
                                 int(o.extras[2]), o.extras[3])
    except (IndexError, ValueError):
        return []
    sym = len(o.extras) > 4 and o.extras[4] == "sym"
    span = max(1, vmax - vmin)
    frac = (val - vmin) / span
    out = rect(o, indent)
    rx = lvgl_rx(o)
    if o.w >= o.h:                                    # horizontal
        full = o.w
        if sym:
            half = full / 2.0
            wdt = half * abs(frac * 2 - 1)
            x = o.x1 + (half - wdt if frac < 0.5 else half)
        else:
            wdt = full * frac
            x = o.x1
        hgt, y = o.h, o.y1
    else:                                             # vertical (fills up)
        x, wdt = o.x1, o.w
        hgt = o.h * frac
        y = o.y1 + (o.h - hgt)
    if wdt > 0.5 and hgt > 0.5:
        out.append(f'{indent}<rect x="{x:.2f}" y="{y:.2f}" width="{wdt:.2f}" '
                   f'height="{hgt:.2f}" rx="{rx:.2f}" fill="#{icol}"/>')
    return out


def text(o, indent="  "):
    if not o.text.strip():
        return []
    size, lh, bl = FONT_METRICS.get(o.font, (14, 16, 3))
    # lv_text_align_t: 0=AUTO (left for LTR), 1=LEFT, 2=CENTER, 3=RIGHT
    anchor = {0: "start", 1: "start", 2: "middle", 3: "end"}.get(o.talign, "start")
    x = {0: o.x1, 1: o.x1, 2: (o.x1 + o.x2 + 1) / 2.0, 3: o.x2 + 1}[o.talign]
    baseline = o.y1 + (lh - bl)
    return [f'{indent}<text x="{x:.2f}" y="{baseline:.2f}" font-size="{size}px" '
            f'text-anchor="{anchor}" fill="#{o.tcol}" xml:space="preserve">'
            f'{esc(o.text)}</text>']


# ── svg assembly ────────────────────────────────────────────────────
def font_style(ttf, cache="/tmp/_md7_font.woff2"):
    """Subset Montserrat to printable ASCII once, return an @font-face rule."""
    if not os.path.exists(ttf):
        return ""
    try:
        from fontTools import subset as fsubset
        from fontTools.ttLib import TTFont
    except ImportError:
        return ""
    import io
    if not os.path.exists(cache):
        opts = fsubset.Options()
        opts.flavor = "woff2"
        font = fsubset.load_font(ttf, opts)
        sub = fsubset.Subsetter(options=opts)
        sub.populate(text="".join(chr(c) for c in range(32, 127)) + "°±¦")
        sub.subset(font)
        font.flavor = "woff2"
        font.save(cache)
    b64 = base64.b64encode(open(cache, "rb").read()).decode()
    return ("<style>@font-face{font-family:'MD7';src:url(data:font/woff2;"
            f"base64,{b64}) format('woff2');font-weight:500;}}"
            "text{font-family:'MD7',sans-serif;font-weight:500;"
            "white-space:pre;}</style>")


def node_shapes(o):
    if o.cls == "L":
        return text(o)
    if o.cls == "N":
        return line(o)
    if o.cls == "A":
        return arc(o)
    if o.cls == "B":
        return bar(o)
    return rect(o)


def clip_rects(objs):
    """LVGL clips children to their parent's box; compute that per object.

    Returns (clips, hidden): clips maps idx -> (x1, y1, x2, y2, rx) for
    objects that are cut but still partly visible, hidden is the set of
    objects (and their children) that fall completely outside an ancestor's
    box.  rx comes from the innermost ancestor with clip_corner set, which is
    how a page rounds the corners of a fill that is drawn as square rows (the
    Free Play VU meter)."""
    by_idx = {o.idx: o for o in objs}
    clips, hidden = {}, set()
    for o in objs:
        clip = [0, 0, W - 1, H - 1]
        rx = 0
        p = o.parent
        while p != -1 and p in by_idx:
            a = by_idx[p]
            clip = [max(clip[0], a.x1), max(clip[1], a.y1),
                    min(clip[2], a.x2), min(clip[3], a.y2)]
            if a.clip_corner:
                rx = lvgl_rx(a)
            p = a.parent
        if clip[0] > clip[2] or clip[1] > clip[3]:
            hidden.add(o.idx)
        elif (clip[0] > o.x1 or clip[1] > o.y1 or clip[2] < o.x2
              or clip[3] < o.y2 or rx):
            clips[o.idx] = (clip[0], clip[1], clip[2], clip[3], rx)
    return clips, hidden


def render(objs, title="MD-7 page", embed_font=True):
    out = ['<?xml version="1.0" encoding="UTF-8"?>',
           f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" '
           f'viewBox="0 0 {W} {H}" shape-rendering="geometricPrecision">',
           f'  <title>{esc(title)}</title>']
    style = font_style(FONT_TTF) if embed_font else ""
    clips, hidden = clip_rects(objs)
    defs = [style] if style else []
    clip_id = {}
    for i, box in enumerate(sorted(set(clips.values()))):
        cid = f"clip{i}"
        clip_id[box] = cid
        x1, y1, x2, y2, rx = box
        rx_attr = f' rx="{rx:.2f}"' if rx else ""
        defs.append(f'<clipPath id="{cid}"><rect x="{x1}" y="{y1}" '
                    f'width="{x2 - x1 + 1}" height="{y2 - y1 + 1}"'
                    f'{rx_attr}/></clipPath>')
    if defs:
        out.append("  <defs>" + "".join(defs) + "</defs>")
    for o in objs:
        if o.idx in hidden or o.x2 < o.x1 or o.y2 < o.y1:
            continue
        shapes = node_shapes(o)
        if not shapes:
            continue
        cid = clip_id.get(clips[o.idx]) if o.idx in clips else None
        if cid:
            out.append(f'  <g clip-path="url(#{cid})">')
            out += ["  " + s for s in shapes]
            out.append("  </g>")
        else:
            out += shapes
    out.append("</svg>")
    return "\n".join(out) + "\n"


# ── rendering + comparison ──────────────────────────────────────────
def chrome_png(svg_path, out_png):
    """Render an SVG at exactly WxH with headless Chrome."""
    if not os.path.exists(CHROME):
        return False
    html = os.path.join(tempfile.gettempdir(), "_md7_render.html")
    with open(html, "w") as f:
        f.write('<!doctype html><meta charset="utf-8">'
                '<style>html,body{margin:0;padding:0;background:#000;'
                'overflow:hidden}svg{display:block}</style>'
                f'<img src="file://{svg_path}" width="{W}" height="{H}">')
    if os.path.exists(out_png):
        os.remove(out_png)
    subprocess.run([CHROME, "--headless=new", "--disable-gpu",
                    "--hide-scrollbars", "--force-device-scale-factor=1",
                    f"--window-size={W},{H}", f"--screenshot={out_png}",
                    f"file://{html}"],
                   capture_output=True, timeout=120)
    return os.path.exists(out_png)


def compare(png_src, svg_path):
    """Pixel difference between the firmware screenshot and the rendered SVG."""
    from PIL import Image, ImageChops
    tmp = os.path.join(tempfile.gettempdir(), "_md7_svg.png")
    if not chrome_png(svg_path, tmp):
        print("  (skipped diff: Chrome not found)")
        return None
    a = Image.open(png_src).convert("RGB")
    b = Image.open(tmp).convert("RGB").crop((0, 0, a.width, a.height))
    diff = ImageChops.difference(a, b)
    px = list(diff.getdata())
    chans = [v for p in px for v in p]
    mean = sum(chans) / len(chans)
    over = sum(1 for v in chans if v > 32) / len(chans) * 100
    worst = max(chans)
    out_png = os.path.splitext(png_src)[0] + "_diff.png"
    diff.point(lambda v: min(255, v * 3)).save(out_png)
    print(f"  diff vs {os.path.basename(png_src)}: mean={mean:.2f} "
          f"max={worst} {over:.1f}% channels >32  (diff image: {out_png})")
    return mean, worst, over


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port of Board A (uses 'tre')")
    ap.add_argument("--dump", help="read a saved tree dump instead of a port")
    ap.add_argument("-o", "--out", required=True, help="SVG to write")
    ap.add_argument("--title", default="MD-7 page")
    ap.add_argument("--png", help="capture a PNG first (same UI state)")
    ap.add_argument("--compare", action="store_true",
                    help="diff the SVG against --png")
    ap.add_argument("--no-font", action="store_true", help="do not embed the font")
    args = ap.parse_args()

    if args.png:
        if not args.port:
            sys.exit("--png needs --port")
        cap = os.path.join(HERE, "capture_now.py")
        subprocess.run([sys.executable, cap, args.port, args.png], check=True,
                       capture_output=True)
        print(f"captured {args.png}")

    text = open(args.dump).read() if args.dump else read_dump(args.port)
    objs = parse_dump(text)
    if not objs:
        sys.exit("no objects in the dump")
    svg = render(objs, args.title, embed_font=not args.no_font)
    with open(args.out, "w") as f:
        f.write(svg)
    print(f"wrote {args.out} ({len(svg) / 1024:.0f} KB, {len(objs)} objects)")

    if args.compare and args.png:
        compare(args.png, os.path.abspath(args.out))


if __name__ == "__main__":
    main()
