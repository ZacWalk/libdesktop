#!/usr/bin/env python3
# This file is part of libdesktop, a C++20 platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Tests mcp_client's own work, apart from any application: a PNG compressed again keeps every pixel and every chunk
but the pixels', whatever filters, colour type and depth it came with - an alpha channel that leaves every pixel opaque
dropped - and comes out no larger; and name=value pairs are typed by a tool's schema as -tool: types them."""

import os
import random
import struct
import sys
import unittest
import zlib

# The client is imported from beside this file, and leaves no cache there.
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mcp_client import optimize_png, png_chunk, png_chunks, server_config, typed_arguments  # noqa: E402


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else b if pb <= pc else c


def reference_filter(row, prior, bpp, kind):
    """One row filtered byte by byte, as the PNG specification writes the filters."""
    out = bytearray()
    for i, x in enumerate(row):
        a = row[i - bpp] if i >= bpp else 0
        b = prior[i]
        c = prior[i - bpp] if i >= bpp else 0
        predictor = (0, a, b, (a + b) // 2, paeth(a, b, c))[kind]
        out.append((x - predictor) & 255)
    return bytes(out)


def reference_decode(data):
    """The pixel bytes of a non-interlaced PNG, decoded byte by byte, apart from the client's own decoding."""
    chunks = png_chunks(data)
    width, height, depth, colour = struct.unpack(">IIBB", dict(chunks)[b"IHDR"][:10])
    bits = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[colour] * depth
    row_bytes, bpp = (width * bits + 7) // 8, max(1, bits // 8)
    raw = zlib.decompress(b"".join(body for kind, body in chunks if kind == b"IDAT"))
    out, prior = bytearray(), bytes(row_bytes)
    for y in range(height):
        kind, line = raw[y * (row_bytes + 1)], raw[y * (row_bytes + 1) + 1:(y + 1) * (row_bytes + 1)]
        row = bytearray(row_bytes)
        for i in range(row_bytes):
            a = row[i - bpp] if i >= bpp else 0
            b = prior[i]
            c = prior[i - bpp] if i >= bpp else 0
            row[i] = (line[i] + (0, a, b, (a + b) // 2, paeth(a, b, c))[kind]) & 255
        out += row
        prior = row
    return bytes(out)


def make_png(width, height, depth, colour, pixels, filters, extra=()):
    """A PNG of the pixels, each row filtered as filters says and deflated quickly, with extra chunks before them."""
    bits = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[colour] * depth
    row_bytes, bpp = (width * bits + 7) // 8, max(1, bits // 8)
    rows, prior = bytearray(), bytes(row_bytes)
    for y in range(height):
        row = pixels[y * row_bytes:(y + 1) * row_bytes]
        kind = filters[y % len(filters)]
        rows += bytes([kind]) + reference_filter(row, prior, bpp, kind)
        prior = row
    header = struct.pack(">IIBBBBB", width, height, depth, colour, 0, 0, 0)
    body = b"".join(png_chunk(kind, data) for kind, data in extra)
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + body +
            png_chunk(b"IDAT", zlib.compress(bytes(rows), 1)) + png_chunk(b"IEND", b""))


def window_like(width, height, channels, seed):
    """Pixels as a window's are: flat ground, bars, a gradient and a little noise."""
    rng = random.Random(seed)
    out = bytearray()
    for y in range(height):
        for x in range(width):
            if y < height // 5:
                value = (32, 36, 40, 255)
            elif x < width // 4:
                value = (x * 255 // width, y * 255 // height, 128, 255)
            elif (x // 7 + y // 5) % 9 == 0:
                value = (rng.randrange(256), rng.randrange(256), rng.randrange(256), rng.randrange(256))
            else:
                value = (240, 240, 240, 200 if x % 13 == 0 else 255)
            out += bytes(value[:channels])
    return bytes(out)


class OptimizePng(unittest.TestCase):
    def check(self, png, pixels):
        optimized = optimize_png(png)
        self.assertLessEqual(len(optimized), len(png))
        self.assertEqual(reference_decode(optimized), pixels)
        return optimized

    def test_keeps_every_pixel_whatever_the_rows_filters(self):
        smaller = 0
        for colour, channels in ((2, 3), (6, 4), (0, 1), (4, 2)):
            pixels = window_like(61, 23, channels, colour)
            for filters in ((0,), (1,), (2,), (3,), (4,), (0, 1, 2, 3, 4)):
                with self.subTest(colour=colour, filters=filters):
                    png = make_png(61, 23, 8, colour, pixels, filters)
                    smaller += self.check(png, pixels) != png
        self.assertGreater(smaller, 12, "most come out smaller, so their rows were filtered again")

    def test_compresses_a_window_better_than_a_quick_deflate(self):
        pixels = window_like(320, 200, 3, 7)
        png = make_png(320, 200, 8, 2, pixels, (0,))
        optimized = self.check(png, pixels)
        self.assertLess(len(optimized), len(png) * 0.8)

    def test_keeps_sixteen_bit_and_small_depths(self):
        wide = bytes(b for byte in window_like(37, 11, 3, 3) for b in (byte, 255 - byte))
        self.check(make_png(37, 11, 16, 2, wide, (0, 4, 1)), wide)
        bits = bytes(random.Random(5).randrange(256) for _ in range(5 * 9))
        self.check(make_png(37, 9, 1, 0, bits, (2,)), bits)
        palette = [(b"PLTE", bytes(range(256)) * 3)]
        indexed = window_like(29, 13, 1, 9)
        self.check(make_png(29, 13, 8, 3, indexed, (1,), palette), indexed)

    def test_keeps_the_other_chunks(self):
        pixels = window_like(40, 10, 3, 1)
        text = (b"tEXt", b"Software\x00libdesktop")
        optimized = self.check(make_png(40, 10, 8, 2, pixels, (0,), [text]), pixels)
        self.assertIn(text, png_chunks(optimized))

    def test_a_one_pixel_wide_picture(self):
        pixels = bytes(range(0, 3 * 17))
        self.check(make_png(1, 17, 8, 2, pixels, (3, 4)), pixels)

    def test_drops_an_alpha_channel_that_leaves_every_pixel_opaque(self):
        for colour, channels, plain in ((6, 4, 2), (4, 2, 0)):
            with self.subTest(colour=colour):
                colours = window_like(53, 19, channels - 1, colour)
                pixels = bytearray()
                for i in range(0, len(colours), channels - 1):
                    pixels += colours[i:i + channels - 1] + b"\xff"
                optimized = optimize_png(make_png(53, 19, 8, colour, bytes(pixels), (0,)))
                self.assertEqual(dict(png_chunks(optimized))[b"IHDR"][9], plain, "the alpha channel is dropped")
                self.assertEqual(reference_decode(optimized), colours, "and every pixel's colour kept")

        pixels = bytearray(window_like(53, 19, 4, 6))
        pixels[3::4] = b"\xff" * (53 * 19)
        pixels[-1] = 254
        optimized = self.check(make_png(53, 19, 8, 6, bytes(pixels), (0,)), bytes(pixels))
        self.assertEqual(dict(png_chunks(optimized))[b"IHDR"][9], 6, "one pixel not quite opaque keeps it")

    def test_refuses_what_is_not_a_png(self):
        with self.assertRaises(ValueError):
            optimize_png(b"GIF89a")


class TypedArguments(unittest.TestCase):
    def test_types_each_value_as_the_schema_does(self):
        schema = {"properties": {"count": {"type": "integer"}, "scale": {"type": "number"},
                                 "image": {"type": "boolean"}, "names": {"type": "array"},
                                 "checks": {"type": "object"}}}
        self.assertEqual(typed_arguments(schema, ["path=C:\\a b\\c=d.png", "count=3", "scale=0.5", "image=no",
                                                  "names=a,b", 'checks={"Keep":true}', '{"extra":1}']),
                         {"path": "C:\\a b\\c=d.png", "count": 3, "scale": 0.5, "image": False,
                          "names": ["a", "b"], "checks": {"Keep": True}, "extra": 1})
        with self.assertRaises(ValueError):
            typed_arguments(schema, ["count"])


class ServerConfig(unittest.TestCase):
    def test_formats_config_for_each_client(self):
        exe = os.path.abspath("dui.exe")
        vscode = server_config(exe, name="dui", client="vscode", allow="write,capture", args=["C:\\dos"])
        self.assertEqual(vscode, {"servers": {"dui": {"type": "stdio", "command": exe,
                                                      "args": ["-mcp", "-mcp-allow:write,capture", "C:\\dos"]}}})
        copilot = server_config(exe, client="copilot", ui="visible")
        self.assertEqual(copilot, {"mcpServers": {"dui": {"type": "stdio", "command": exe,
                                                          "args": ["-mcp", "-mcp-ui:visible"]}}})
        claude = server_config(exe, name="dos", client="claude", allow="write")
        self.assertEqual(claude, {"mcpServers": {"dos": {"command": exe, "args": ["-mcp", "-mcp-allow:write"]}}})


if __name__ == "__main__":
    unittest.main()
