"""Synthetic texture-pack pictures and a reader for .aether files, for tests/hdpack only (no game data).

  packtool.py png PATH W H [alpha] [seed]      a real RGBA .png (a pattern that compresses well)
  packtool.py pngsize PATH W H SIZE [seed]     another opaque .png of exactly SIZE bytes (padded)
  packtool.py pnghead PATH W H                 only a valid .png header claiming W x H, and junk after it
  packtool.py dds PATH W H LEVELS [seed]       a DXT5 .dds with LEVELS levels of random blocks
  packtool.py dump PACK                        the textures of a .aether, one line each, sorted by name
"""
import hashlib
import random
import struct
import sys
import zlib


def png(path, w, h, alpha=False, seed=1, size=None):
    r = random.Random(seed)
    a, b, c = r.randrange(256), r.randrange(256), r.randrange(256)
    # rows repeat every 256 lines: 256 of them made once, so large pictures are quick to write
    rows_of = []
    for y in range(min(h, 256)):
        row = bytearray(b"\0")
        for x in range(w):
            row += bytes(((x + a) & 255, (x + y + b) & 255, ((x * 3 + y) + c) & 255, ((x + y) & 255) if alpha else 255))
        rows_of.append(bytes(row))
    rows = b"".join(rows_of[y % 256] for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    data += chunk(b"IDAT", zlib.compress(bytes(rows), 6))
    if size is not None:  # padded to SIZE bytes with an ancillary chunk that readers skip
        k = size - len(data) - 12 - 12
        if k < 0:
            return False
        data += chunk(b"pdDg", b"\0" * k)
    data += chunk(b"IEND", b"")
    open(path, "wb").write(data)
    return True


def png_sized(path, w, h, size, seed):
    for s in range(seed, seed + 1000):
        if png(path, w, h, False, s, size):
            return
    sys.exit("no picture of that size")


def pnghead(path, w, h):
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + b"\0" * 64)


def dds(path, w, h, levels, seed=1):
    r = random.Random(seed)
    hd = bytearray(128)
    hd[0:4] = b"DDS "
    struct.pack_into("<IIIII", hd, 4, 124, 0x21007, h, w, 0)
    struct.pack_into("<I", hd, 28, levels)
    struct.pack_into("<I", hd, 76, 32)
    hd[84:88] = b"DXT5"
    body = bytearray()
    x, y = w, h
    for _ in range(levels):
        n = ((x + 3) // 4) * ((y + 3) // 4)
        body += r.randbytes(16 * n)
        x, y = max(1, x // 2), max(1, y // 2)
    open(path, "wb").write(bytes(hd) + bytes(body))


def dump(path):
    d = open(path, "rb").read()
    magic, n, size, gen = struct.unpack_from("<IIII", d, 0)
    if magic != 0x31585441 or size != 24:
        sys.exit("not a texture pack")
    out = []
    for i in range(n):
        name, kind, w, h, nbytes, off = struct.unpack_from("<IIHHIQ", d, 16 + 24 * i)
        if off + nbytes > len(d):
            sys.exit("entry past the end")
        out.append(f"{name:08x} {kind} {w} {h} {hashlib.sha256(d[off:off + nbytes]).hexdigest()[:16]}")
    print("\n".join(sorted(out)))


cmd = sys.argv[1]
if cmd == "png":
    png(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), len(sys.argv) > 5 and sys.argv[5] == "alpha", int(sys.argv[6]) if len(sys.argv) > 6 else 1)
elif cmd == "pngsize":
    png_sized(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5]), int(sys.argv[6]) if len(sys.argv) > 6 else 1)
elif cmd == "pnghead":
    pnghead(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
elif cmd == "dds":
    dds(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5]), int(sys.argv[6]) if len(sys.argv) > 6 else 1)
elif cmd == "dump":
    dump(sys.argv[2])
