#!/usr/bin/env python3
"""Capture Board A's screen and report text overflows + zoomed crops.

Reuses capture_now.py for the transport/decode.  Prints, for each named
band, the leftmost/rightmost "ink" pixel column (background is #0A0A0E),
so out-of-range text is measured instead of eyeballed.  Also writes
zoomed PNG crops for visual checks.

Usage:
    python3 scripts/analyze_capture.py [port] [out_prefix]

Defaults: /dev/cu.usbmodem124201 and /tmp/cap
"""

import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capture_now as cn

try:
    import serial
except ImportError:
    sys.exit("pyserial required")

BG = (10, 10, 14)          # sequencer page background 0x0A0A0E
THRESH = 25                # ink if any channel differs from bg by > this


def is_ink(px):
    return (abs(px[0] - BG[0]) > THRESH or abs(px[1] - BG[1]) > THRESH
            or abs(px[2] - BG[2]) > THRESH)


def band_extents(rows, y0, y1):
    """Return (leftmost, rightmost) ink x within rows y0..y1, or None."""
    lo, hi = None, None
    for y in range(max(0, y0), min(len(rows), y1 + 1)):
        for x, px in enumerate(rows[y]):
            if is_ink(px):
                if lo is None or x < lo:
                    lo = x
                if hi is None or x > hi:
                    hi = x
    return lo, hi


def save_zoom(path, rows, x0, y0, x1, y1, scale=2):
    crop = [[rows[y][x] for x in range(x0, min(x1 + 1, len(rows[y])))]
            for y in range(y0, min(y1 + 1, len(rows)))]
    h = len(crop) * scale
    w = (len(crop[0]) if crop else 0) * scale
    zoomed = [[p for p in row for _ in range(scale)] for row in crop]
    zoomed = [r for r in zoomed for _ in range(scale)]
    cn.write_png(path, w, h, zoomed)


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "/dev/cu.usbmodem124201"
    prefix = sys.argv[2] if len(sys.argv) > 2 else "/tmp/cap"

    ser = serial.Serial(port, 115200, timeout=1.0)
    ser.close()

    # (2026-10-01) shared grabber: the firmware dumps the screen in strips
    # of up to DRAW_BUF_LINES rows; grab_screen stacks them in order.
    W, rows = cn.grab_screen(port)
    cn.write_png(prefix + "_full.png", W, len(rows), rows)

    # Debug samples: title area (teal?), stop chip, LEN area, legend line
    for (sx, sy, label) in ((8, 6, "title"), (95, 6, "stop chip"),
                            (380, 105, "len"), (40, 130, "legend")):
        print(f"sample {label:10s} ({sx},{sy}) = {rows[sy][sx]}")
    for y in (3, 6, 10, 105, 130, 136):
        ink = sum(1 for px in rows[y] if is_ink(px))
        print(f"row y={y}: ink pixels = {ink}")

    bands = [
        ("header  y0-16 ", 0, 16),
        ("footer  y98-112", 98, 112),
        ("legend  y120-141", 120, 141),
        ("grid    y30-95 ", 30, 95),
    ]
    for name, y0, y1 in bands:
        lo, hi = band_extents(rows, y0, y1)
        if lo is None:
            print(f"{name}: NO INK")
        else:
            print(f"{name}: x {lo}..{hi}   (edge=427; "
                  f"{'RIGHT-CLIPPED' if hi >= 427 else ''}"
                  f"{' LEFT-CLIPPED' if lo <= 0 else ''})")

    save_zoom(prefix + "_header.png", rows, 0, 0, 427, 17, scale=2)
    save_zoom(prefix + "_hdr_right.png", rows, 320, 0, 427, 17, scale=3)
    save_zoom(prefix + "_foot_right.png", rows, 290, 96, 427, 114, scale=3)
    save_zoom(prefix + "_legend.png", rows, 0, 118, 427, 141, scale=2)
    print(f"crops: {prefix}_header/_hdr_right/_foot_right/_legend.png")


if __name__ == "__main__":
    main()
