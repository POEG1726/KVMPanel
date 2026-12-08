#!/usr/bin/env python3
"""Convert a binary PPM (P6), written by the Dashboard headless snapshot, to PNG.

Stdlib only: a minimal PNG encoder built on zlib, one scanline at a time with a
filter type 0 (None) prefix per row, matching the Truecolour 8-bit layout.

Usage: ppm2png.py <in.ppm> <out.png>
"""

import struct
import sys
import zlib


def read_ppm(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:2] != b"P6":
        raise ValueError("not a binary (P6) PPM")
    index = 2

    def token():
        nonlocal index
        while index < len(data):
            if data[index] == ord("#"):
                while index < len(data) and data[index] != 10:
                    index += 1
            elif data[index] in (32, 9, 10, 13):
                index += 1
            else:
                break
        start = index
        while index < len(data) and data[index] not in (32, 9, 10, 13):
            index += 1
        return data[start:index]

    width, height, maxval = int(token()), int(token()), int(token())
    index += 1  # the single whitespace byte after the maximum component value
    if maxval != 255:
        raise ValueError("only 8-bit-per-channel PPM is supported")
    pixels = data[index:index + width * height * 3]
    if len(pixels) != width * height * 3:
        raise ValueError("truncated PPM pixel data")
    return width, height, pixels


def chunk(tag, body):
    return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)


def write_png(path, width, height, pixels):
    stride = width * 3
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw += pixels[y * stride:(y + 1) * stride]
    out = b"\x89PNG\r\n\x1a\n"
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    out += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    out += chunk(b"IEND", b"")
    with open(path, "wb") as handle:
        handle.write(out)


def main(argv):
    if len(argv) != 2:
        sys.stderr.write("usage: ppm2png.py <in.ppm> <out.png>\n")
        return 2
    width, height, pixels = read_ppm(argv[0])
    write_png(argv[1], width, height, pixels)
    print("wrote %s %dx%d" % (argv[1], width, height))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
