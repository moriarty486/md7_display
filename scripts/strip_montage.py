#!/usr/bin/env python3
"""Build a montage of saved capture strips (both orientations) for inspection."""
import struct
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capture_now as cn


def decode_rows(path):
    bmp = open(path, "rb").read()
    off = struct.unpack_from("<I", bmp, 10)[0]
    w = struct.unpack_from("<i", bmp, 18)[0]
    h = abs(struct.unpack_from("<i", bmp, 22)[0])
    bpp = struct.unpack_from("<H", bmp, 28)[0]
    stride = ((w * bpp // 8) + 3) // 4 * 4
    raw = []
    for y in range(h):                      # BMP rows: bottom-up
        src = off + y * stride
        row = bmp[src:src + w * bpp // 8]
        if bpp == 16:
            px = [(((v >> 11) & 0x1F) << 3, ((v >> 5) & 0x3F) << 2, (v & 0x1F) << 3)
                  for v in struct.unpack_from("<%dH" % w, row)]
        else:
            px = [(row[i + 2], row[i + 1], row[i]) for i in range(0, w * 3, 3)]
        raw.append(px)
    return raw                            # raw[0] = file's first row = BOTTOM


def main():
    p0, p1 = sys.argv[1], sys.argv[2]
    out = sys.argv[3] if len(sys.argv) > 3 else "/tmp/montage.png"
    sep = [(255, 0, 0)] * 428
    rows = []
    for p in (p0, p1):
        raw = decode_rows(p)              # bottom-up file order
        rows += [sep] + list(reversed(raw)) + [sep] + raw
    # order after loop: [sep, s(top-down), sep, s(bottom-up), sep, s2..., ...]
    labels = None
    cn.write_png(out, 428, len(rows), rows)
    print(f"{out}: {len(rows)} rows; sections: "
          f"[sep|strip0-topdown|sep|strip0-fileorder|sep|strip1-topdown|sep|strip1-fileorder|sep]")


if __name__ == "__main__":
    main()
