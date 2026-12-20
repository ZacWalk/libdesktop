#!/usr/bin/env python3
# This file is part of libdesktop, a platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""A Model Context Protocol client for the agent mode of libdesktop's applications (docs/mcp.md), with nothing but
the standard library: it starts an application with -mcp, makes the handshake, calls its tools and saves the pictures
they answer with - a PNG compressed again, its pixels the same (optimize_png) - as a module a test imports, or from the
command line:

    python mcp_client.py --exe build/release/libdesktop_hello.exe --size 640x480 --call screenshot path=hello.png
    python mcp_client.py --repack screenshot.png

    from mcp_client import Session
    with Session("build/release/libdesktop_hello.exe", allow="write,capture") as session:
        print(session.call("status")["structuredContent"])
        session.screenshot("hello.png")
"""

import argparse
import base64
import collections
import itertools
import json
import os
import queue
import struct
import subprocess
import sys
import threading
import time
import zlib

PROTOCOL_VERSION = "2025-11-25"
DEFAULT_TIMEOUT = 120.0
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


class McpError(Exception):
    """A call the session could not answer: a protocol error, no answer in time, or the session gone. The last lines
    the application wrote to stderr are in stderr_tail."""

    def __init__(self, message, stderr_tail=()):
        super().__init__(message)
        self.stderr_tail = list(stderr_tail)

    def __str__(self):
        text = super().__str__()
        if self.stderr_tail:
            text += "\nThe application's stderr, last lines:\n  " + "\n  ".join(self.stderr_tail[-20:])
        return text


class ToolError(Exception):
    """A tool's own error - isError in its result - raised where the call asked for check=True."""

    def __init__(self, name, result):
        super().__init__(f"{name}: {text_of(result)}")
        self.result = result


def text_of(result):
    """The text a tool answered with."""
    return "\n".join(c.get("text", "") for c in (result or {}).get("content", []) if c.get("type") == "text")


def images_of(result):
    """The pictures a tool answered with: each one's MIME type and bytes."""
    return [(c.get("mimeType", ""), base64.b64decode(c.get("data", "")))
            for c in (result or {}).get("content", []) if c.get("type") == "image"]


def typed_arguments(schema, pairs):
    """name=value pairs as a tool's arguments, each value read as the input schema types it - a number, true or false,
    a list split at commas, an object as JSON, or text - as -tool: reads them. A pair that is a JSON object is all
    the arguments at once."""
    properties = (schema or {}).get("properties", {})
    arguments = {}
    for pair in pairs:
        if pair.startswith("{"):
            arguments.update(json.loads(pair))
            continue
        name, equals, value = pair.partition("=")
        if not equals or not name:
            raise ValueError(f"{pair} is not name=value")
        kind = properties.get(name, {}).get("type")
        if kind == "integer":
            arguments[name] = int(value)
        elif kind == "number":
            arguments[name] = float(value)
        elif kind == "boolean":
            if value.lower() not in ("true", "false", "1", "0", "yes", "no"):
                raise ValueError(f"{name} is true or false, not {value}")
            arguments[name] = value.lower() in ("true", "1", "yes")
        elif kind == "array":
            arguments[name] = [part for part in value.split(",") if part]
        elif kind == "object":
            arguments[name] = json.loads(value)
        else:
            arguments[name] = value
    return arguments


###################################################################################################
# PNG compression
###################################################################################################

def png_chunks(data):
    """A PNG file's chunks, each its type and body, every CRC checked."""
    if not data.startswith(PNG_SIGNATURE):
        raise ValueError("not a PNG")
    chunks = []
    at = len(PNG_SIGNATURE)
    while at + 12 <= len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        if len(body) != length or at + 12 + length > len(data):
            raise ValueError(f"the {kind!r} chunk is cut short")
        (crc,) = struct.unpack(">I", data[at + 8 + length:at + 12 + length])
        if zlib.crc32(kind + body) & 0xFFFFFFFF != crc:
            raise ValueError(f"the {kind!r} chunk's CRC is wrong")
        chunks.append((kind, body))
        at += 12 + length
        if kind == b"IEND":
            break
    return chunks


def png_chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)


class _Lanes:
    """A row of bytes as one integer, a byte to each 16-bit lane, so arithmetic on the whole row at once works on
    every byte apart - Python's integers doing in C what a loop over the bytes would do slowly."""

    def __init__(self, n):
        self.n = n
        self.ones = int.from_bytes(b"\x01\x00" * n, "little")
        self.ff = self.ones * 0xFF
        self.fff = self.ones * 0xFFF
        self.all = self.ones * 0xFFFF
        self.c256 = self.ones << 8
        self.c512 = self.ones << 9
        self.c1024 = self.ones << 10
        self.c4096 = self.ones << 12

    def pack(self, row):
        spread = bytearray(2 * self.n)
        spread[0::2] = row
        return int.from_bytes(spread, "little")

    def unpack(self, lanes):
        return lanes.to_bytes(2 * self.n, "little")[0::2]

    def minus(self, x, y):
        return (x + self.c256 - y) & self.ff

    def plus(self, x, y):
        return (x + y) & self.ff

    def mask(self, bits):
        return bits * 0xFFFF

    def abs_diff(self, x, y):
        """|x - y| for lanes of bytes."""
        d = x + self.c256 - y
        m = self.mask((d >> 8) & self.ones)
        above = (d + self.c4096 - self.c256) & self.fff & m
        below = (self.c256 + self.c4096 - d) & self.fff & (self.all ^ m)
        return above | below

    def ge(self, x, y):
        """1 in each lane where x >= y, for lanes up to 1023."""
        return ((x + self.c1024 - y) >> 10) & self.ones

    def paeth(self, a, b, c):
        """The Paeth predictor of each lane: a, b or c, whichever is nearest a + b - c, in that order of preference."""
        pa = self.abs_diff(b, c)
        pb = self.abs_diff(a, c)
        e = a + b + self.c512 - (c << 1)
        m = self.mask((e >> 9) & self.ones)
        pc = ((e + self.c4096 - self.c512) & self.fff & m) | ((self.c512 + self.c4096 - e) & self.fff & (self.all ^ m))
        choose_a = self.ge(pb, pa) & self.ge(pc, pa)
        choose_b = (self.ones ^ choose_a) & self.ge(pc, pb)
        choose_c = self.ones ^ choose_a ^ choose_b
        return (a & self.mask(choose_a)) | (b & self.mask(choose_b)) | (c & self.mask(choose_c))

    def cost(self, filtered):
        """How well a filtered row may compress: the sum of its bytes as distances from zero, either way round."""
        m = self.mask((filtered >> 7) & self.ones)
        return sum(self.unpack((filtered & (self.all ^ m)) | ((self.c256 - filtered) & m)))


def _unfilter(data, height, row_bytes, bpp):
    """A PNG's rows as its filters made them, undone: the pixels' bytes alone."""
    if len(data) != height * (row_bytes + 1):
        raise ValueError(f"{len(data)} bytes are not {height} rows of {row_bytes}")
    lanes = _Lanes(row_bytes)
    out = bytearray(height * row_bytes)
    prior = bytes(row_bytes)
    at = 0
    for y in range(height):
        kind = data[at]
        line = data[at + 1:at + 1 + row_bytes]
        at += 1 + row_bytes
        if kind == 0:
            row = bytes(line)
        elif kind == 1:
            row = bytearray(row_bytes)
            for k in range(bpp):
                row[k::bpp] = bytes(map((255).__and__, itertools.accumulate(line[k::bpp])))
        elif kind == 2:
            row = lanes.unpack(lanes.plus(lanes.pack(line), lanes.pack(prior)))
        elif kind == 3:
            row = bytearray(line)
            for i in range(row_bytes):
                row[i] = (row[i] + (((row[i - bpp] if i >= bpp else 0) + prior[i]) >> 1)) & 255
        elif kind == 4:
            row = bytearray(line)
            for i in range(min(bpp, row_bytes)):
                row[i] = (row[i] + prior[i]) & 255
            for i in range(bpp, row_bytes):
                a = row[i - bpp]
                b = prior[i]
                c = prior[i - bpp]
                pa = abs(b - c)
                pb = abs(a - c)
                pc = abs(a + b - c - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        else:
            raise ValueError(f"row {y} has filter {kind}, which PNG has not")
        out[y * row_bytes:(y + 1) * row_bytes] = row
        prior = row
    return bytes(out)


def _filter(pixels, height, row_bytes, bpp):
    """The rows filtered each as suits it best - by the filter whose bytes lie nearest zero, as libpng chooses."""
    lanes = _Lanes(row_bytes)
    out = bytearray()
    shift = bytes(bpp)
    prior = lanes.pack(bytes(row_bytes))
    prior_left = prior
    for y in range(height):
        row = pixels[y * row_bytes:(y + 1) * row_bytes]
        x = lanes.pack(row)
        left = lanes.pack(shift + row[:-bpp]) if row_bytes > bpp else lanes.pack(bytes(row_bytes))
        candidates = (
            x,
            lanes.minus(x, left),
            lanes.minus(x, prior),
            lanes.minus(x, ((left + prior) >> 1) & lanes.ff),
            lanes.minus(x, lanes.paeth(left, prior, prior_left)),
        )
        best = min(range(5), key=lambda k: lanes.cost(candidates[k]))
        out.append(best)
        out += row if best == 0 else lanes.unpack(candidates[best])
        prior, prior_left = x, left
    return bytes(out)


# The chunks whose meaning is the same whether or not the pixels carry alpha.
_ALPHA_FREE_CHUNKS = {b"IHDR", b"IDAT", b"IEND", b"gAMA", b"cHRM", b"sRGB", b"iCCP", b"pHYs", b"bKGD", b"tEXt", b"zTXt",
                      b"iTXt", b"tIME"}


def _drop_opaque_alpha(pixels, width, height, channels):
    """The pixels without their alpha, where every one of them is opaque and so says nothing; None where any is not."""
    if pixels[channels - 1::channels] != b"\xff" * (width * height):
        return None
    kept = channels - 1
    out = bytearray(width * height * kept)
    for k in range(kept):
        out[k::kept] = pixels[k::channels]
    return bytes(out)


def optimize_png(data):
    """The same picture in fewer bytes, where they can be found: an alpha channel that leaves every pixel opaque
    dropped, and its rows left as they are or filtered each as suits it, whichever deflates smaller at zlib's best
    level - every pixel's colour as it was, and every chunk but the pixels' kept. An interlaced PNG, or one that
    comes out no smaller, is answered as it came."""
    chunks = png_chunks(data)
    header = next((body for kind, body in chunks if kind == b"IHDR"), None)
    if not header or len(header) < 13:
        raise ValueError("the PNG has no header")
    width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", header[:13])
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(colour)
    if not channels or interlace != 0 or width == 0 or height == 0:
        return data

    bits = channels * depth
    row_bytes = (width * bits + 7) // 8
    bpp = max(1, bits // 8)
    pixels = _unfilter(zlib.decompress(b"".join(body for kind, body in chunks if kind == b"IDAT")), height,
                       row_bytes, bpp)

    # A window's picture is opaque, though a writer may give it alpha all the same.
    if depth == 8 and colour in (4, 6) and all(kind in _ALPHA_FREE_CHUNKS for kind, _ in chunks):
        opaque = _drop_opaque_alpha(pixels, width, height, channels)
        if opaque is not None:
            pixels = opaque
            channels -= 1
            colour = 2 if colour == 6 else 0
            header = header[:9] + bytes([colour]) + header[10:]
            bpp = channels
            row_bytes = width * channels

    # Flat areas - most of a window - can deflate best unfiltered; a palette or less than a byte a pixel always does,
    # as the PNG specification advises.
    candidates = [b"".join(b"\x00" + pixels[y * row_bytes:(y + 1) * row_bytes] for y in range(height))]
    if colour != 3 and depth >= 8:
        candidates.append(_filter(pixels, height, row_bytes, bpp))

    def deflate(rows):
        compressor = zlib.compressobj(9, zlib.DEFLATED, 15, 9)
        return compressor.compress(rows) + compressor.flush()

    idat = min((deflate(rows) for rows in candidates), key=len)

    out = bytearray(PNG_SIGNATURE)
    wrote_pixels = False
    for kind, body in chunks:
        if kind == b"IDAT":
            if not wrote_pixels:
                out += png_chunk(b"IDAT", idat)
                wrote_pixels = True
            continue
        out += png_chunk(kind, header if kind == b"IHDR" else body)
    return bytes(out) if len(out) < len(data) else data


class Session:
    """One application serving its tools over its pipes. Every call waits for its answer, up to a timeout; the end of
    the session closes the application's input, which ends it, and kills it only where it does not end in time."""

    def __init__(self, exe, args=(), allow=None, ui=None, env=None, cwd=None, stderr_path=None,
                 timeout=DEFAULT_TIMEOUT, on_progress=None):
        command = [exe, "-mcp"]
        if ui:
            command.append(f"-mcp-ui:{ui}")
        if allow:
            command.append(f"-mcp-allow:{allow}")
        command += list(args)

        environment = dict(os.environ)
        environment.update(env or {})
        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if sys.platform == "win32" else 0

        self.timeout = timeout
        self.on_progress = on_progress
        self.stray = []
        self.progress = []
        self._messages = queue.Queue()
        self._stderr_tail = collections.deque(maxlen=400)
        self._stderr_file = open(stderr_path, "w", encoding="utf-8", errors="replace") if stderr_path else None
        self._next_id = 1
        self._tools = None
        self._closed = False
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, env=environment, cwd=cwd, creationflags=flags)
        threading.Thread(target=self._read_stdout, daemon=True).start()
        threading.Thread(target=self._read_stderr, daemon=True).start()

        try:
            self.server = self.request("initialize", {
                "protocolVersion": PROTOCOL_VERSION,
                "capabilities": {},
                "clientInfo": {"name": "libdesktop mcp_client", "version": "1"},
            })
            self.notify("notifications/initialized")
        except Exception:
            self.close(timeout=5)
            raise

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def _read_stdout(self):
        for raw in self.process.stdout:
            line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
            if not line:
                continue
            try:
                self._messages.put(json.loads(line))
            except json.JSONDecodeError:
                # Nothing but the protocol may reach stdout; what does is kept to say so.
                self.stray.append(line)
        self._messages.put(None)

    def _read_stderr(self):
        for raw in self.process.stderr:
            line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
            self._stderr_tail.append(line)
            if self._stderr_file:
                self._stderr_file.write(line + "\n")
                self._stderr_file.flush()

    def stderr_tail(self, lines=40):
        """The last lines the application wrote to stderr."""
        return list(self._stderr_tail)[-lines:]

    def _send(self, message):
        if self._closed:
            raise McpError("The session has ended", self.stderr_tail())
        try:
            self.process.stdin.write((json.dumps(message) + "\n").encode("utf-8"))
            self.process.stdin.flush()
        except OSError as e:
            raise McpError(f"The application stopped reading: {e}", self.stderr_tail()) from e

    def notify(self, method, params=None):
        self._send({"jsonrpc": "2.0", "method": method, "params": params or {}})

    def request(self, method, params=None, timeout=None):
        """Sends a request and answers with its result; raises McpError for its error, or where none comes in time."""
        request_id = self._next_id
        self._next_id += 1
        self._send({"jsonrpc": "2.0", "id": request_id, "method": method, "params": params or {}})
        deadline = time.monotonic() + (timeout or self.timeout)

        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise McpError(f"{method}: no answer in {timeout or self.timeout:.0f} s", self.stderr_tail())
            try:
                message = self._messages.get(timeout=min(remaining, 1.0))
            except queue.Empty:
                if self.process.poll() is not None and self._messages.empty():
                    raise McpError(f"{method}: the application ended with code {self.process.returncode}",
                                   self.stderr_tail()) from None
                continue
            if message is None:
                self._messages.put(None)
                raise McpError(f"{method}: the session ended without answering", self.stderr_tail())
            if message.get("method") == "notifications/progress":
                self.progress.append(message.get("params", {}))
                if self.on_progress:
                    self.on_progress(message.get("params", {}))
                continue
            if message.get("id") != request_id:
                continue
            if "error" in message:
                error = message["error"]
                raise McpError(f"{method}: {error.get('message', error)}", self.stderr_tail())
            return message.get("result", {})

    def tools(self):
        """The tools the session offers, by name."""
        if self._tools is None:
            listed = self.request("tools/list").get("tools", [])
            self._tools = {t["name"]: t for t in listed}
        return self._tools

    def call(self, name, arguments=None, timeout=None, check=False):
        """Calls a tool and answers with its result: content - text and images - structuredContent where it has
        structure, and isError for the tool's own error, which check=True raises as ToolError."""
        params = {"name": name, "arguments": arguments or {}, "_meta": {"progressToken": f"{name}-{self._next_id}"}}
        result = self.request("tools/call", params, timeout)
        if check and result.get("isError"):
            raise ToolError(name, result)
        return result

    def call_pairs(self, name, pairs, timeout=None, check=False):
        """Calls a tool with name=value pairs, typed by its input schema."""
        schema = self.tools().get(name, {}).get("inputSchema", {})
        return self.call(name, typed_arguments(schema, pairs), timeout, check)

    def save_images(self, result, path, optimize=True):
        """Writes the pictures a result holds: the first to path, the rest beside it numbered, a PNG compressed again
        unless optimize is false (optimize_png). The paths written."""
        written = []
        root, extension = os.path.splitext(path)
        for i, (mime_type, data) in enumerate(images_of(result)):
            target = path if i == 0 else f"{root}-{i + 1}{extension}"
            if optimize and mime_type == "image/png":
                data = optimize_png(data)
            with open(target, "wb") as f:
                f.write(data)
            written.append(target)
        return written

    def screenshot(self, path, timeout=None, optimize=True, window=None):
        """Takes a screenshot of a window - the main one, or the one list_windows numbers window - and saves the PNG it
        answers with to path, here rather than where the application runs, compressed again unless optimize is false.
        Needs -mcp-allow:capture. Answers with the picture's width and height, which the tool says."""
        arguments = {} if window is None else {"window": window}
        result = self.call("screenshot", arguments, timeout=timeout, check=True)
        if not self.save_images(result, path, optimize):
            raise ToolError("screenshot", result)
        width, _, height = text_of(result).strip().partition("x")
        try:
            return {"width": int(width), "height": int(height)}
        except ValueError:
            return {}

    def close(self, timeout=30):
        """Ends the session: its input closed, which ends the application; killed where it does not end in time. The
        application's exit code."""
        if not self._closed:
            self._closed = True
            try:
                self.process.stdin.close()
            except OSError:
                pass
        try:
            code = self.process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.process.kill()
            code = self.process.wait(timeout=10)
        if self._stderr_file:
            self._stderr_file.close()
            self._stderr_file = None
        return code


def server_config(exe, name=None, client="copilot", allow=None, ui=None, args=()):
    """A JSON snippet registering this application as a stdio MCP server for VS Code (.vscode/mcp.json under
    'servers'), Copilot CLI (~/.copilot/mcp-config.json under 'mcpServers'), or Claude Desktop / Cursor."""
    resolved = os.path.abspath(exe)
    server_name = name or os.path.splitext(os.path.basename(resolved))[0].lower()
    argv = ["-mcp"]
    if ui:
        argv.append(f"-mcp-ui:{ui}")
    if allow:
        argv.append(f"-mcp-allow:{allow}")
    argv += list(args)
    if client == "vscode":
        return {"servers": {server_name: {"type": "stdio", "command": resolved, "args": argv}}}
    if client == "claude":
        return {"mcpServers": {server_name: {"command": resolved, "args": argv}}}
    return {"mcpServers": {server_name: {"type": "stdio", "command": resolved, "args": argv}}}


def repack(paths):
    """Compresses PNG files again in place, as a screenshot is when it is saved."""
    for path in paths:
        with open(path, "rb") as f:
            before = f.read()
        started = time.monotonic()
        after = optimize_png(before)
        if len(after) < len(before):
            with open(path, "wb") as f:
                f.write(after)
        print(f"{path}: {len(before):,} bytes, now {len(after):,}, in {time.monotonic() - started:.1f} s")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Starts an application with -mcp and calls its tools: each --call names a tool and its "
                    "name=value arguments, typed by the tool's schema, or one JSON object of them. A screenshot's "
                    "path=<file>.png is saved here from the picture the call answers with, at the window's size and "
                    "compressed again; other pictures a call answers with are saved where --save says. --repack "
                    "compresses PNG files again, without an application.")
    parser.add_argument("--exe", help="the application")
    parser.add_argument("--args", nargs="*", default=[], help="more of its command line")
    parser.add_argument("--allow", help="-mcp-allow's tiers: write,capture,network,dev,launch; where none is given, "
                                        "write is added for --size and for a screenshot the application saves, and "
                                        "capture for a screenshot")
    parser.add_argument("--ui", choices=["none", "offscreen", "visible"], help="-mcp-ui: where its window is")
    parser.add_argument("--size", help="the window's client area first, WIDTHxHEIGHT")
    parser.add_argument("--call", nargs="+", action="append", default=[], metavar="TOOL [NAME=VALUE ...]",
                        help="a tool to call, in order")
    parser.add_argument("--save", help="where to save the pictures the calls answer with")
    parser.add_argument("--no-optimize", action="store_true", help="save PNGs as the application encoded them")
    parser.add_argument("--repack", nargs="+", metavar="PNG", help="compress these PNG files again, in place")
    parser.add_argument("--config", choices=["copilot", "vscode", "claude"],
                        help="print a JSON snippet registering --exe as an MCP server, without starting it")
    parser.add_argument("--name", help="server name for --config; the executable's stem by default")
    parser.add_argument("--list", action="store_true", help="list the tools the session offers")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT, help="seconds each call may take")
    parser.add_argument("--stderr", help="a file to keep what the application writes to stderr")
    parser.add_argument("--env", action="append", default=[], metavar="NAME=VALUE", help="set in its environment")
    options = parser.parse_args(argv)

    if options.repack:
        return repack(options.repack)
    if not options.exe:
        parser.error("--exe names the application, unless --repack is given")
    if options.config:
        print(json.dumps(server_config(options.exe, name=options.name, client=options.config, allow=options.allow,
                                       ui=options.ui, args=options.args), indent=2))
        return 0

    allow = options.allow
    if allow is None:
        # What the calls asked for needs: resizing the window acts on it, a screenshot captures it, and one the
        # application saves - another type than the PNG saved here - writes a file.
        shots = [c for c in options.call if c[0] == "screenshot"]
        saves = any(p.startswith("path=") and not p.lower().endswith(".png") for c in shots for p in c[1:])
        wanted = (["write"] if options.size or saves else []) + (["capture"] if shots else [])
        allow = ",".join(wanted) or None
    env = dict(e.split("=", 1) for e in options.env if "=" in e)
    optimize = not options.no_optimize

    failed = False
    with Session(options.exe, options.args, allow=allow, ui=options.ui, env=env, stderr_path=options.stderr,
                 timeout=options.timeout) as session:
        if options.list:
            for name, tool in sorted(session.tools().items()):
                print(f"{name}: {tool.get('description', '')}")

        if options.size:
            width, _, height = options.size.lower().partition("x")
            session.call("resize_window", {"width": int(width), "height": int(height)}, check=True)

        for call in options.call:
            name, pairs = call[0], call[1:]
            saved = None
            if name == "screenshot":
                # A PNG is saved here, from the picture the call answers with when it names no path, so the
                # application's own path rules and tiers do not come into it; another type is the application's to save.
                path = next((p[5:] for p in pairs if p.startswith("path=")), None)
                if path and path.lower().endswith(".png"):
                    saved = path
                    pairs = [p for p in pairs if not p.startswith("path=")]
                elif path:
                    pairs = [f"path={os.path.abspath(path)}" if p.startswith("path=") else p for p in pairs]
            result = session.call_pairs(name, pairs)
            failed = failed or bool(result.get("isError"))
            if "structuredContent" in result:
                print(json.dumps(result["structuredContent"], indent=2))
            else:
                print(text_of(result))
            if saved and not result.get("isError"):
                session.save_images(result, saved, optimize)
                print(f"saved {saved}", file=sys.stderr)
            elif options.save and images_of(result):
                for written in session.save_images(result, options.save, optimize):
                    print(f"saved {written}", file=sys.stderr)

    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (McpError, ToolError, ValueError, OSError) as e:
        print(e, file=sys.stderr)
        sys.exit(2)
