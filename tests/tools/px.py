#!/usr/bin/env python3
"""px.py FILE X Y  -> prints 'R G B' of an 8 bit RGB/RGBA PNG (no PIL in the container)."""
import sys, zlib, struct
def load(path):
    d = open(path, 'rb').read(); i = 8; raw = b''; w = h = ct = 0
    while i < len(d):
        n, t = struct.unpack('>I4s', d[i:i+8]); c = d[i+8:i+8+n]
        if t == b'IHDR': w, h, _, ct = struct.unpack('>IIBB', c[:10])
        if t == b'IDAT': raw += c
        i += 12 + n
    bpp = 4 if ct == 6 else 3; r = zlib.decompress(raw); st = w * bpp
    out = []; prev = bytearray(st); p = 0
    for y in range(h):
        f = r[p]; line = bytearray(r[p+1:p+1+st]); p += 1 + st
        for x in range(st):
            a = line[x-bpp] if x >= bpp else 0; b = prev[x]; c = prev[x-bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out.append(bytes(line)); prev = line
    return w, h, bpp, out
if __name__ == '__main__':
    w, h, bpp, rows = load(sys.argv[1]); x, y = int(sys.argv[2]), int(sys.argv[3])
    print(*rows[y][x*bpp:x*bpp+3])
