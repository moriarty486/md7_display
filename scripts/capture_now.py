#!/usr/bin/env python3
"""Trigger a screen capture on Board A and save it as a PNG.

The firmware listens for "cap" + newline on the USB console and dumps
 the current page as BMP strips of up to DRAW_BUF_LINES rows (hex
between <<<BMP_START>>> / <<<BMP_END>>> markers).  This script sends
the command (repeatedly, in case the board is still booting) and
stitches the strips in arrival order.

Usage:
    python3 scripts/capture_now.py [port] [out.png]

Defaults: /dev/cu.usbmodem124201 and /tmp/capture.png
"""

import struct
import sys
import time
import zlib

try:
    import serial
except ImportError:
    sys.exit("pyserial required: pip3 install pyserial")

START = b"<<<BMP_START>>>"
END = b"<<<BMP_END>>>"
DEFAULT_PORT = "/dev/cu.usbmodem124201"
DEFAULT_OUT = "/tmp/capture.png"
FULL_H = 142        # NV3007 panel height — strips stack up to this
STRIP_MAX = 32      # firmware draws in DRAW_BUF_LINES-row chunks


def grab_screen(port, budget_s=80):
    """Capture the full screen; returns (width, top-down rows)."""
    ser = serial.Serial(port, 115200, timeout=1.0)
    buf = b""
    frames = []
    rows = []
    t0 = time.time()
    last_ping = 0.0
    while time.time() - t0 < budget_s and len(rows) < FULL_H:
        # Re-ping until the dump starts; the running dump then streams
        # every strip by itself.
        if not frames and time.time() - last_ping > 3.0:
            ser.write(b"cap\n")
            ser.flush()
            last_ping = time.time()
            print("sent 'cap' ...")
        chunk = ser.read(8192)
        if not chunk:
            continue
        buf += chunk
        while True:
            i = buf.find(START)
            j = buf.find(END)
            if i == -1 or j == -1 or j < i:
                break
            payload = buf[i + len(START):j]
            buf = buf[j + len(END):]
            try:
                lines = payload.strip().split(b"\n")
                bmp = bytes.fromhex(b"".join(l.strip() for l in lines[1:]).decode())
            except (ValueError, UnicodeDecodeError):
                continue
            if len(bmp) <= 66:
                continue
            w, h, r = bmp_pixels(bmp)
            if h > STRIP_MAX:
                print(f"ignoring odd frame {w}x{h}")
                continue
            frames.append(bmp)
            rows += r
            print(f"frame {len(frames)}: {w}x{h} (rows {len(rows)}/{FULL_H})")
    ser.close()
    if len(rows) < FULL_H:
        raise RuntimeError(
            f"only {len(rows)}/{FULL_H} rows received — is Board A running "
            "firmware with the 'cap' trigger?")
    w = max(len(r) for r in rows)
    return w, rows[:FULL_H]


def bmp_pixels(bmp):
    """Decode a 16/24-bit BMP into (w, h, top-down rows of RGB tuples)."""
    off = struct.unpack_from("<I", bmp, 10)[0]
    w = struct.unpack_from("<i", bmp, 18)[0]
    h = abs(struct.unpack_from("<i", bmp, 22)[0])
    bpp = struct.unpack_from("<H", bmp, 28)[0]
    stride = ((w * bpp // 8) + 3) // 4 * 4
    rows = []
    for y in range(h):
        src = off + (h - 1 - y) * stride          # BMP rows are bottom-up
        row = bmp[src:src + w * bpp // 8]
        if bpp == 16:
            px = [(((v >> 11) & 0x1F) << 3, ((v >> 5) & 0x3F) << 2, (v & 0x1F) << 3)
                  for v in struct.unpack_from("<%dH" % w, row)]
        else:
            px = [(row[i + 2], row[i + 1], row[i]) for i in range(0, w * 3, 3)]
        rows.append(px)
    return w, h, rows


def write_png(path, w, h, rows):
    raw = b"".join(b"\x00" + b"".join(bytes(p) for p in r) for r in rows)

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9))
                + chunk(b"IEND", b""))


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_PORT
    out = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_OUT
    w, rows = grab_screen(port)
    write_png(out, w, len(rows), rows)
    print(f"saved {out} ({w}x{len(rows)})")


if __name__ == "__main__":
    main()
