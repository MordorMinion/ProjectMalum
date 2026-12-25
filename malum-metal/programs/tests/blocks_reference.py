#!/usr/bin/env python3
"""Compressed textures and what their texels must be, for tests/blocks.m.

SPDX-License-Identifier: MIT

The texels come from decoders that share no code with Mesa: Arm's astcenc (astc-encoder-py), imagecodecs (bcdec),
texture2ddecoder and Pillow from PyPI, and, for the one- and two-channel formats, the few lines of their
specifications below.
Usage: blocks_reference.py OUT
"""

import struct
import sys

import astc_encoder as astc
import imagecodecs
import numpy as np
import texture2ddecoder as t2d
from PIL import Image

WIDTH, HEIGHT = map(int, sys.argv[2].split("x")) if len(sys.argv) > 2 else (61, 45)  # no level ends at a block's edge, and the last ones are smaller than a block
ASTC = ["4x4", "5x4", "5x5", "6x5", "6x6", None, "8x5", "8x6", "8x8", "10x5", "10x6", "10x8", "10x10", "12x10", "12x12"]
EAC = [
    (-3, -6, -9, -15, 2, 5, 8, 14), (-3, -7, -10, -13, 2, 6, 9, 12), (-2, -5, -8, -13, 1, 4, 7, 12),
    (-2, -4, -6, -13, 1, 3, 5, 12), (-3, -6, -8, -12, 2, 5, 7, 11), (-3, -7, -9, -11, 2, 6, 8, 10),
    (-4, -7, -8, -11, 3, 6, 7, 10), (-3, -5, -8, -11, 2, 4, 7, 10), (-2, -6, -8, -10, 1, 5, 7, 9),
    (-2, -5, -8, -10, 1, 4, 7, 9), (-2, -4, -8, -10, 1, 3, 7, 9), (-2, -5, -7, -10, 1, 4, 6, 9),
    (-3, -4, -7, -10, 2, 3, 6, 9), (-1, -2, -3, -10, 0, 1, 2, 9), (-4, -6, -8, -9, 3, 5, 7, 8),
    (-3, -5, -7, -9, 2, 4, 6, 8),
]  # fmt: skip


def bc4(block, signed):
    a, b = struct.unpack("bb" if signed else "BB", block[:2])
    low, high = (-127, 127) if signed else (0, 255)
    a, b = max(a, low), max(b, low)
    if a > b:
        ramp = [a, b] + [((7 - i) * a + i * b) / 7 for i in range(1, 7)]
    else:
        ramp = [a, b] + [((5 - i) * a + i * b) / 5 for i in range(1, 5)] + [low, high]
    bits = int.from_bytes(block[2:], "little")
    return np.array([ramp[bits >> 3 * i & 7] / high for i in range(16)]).reshape(4, 4)


def eac(block, signed):
    bits = int.from_bytes(block, "big")
    base, factor, table = bits >> 56, bits >> 52 & 15, EAC[bits >> 48 & 15]
    if signed:
        base = max(base - 256 if base > 127 else base, -127) * 8
        low, high = -1023, 1023
    else:
        base, low, high = base * 8 + 4, 0, 2047
    out = np.zeros((4, 4))
    for i in range(16):  # texels go down the columns
        step = table[bits >> 45 - 3 * i & 7] * (factor * 8 or 1)
        out[i % 4, i // 4] = min(max(base + step, low), high) / high
    return out


def channels(decode, count, signed):
    def run(data, w, h):
        out = np.zeros((h + 3 & ~3, w + 3 & ~3, 4))
        out[..., 3] = 1
        at = 0
        for y in range(0, h, 4):
            for x in range(0, w, 4):
                for c in range(count):
                    out[y : y + 4, x : x + 4, c] = decode(data[at : at + 8], signed)
                    at += 8
        return out[:h, :w]

    return run


def bgra(decode, opaque=False):
    def run(data, w, h):
        # whole blocks: not every decoder takes a picture that ends within one
        ww, hh = w + 3 & ~3, h + 3 & ~3
        out = np.frombuffer(decode(data, ww, hh), np.uint8).reshape(hh, ww, 4)[:h, :w, [2, 1, 0, 3]] / 255
        if opaque:
            out[..., 3] = 1
        return out

    return run


def etc2a1(data, w, h):
    out = bgra(t2d.decode_etc2a1)(data, w, h)
    out[out[..., 3] == 0] = 0  # transparent texels are black, which this decoder leaves to its caller
    return out


def bc6h(signed):
    def run(data, w, h):
        shape = (h + 3 & ~3, w + 3 & ~3, 3)
        out = np.ones((h, w, 4))
        out[..., :3] = imagecodecs.bcn_decode(data, -6 if signed else 6, shape=shape)[:h, :w]
        return out

    return run


def pillow(n, fmt, mode):
    def run(data, w, h):
        ww, hh = w + 3 & ~3, h + 3 & ~3
        out = np.asarray(Image.frombytes(mode, (ww, hh), data, "bcn", (n, fmt)).convert("RGBA")) / 255
        return out[:h, :w]

    return run


def rgba8(data, w, h):
    return np.frombuffer(data, np.uint8).reshape(h, w, 4) / 255


def picture(rng, w, h):
    y, x = np.mgrid[0:h, 0:w]
    image = np.stack([x * 4 % 256, y * 5 % 256, (x + y) * 3 % 256, 255 - x * y % 200], -1)
    return np.clip(image + rng.integers(-20, 20, image.shape), 0, 255).astype(np.uint8)


def astc_level(rng, w, h, block, srgb):
    bw, bh = map(int, block.split("x"))
    profile = astc.ASTCProfile.LDR_SRGB if srgb else astc.ASTCProfile.LDR
    config = astc.ASTCConfig(profile, bw, bh)
    context, swizzle = astc.ASTCContext(config), astc.ASTCSwizzle()
    image = astc.ASTCImage(astc.ASTCType.U8, w, h, 1, picture(rng, w, h).tobytes())
    data = context.compress(image, swizzle)
    back = context.decompress(data, astc.ASTCImage(astc.ASTCType.F32, w, h), swizzle)
    return data, np.frombuffer(back.data, np.float32).reshape(h, w, 4).astype(float)


def main(path):
    rng = np.random.default_rng(3588)
    # MTLPixelFormat: (bytes a block, decoder, how far a texel may be off, sRGB)
    loose, exact = 3.5 / 255, 1.01 / 255  # BC1 to BC3 leave the rounding of their ramps open
    plain = {
        70: (4, rgba8, exact, 0),  # not compressed: when this one fails, the test or the upload is at fault
        130: (8, pillow(1, "BC1", "RGBA"), loose, 0), 131: (8, pillow(1, "BC1", "RGBA"), loose, 1),
        132: (16, pillow(2, "BC2", "RGBA"), loose, 0), 133: (16, pillow(2, "BC2", "RGBA"), loose, 1),
        134: (16, pillow(3, "BC3", "RGBA"), loose, 0), 135: (16, pillow(3, "BC3", "RGBA"), loose, 1),
        140: (8, channels(bc4, 1, False), exact, 0), 141: (8, channels(bc4, 1, True), exact, 0),
        142: (16, channels(bc4, 2, False), exact, 0), 143: (16, channels(bc4, 2, True), exact, 0),
        150: (16, bc6h(True), 0, 0), 151: (16, bc6h(False), 0, 0),
        152: (16, bgra(t2d.decode_bc7), exact, 0), 153: (16, bgra(t2d.decode_bc7), exact, 1),
        170: (8, channels(eac, 1, False), exact, 0), 172: (8, channels(eac, 1, True), exact, 0),
        174: (16, channels(eac, 2, False), exact, 0), 176: (16, channels(eac, 2, True), exact, 0),
        178: (16, bgra(t2d.decode_etc2a8), exact, 0), 179: (16, bgra(t2d.decode_etc2a8), exact, 1),
        180: (8, bgra(t2d.decode_etc2, True), exact, 0), 181: (8, bgra(t2d.decode_etc2, True), exact, 1),
        182: (8, etc2a1, exact, 0), 183: (8, etc2a1, exact, 1),
    }  # fmt: skip
    textures = [(f, "1x1" if f == 70 else "4x4", *rest) for f, rest in plain.items()]
    for first, srgb in ((186, 1), (204, 0)):
        textures += [(first + i, b, 16, None, exact, srgb) for i, b in enumerate(ASTC) if b]

    with open(path, "wb") as out:
        out.write(struct.pack("<II", 0x4B4C4231, len(textures)))
        for fmt, block, size, decode, off, srgb in textures:
            bw, bh = map(int, block.split("x"))
            levels = WIDTH.bit_length()
            out.write(struct.pack("<7If", fmt, WIDTH, HEIGHT, levels, bw, bh, srgb, off))
            for level in range(levels):
                w, h = max(WIDTH >> level, 1), max(HEIGHT >> level, 1)
                if decode:
                    data = rng.integers(0, 256, -(-w // bw) * -(-h // bh) * size, np.uint8).tobytes()
                    texels = decode(data, w, h)
                else:
                    data, texels = astc_level(rng, w, h, block, srgb)
                out.write(struct.pack("<I", len(data)) + data + texels.astype("<f4").tobytes())


if __name__ == "__main__":
    main(sys.argv[1])
