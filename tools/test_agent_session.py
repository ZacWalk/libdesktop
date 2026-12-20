#!/usr/bin/env python3
# This file is part of libdesktop, a platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Drives examples/hello's agent session end to end through mcp_client, as an agent does: the handshake, the generic
tools a session that may write and capture is offered, the window listed with its view, its controls read from the
snapshot and worked through the same events as a person's input - the button pressed, the check toggled, a name typed
and one set - a screenshot answered and one saved by the application, replaced only with overwrite, the window resized,
a command that does not exist refused, and the end of input ending the session. The window is out of sight: cloaked on
Windows, SDL's offscreen driver on Linux and its dummy one on macOS. CTest runs it with the program's path; give the
path to run it by hand."""

import os
import struct
import sys
import tempfile
import zlib

# The client is imported from beside this file, and leaves no cache there.
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mcp_client import McpError, Session, ToolError, text_of  # noqa: E402

# hello's controls, by their ids in its view (examples/hello/hello.c).
COUNT, GREETING, NAME, PRESS, DETAILS, MORE = 7, 8, 9, 10, 11, 12
STATE_CHECKED = 0x0010


def decode_png(path):
    """The width and height of a PNG file whose pixels inflate to as many bytes as its rows hold, or an error."""
    with open(path, "rb") as f:
        data = f.read()
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("not a PNG")
    width = height = depth = colour = 0
    compressed = b""
    at = 8
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        (crc,) = struct.unpack(">I", data[at + 8 + length:at + 12 + length])
        if zlib.crc32(kind + body) & 0xFFFFFFFF != crc:
            raise ValueError(f"the {kind!r} chunk's CRC is wrong")
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
        elif kind == b"IDAT":
            compressed += body
        elif kind == b"IEND":
            break
        at += 12 + length
    channels = {0: 1, 2: 3, 4: 2, 6: 4}.get(colour)
    if depth != 8 or not channels:
        raise ValueError(f"an unexpected format: depth {depth}, colour type {colour}")
    pixels = zlib.decompress(compressed)
    if len(pixels) != height * (1 + width * channels):
        raise ValueError(f"{len(pixels)} bytes for {width}x{height}")
    return width, height


def nodes(session):
    return session.call("snapshot", {"view": "hello"}, check=True)["structuredContent"]["nodes"]


def node(session, id_):
    return next((n for n in nodes(session) if n.get("id") == id_), None)


def says(n, words):
    return n is not None and (words in n.get("name", "") or words in n.get("text", ""))


def hello_session(session, root, check):
    check(bool(session.server.get("serverInfo", {}).get("name")), "initialize names the server")
    names = set(session.tools())
    generic = {"status", "diagnostics", "help", "list_windows", "snapshot", "act", "press", "set_text", "run_command",
               "keys", "type_text", "wait_until_idle", "screenshot", "log_read", "resize_window", "window_command"}
    check(generic <= names, f"the generic tools are offered ({sorted(names)})")

    session.call("wait_until_idle", {"timeout_ms": 30000}, timeout=60, check=True)
    windows = session.call("list_windows", check=True)["structuredContent"]["windows"]
    window = windows[0] if windows else {}
    check("hello" in window.get("views", []) and window.get("width", 0) > 0,
          f"list_windows names the window, made out of sight, and its view ({window})")

    count = node(session, COUNT)
    check(says(count, "pressed 0 times"), f"the snapshot reads the count ({count})")
    press = node(session, PRESS)
    check(press is not None and press.get("role") == "button", f"and lists the button ({press})")

    session.call("press", {"view": "hello", "id": PRESS}, check=True)
    count = node(session, COUNT)
    check(says(count, "pressed 1 times"), f"press presses the button as a user does ({count})")

    check(node(session, MORE) is None, "the details are hidden at first")
    session.call("act", {"view": "hello", "id": DETAILS, "action": "toggle"}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 30000}, timeout=60)
    details = node(session, DETAILS)
    check(details is not None and (details.get("state", 0) & STATE_CHECKED) != 0,
          f"act toggles the check ({details})")
    check(node(session, MORE) is not None, "which shows the details")

    session.call("act", {"view": "hello", "id": NAME, "action": "focus"}, check=True)
    session.call("type_text", {"text": "Ada"}, check=True)
    greeting = node(session, GREETING)
    check(says(greeting, "Hello, Ada!"), f"type_text types into the edit, which the greeting follows ({greeting})")
    session.call("set_text", {"view": "hello", "id": NAME, "text": "Grace"}, check=True)
    name = node(session, NAME)
    check(says(name, "Grace"), f"set_text sets the edit's text ({name})")

    picture = os.path.join(root, "hello.png")
    shot = session.screenshot(picture)
    size = decode_png(picture)
    check(size == (shot.get("width"), shot.get("height")) == (window.get("width"), window.get("height")),
          f"a screenshot answers a PNG that decodes at the window's size ({size}, {shot})")
    saved = os.path.join(root, "saved.png")
    session.call("screenshot", {"path": saved}, check=True)
    check(os.path.isfile(saved) and decode_png(saved) == size, "and the application saves one where a path says")
    again = session.call("screenshot", {"path": saved})
    check(again.get("isError") is True, f"a file already there is not replaced unasked ({text_of(again)[:80]})")
    session.call("screenshot", {"path": saved, "overwrite": True}, check=True)
    check(decode_png(saved) == size, "and is with overwrite")

    # Larger than the window opened, which is never less than the least it may be sized to - its least size in logical
    # units, as many pixels as the screen's scale makes them - so the size asked for is the size it takes at any scale.
    wanted = (window.get("width", 0) + 60, window.get("height", 0) + 40)
    session.call("resize_window", {"width": wanted[0], "height": wanted[1]}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 30000}, timeout=60)
    resized = session.call("list_windows", check=True)["structuredContent"]["windows"][0]
    check((resized.get("width"), resized.get("height")) == wanted,
          f"resize_window sizes the window to {wanted} ({resized})")

    refused = session.call("run_command", {"command": "nothing_by_this_name"})
    check(refused.get("isError") is True,
          f"a command that does not exist is the tool's error ({text_of(refused)[:80]})")
    logged = session.call("log_read", {"lines": 50}, check=True)
    check("hello" in text_of(logged), "the log has the application's lines")


def main(exe):
    failures = []
    checks = 0

    def check(condition, what):
        nonlocal checks
        checks += 1
        if not condition:
            failures.append(what)
            print(f"  FAIL  {what}")

    with tempfile.TemporaryDirectory(prefix="ld-agent-") as root:
        stderr_path = os.path.join(root, "stderr.txt")
        session = Session(exe, allow="write,capture", stderr_path=stderr_path, timeout=60)
        try:
            hello_session(session, root, check)
            check(not session.stray, f"nothing but the protocol on stdout ({session.stray[:3]})")
        except (McpError, ToolError, ValueError, KeyError, TypeError, IndexError) as e:
            failures.append(str(e))
            print(f"  FAIL  {e}")
        finally:
            code = session.close(timeout=30)
            check(code == 0, f"the end of input ends the session ({code})")

        if failures and os.path.isfile(stderr_path):
            with open(stderr_path, encoding="utf-8", errors="replace") as f:
                print("\n  The session's stderr, last lines:")
                for line in f.read().splitlines()[-30:]:
                    print(f"    {line}")

    print(f"Agent session: {checks} checks, {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: test_agent_session.py <path to the program>")
    sys.exit(main(sys.argv[1]))