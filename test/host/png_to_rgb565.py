#!/usr/bin/env python3
"""Converts 8-bit RGB / RGBA PNGs (non-interlaced) to raw RGB565, little-endian,
row by row, for the screen mirror bench.  Standard library only.

usage: png_to_rgb565.py OUT_DIR PNG...
Writes OUT_DIR/<name>.rgb565 for each PNG that is exactly 428 x 142.
"""
import os
import struct
import sys
import zlib

W, H = 428, 142


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png(path):
    data = open(path, 'rb').read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('not a PNG')
    at, idat, w, h, depth, ctype, interlace = 8, b'', 0, 0, 0, 0, 0
    while at + 8 <= len(data):
        n, kind = struct.unpack('>I4s', data[at:at + 8])
        body = data[at + 8:at + 8 + n]
        at += 12 + n
        if kind == b'IHDR':
            w, h, depth, ctype, _, _, interlace = struct.unpack('>IIBBBBB', body)
        elif kind == b'IDAT':
            idat += body
        elif kind == b'IEND':
            break
    if depth != 8 or ctype not in (2, 6) or interlace:
        raise ValueError('only 8-bit RGB/RGBA, not interlaced')
    bpp = 3 if ctype == 2 else 4
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev, at = [], bytearray(stride), 0
    for _ in range(h):
        f, line = raw[at], bytearray(raw[at + 1:at + 1 + stride])
        at += 1 + stride
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                line[i] = (line[i] + paeth(a, b, c)) & 255
        rows.append(line)
        prev = line
    return w, h, bpp, rows


def main():
    out_dir = sys.argv[1]
    os.makedirs(out_dir, exist_ok=True)
    for path in sys.argv[2:]:
        w, h, bpp, rows = read_png(path)
        if (w, h) != (W, H):
            continue
        out = bytearray()
        for line in rows:
            for x in range(w):
                r, g, b = line[x * bpp], line[x * bpp + 1], line[x * bpp + 2]
                v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
                out += struct.pack('<H', v)
        name = os.path.splitext(os.path.basename(path))[0]
        open(os.path.join(out_dir, name + '.rgb565'), 'wb').write(out)


if __name__ == '__main__':
    main()
