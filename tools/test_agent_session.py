#!/usr/bin/env python3
# This file is part of libdesktop, a C++20 platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Drives agent sessions end to end through mcp_client, as an agent does. examples/hello's: the handshake, status, the
window's controls listed and worked - a check box pressed, a name typed, a tab chosen by ui_input's steps - a
screenshot saved and decoded, and the end of input ending the session. With --realtime, a shell that owns its loop
(tests/ui/agent_loop_app.cpp), whose tools are answered from the loop's pump_events while it steps: its steps counted,
a button and a key that pause it, keys named and typed as key presses, a key held while it steps and let go of as the
steps end, its content pressed, dragged and wheeled over, a screenshot, and its menu and context menu opened, read,
chosen from and cancelled. Each window is out of sight: offscreen on Windows, SDL's offscreen driver on Linux. CTest
runs it with the program's path; give the path to run it by hand."""

import os
import struct
import sys
import tempfile
import time
import zlib

# The client is imported from beside this file, and leaves no cache there.
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mcp_client import McpError, Session, ToolError, text_of  # noqa: E402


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


def controls(session):
    return session.call("ui_controls", check=True)["structuredContent"]["controls"]


def control(session, id_):
    listed = controls(session)
    return next((c for c in listed if c["id"] == id_), None), listed


def hello_session(session, root, check):
    """examples/hello: its controls listed and worked, a screenshot, and the session's generic tools."""
    check(session.server.get("serverInfo", {}).get("name") == "LibDesktop-Hello", "initialize names the server")
    names = set(session.tools())
    check({"status", "help", "ui_state", "ui_controls", "ui_act", "ui_input", "screenshot", "command_list",
           "wait_until_idle"} <= names, f"the generic tools are offered ({sorted(names)})")

    status = session.call("status", check=True)["structuredContent"]
    window = status.get("window", {})
    check(window.get("made") is True and window.get("width", 0) > 0, f"the window is made, out of sight ({window})")
    check(status.get("allow", {}).get("write") is True and not status.get("allow", {}).get("dev"),
          "the session may write and capture, and no more")

    name, listed = control(session, "window/edit/Name")
    check(name is not None and name.get("value") == "World",
          f"ui_controls names the box by the label beside it ({[c['id'] for c in listed]})")
    hidden, _ = control(session, "window/check/Show hidden files")
    check(hidden is not None and hidden.get("checked") is False, "and lists the check box, unchecked")
    check(any(c["id"] == "window/tab/Appearance" for c in listed), "and each tab of the tab view")

    pressed = session.call("ui_act", {"id": "window/check/Show hidden files"}, check=True)
    hidden, _ = control(session, "window/check/Show hidden files")
    check(hidden is not None and hidden.get("checked") is True,
          f"ui_act presses the check box as a user does ({text_of(pressed)[:80]})")

    session.call("ui_act", {"id": "window/edit/Name", "action": "type", "text": "Ada"}, check=True)
    name, _ = control(session, "window/edit/Name")
    check(name is not None and name.get("value") == "Ada", f"ui_act types into the box ({name})")

    session.call("ui_input", {"steps": "point control window/tab/Appearance\nclick"}, check=True)
    appearance, listed = control(session, "window/tab/Appearance")
    check(appearance is not None and appearance.get("checked") is True and
          any(c["kind"] == "choice" for c in listed), "ui_input's steps choose a tab, which shows its page")

    idle = session.call("wait_until_idle", {"timeout_s": 30}, timeout=60)["structuredContent"]
    check(idle.get("idle") is True, f"wait_until_idle settles ({idle})")

    picture = os.path.join(root, "hello.png")
    shot = session.screenshot(picture)
    width, height = decode_png(picture)
    check((width, height) == (shot.get("width"), shot.get("height")) and width >= 320 and height >= 240,
          f"a screenshot is saved as a PNG that decodes at the window's size ({width}x{height}, {shot})")

    saved = os.path.join(root, "saved.png")
    session.call("screenshot", {"path": saved, "image": False}, check=True)
    check(decode_png(saved) == (width, height), "and saved by the application where a path says")
    elsewhere = session.call("screenshot", {"target": "presentation"})
    check(elsewhere.get("isError") is True, "target presentation is an error where nothing shows on another screen")
    nowhere = session.call("ui_input", {"steps": "point presentation 0.5 0.5"})
    check(nowhere.get("isError") is True and "another screen" in text_of(nowhere),
          f"and so is pointing at it ({nowhere})")

    refused = session.call("command_run", {"command": "nothing_by_this_name"})
    check(refused.get("isError") is True, "a command there is not is the tool's error")


def realtime_session(session, root, check):
    """A shell that owns its loop: the session is answered from its pump while it steps."""
    check(session.server.get("serverInfo", {}).get("name") == "LibDesktop-Loop", "initialize names the server")

    def state():
        return session.call("ui_state", check=True)["structuredContent"]

    def steps_after(seconds):
        first = state()["steps"]
        time.sleep(seconds)
        return first, state()["steps"]

    window = session.call("status", check=True)["structuredContent"].get("window", {})
    check(window.get("made") is True, f"the window is made, out of sight ({window})")
    before, after = steps_after(0.4)
    check(after > before, f"the loop steps while the session's calls are answered from its pump ({before}, {after})")

    pause, listed = control(session, "window/button/Pause")
    check(pause is not None, f"ui_controls lists the loop's button ({[c['id'] for c in listed]})")
    session.call("ui_act", {"id": "window/button/Pause"}, check=True)
    before, after = steps_after(0.3)
    check(state().get("paused") is True and before == after, f"ui_act's press pauses it ({before}, {after})")

    session.call("ui_input", {"steps": "key space"}, check=True)
    before, after = steps_after(0.3)
    check(state().get("paused") is False and after > before, f"a key ui_input presses goes on ({before}, {after})")

    session.call("ui_input", {"steps": "key comma\nkey .\nkey shift+slash\nkey ?"}, check=True)
    keys = state().get("keys", "")
    check(keys.endswith("bc be 10s bfs 10s bfs"),
          f"a key is named, or is the character it types, with Shift pressed for ? as a keyboard presses it ({keys})")
    session.call("ui_input", {"steps": "press 'Ab,'"}, check=True)
    keys = state().get("keys", "")
    check(keys.endswith("10s 41s 42 bc"), f"press types each character as its key, Shift held where it needs it ({keys})")

    before = state().get("right_steps", 0)
    session.call("ui_input", {"steps": "hold right 0.5"}, check=True)
    held = state()
    check(not held.get("right_held") and held.get("right_steps", 0) - before >= 10,
          f"hold keeps a key down while the loop steps, then lets it go ({before}, {held})")
    before = held.get("right_steps", 0)
    session.call("ui_input", {"steps": "key-down right\nwait 0.3"}, check=True)
    held = state()
    check(not held.get("right_held") and held.get("right_steps", 0) - before >= 5,
          f"a key the steps leave held is let go of as they end ({before}, {held})")
    refused = session.call("ui_input", {"steps": "key-up right"})
    check(refused.get("isError") is True, "and a key not held cannot be let go of")

    content, listed = control(session, "window/content/content")
    check(content is not None, f"ui_controls lists the shell's content ({[c['id'] for c in listed]})")
    pointer = state()
    session.call("ui_act", {"id": "window/content/content"}, check=True)
    session.call("ui_act", {"id": "window/content/content", "action": "drag", "dx": 40}, check=True)
    session.call("ui_act", {"id": "window/content/content", "action": "wheel", "notches": 2}, check=True)
    after = state()
    check(after.get("presses", 0) - pointer.get("presses", 0) == 2 and
          after.get("dragged", 0) > pointer.get("dragged", 0) and
          after.get("wheel", 0) - pointer.get("wheel", 0) == 240,
          f"ui_act presses, drags and turns the wheel over it ({pointer}, {after})")

    diagnostics = session.call("diagnostics", check=True)["structuredContent"]
    counters = diagnostics.get("counters", {})
    painted = diagnostics.get("render", {}).get("ui", {}).get("paints", 0)
    check(counters.get("steps", 0) > 0 and painted > 0, f"diagnostics has its counters ({diagnostics})")

    picture = os.path.join(root, "loop.png")
    shot = session.screenshot(picture)
    check(decode_png(picture) == (shot.get("width"), shot.get("height")) and shot.get("width", 0) >= 300,
          f"a screenshot of its window decodes ({shot})")

    menus_session(session, state, check)


def menus_session(session, state, check):
    """The loop's menus, opened, read, chosen from and cancelled as on any system - on Linux, where SDL's offscreen
    driver has no popup windows, in the windows standing in for them."""
    def menu_rows():
        shown = state()
        levels = (shown.get("menu") or {}).get("levels", [])
        return shown.get("menu_open") is True, [row.get("text") for level in levels for row in level.get("rows", [])]

    names = {c["name"] for c in session.call("command_list", check=True)["structuredContent"]["commands"]}
    check({"game", "game_pause", "game_restart"} <= names, f"command_list names the menu and its rows ({names})")

    paused = state().get("paused")
    session.call("command_run", {"command": "game"}, check=True)
    is_open, rows = menu_rows()
    check(is_open and rows == ["Pause", "Restart"], f"command_run opens the menu, and ui_state reads it ({rows})")
    listed = [c["id"] for c in controls(session)]
    check({"menu/item/Pause", "menu/item/Restart"} <= set(listed), f"ui_controls lists its rows ({listed})")
    session.call("menu_respond", {"choose": "Pause"}, check=True)
    shown = state()
    check(shown.get("menu_open") is False and shown.get("paused") is (not paused),
          f"menu_respond chooses a row, which closes the menu and runs its command ({shown})")
    listed = {c["name"]: c for c in session.call("command_list", check=True)["structuredContent"]["commands"]}
    pause = listed.get("game_pause", {})
    check(pause.get("checked") is shown.get("paused"),
          f"command_list reads a command as its update brings it up to date ({pause})")

    if sys.platform != "darwin":
        title = next((c for c in controls(session) if c.get("kind") == "menu"), None)
        check(title is not None, "ui_controls lists the menu's title")
        if title:
            session.call("ui_act", {"id": title["id"]}, check=True)
            is_open, rows = menu_rows()
            check(is_open and rows == ["Pause", "Restart"], f"ui_act's press on the title opens it ({rows})")
            session.call("menu_respond", {"cancel": True}, check=True)
            shown = state()
            check(shown.get("menu_open") is False and shown.get("paused") is (not paused),
                  f"menu_respond cancels it, choosing nothing ({shown})")

    session.call("ui_input", {"steps": "point at 0.5 0.8\nright-click"}, check=True)
    is_open, rows = menu_rows()
    check(is_open and rows == ["Restart"], f"a right click opens the context menu ({rows})")
    shot = session.call("screenshot", {"max_size": 4096}, check=True)["structuredContent"]
    menus = [p for p in shot.get("popups") or [] if p.get("kind") == "menu"]
    window = shot.get("window") or {}
    check(len(menus) == 1 and window.get("width", 0) > 0 and shot.get("width", 0) >= window["width"],
          f"a screenshot draws the open menu where it shows, and says where it and the window are ({shot})")
    bare = session.call("screenshot", {"popups": False, "max_size": 4096}, check=True)["structuredContent"]
    check(not bare.get("popups") and bare.get("width") == window.get("width"),
          f"popups false leaves the menu out ({bare})")
    session.call("menu_respond", {"choose": "Restart"}, check=True)
    shown = state()
    check(shown.get("menu_open") is False and shown.get("restarts") == 1,
          f"whose row runs its command once the menu has closed ({shown})")

    coverage_session(session, state, check)


def coverage_session(session, state, check):
    """coverage counts a command that ran though it is gone now, and window brings a minimized window back."""
    session.call("command_run", {"command": "test_once"}, check=True)
    names = {c["name"] for c in session.call("command_list", check=True)["structuredContent"]["commands"]}
    check("test_once" not in names, f"a command gone once it has run is no longer listed ({names})")
    commands = session.call("coverage", check=True)["structuredContent"]["commands"]
    ran = {c["name"]: c["runs"] for c in commands["run"]}
    not_run = {c["name"] for c in commands["not_run"]}
    check(ran.get("test_once") == 1 and "test_once" not in not_run,
          f"coverage counts what ran though it is gone now ({ran})")
    check(commands["exercised"] <= commands["total"], f"and among the commands it counts ({commands})")

    session.call("command_run", {"command": "test_minimize"}, check=True)
    minimized = state().get("minimized")
    check(minimized is True or sys.platform != "win32", f"the loop's window is minimized ({minimized})")
    window = session.call("window", check=True)["structuredContent"]
    shown = state()
    check(shown.get("minimized") is False and window.get("width", 0) >= 300 and window.get("height", 0) >= 200,
          f"window brings a minimized window back to be seen ({window}, {shown})")


def main(exe, realtime):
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
            (realtime_session if realtime else hello_session)(session, root, check)
            check(not session.stray, f"nothing but the protocol on stdout ({session.stray[:3]})")
        except (McpError, ToolError, ValueError, KeyError, TypeError) as e:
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
    arguments = [a for a in sys.argv[1:] if a != "--realtime"]
    if len(arguments) != 1:
        sys.exit("usage: test_agent_session.py [--realtime] <path to the program>")
    sys.exit(main(arguments[0], "--realtime" in sys.argv[1:]))