#!/usr/bin/env python3
"""Trigger a screen capture on Board A and save it as a PNG.

The firmware listens for "cap" + newline on the USB console and dumps
the current page as two 71-row BMP strips (hex between <<<BMP_START>>> /
<<<BMP_END>>> markers).  This script sends the command (repeatedly, in
case the board is still booting) and stitches the two strips.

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

    ser = serial.Serial(port, 115200, timeout=1.0)
    buf = b""
    frames = []
    t0 = time.time()
    last_ping = 0.0
    while time.time() - t0 < 45 and len(frames) < 2:
        # Re-ping until the first frame arrives; the running dump will
        # deliver the second strip by itself.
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
            w, h, _ = bmp_pixels(bmp)
            # A valid strip is the full draw buffer: 428 x 71.
            if h != 71:
                print(f"ignoring odd frame {w}x{h} (expected 428x71)")
                continue
            frames.append(bmp)
            print(f"frame {len(frames)}: {w}x{h}, {len(bmp)} bytes")
            if len(frames) >= 2:
                break
    ser.close()

    if len(frames) < 2:
        sys.exit(f"only {len(frames)} frame(s) received — is Board A running "
                 "firmware with the 'cap' trigger?")

    w1, h1, r1 = bmp_pixels(frames[0])
    w2, h2, r2 = bmp_pixels(frames[1])
    write_png(out, max(w1, w2), h1 + h2, r1 + r2)
    print(f"saved {out} ({max(w1, w2)}x{h1 + h2})")


if __name__ == "__main__":
    main()
