#!/usr/bin/env python3
"""Abstract dark blue wallpaper for the README screenshots (pure Python, no PIL)."""
import math, struct, sys, zlib
W, H = 1920, 1080
out = sys.argv[1] if len(sys.argv) > 1 else "wallpaper.png"
glows = [(0.62, 0.58, 0.42, (40, 110, 230)), (0.78, 0.40, 0.28, (90, 60, 220)), (0.45, 0.75, 0.30, (20, 160, 220))]
rows = []
for y in range(H):
    v = y / H
    row = bytearray([0])
    for x in range(W):
        u = x / W
        r, g, b = 8 + 10 * v, 12 + 14 * v, 28 + 30 * v
        for cx, cy, rad, (gr, gg, gb) in glows:
            d = math.hypot((u - cx) * 1.6, v - cy) / rad
            k = math.exp(-d * d * 2.2) * 0.85
            r += gr * k; g += gg * k; b += gb * k
        # soft ribbon like a bloom petal
        rib = math.exp(-((v - 0.55 - 0.18 * math.sin(u * 3.1 + 0.6)) ** 2) / 0.004) * 0.5
        r += 60 * rib; g += 120 * rib; b += 255 * rib
        row += bytes((min(255, int(r)), min(255, int(g)), min(255, int(b))))
    rows.append(bytes(row))
def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) + \
      chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b"")
open(out, "wb").write(png)
