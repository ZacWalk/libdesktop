#!/usr/bin/env python3
# This file is part of libdesktop, a C++20 platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Drives any libdesktop application's agent session, as libdesktop_add_agent_test registers it: the handshake, the
generic tools offered, the window made out of sight and its controls listed, its commands named, a screenshot saved and
decoded at the window's size, the renderer's counters, and the end of input ending the session with exit code 0.

    agent_smoke.py [--arg=ARG ...] [--screenshot PATH] <program>
"""

import argparse
import os
import sys
import tempfile

# The client is imported from beside this file, and leaves no cache there.
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mcp_client import McpError, Session, ToolError  # noqa: E402
from test_agent_session import decode_png  # noqa: E402

GENERIC_TOOLS = {"status", "help", "wait_until_idle", "diagnostics", "log_read", "ui_state", "ui_controls",
                 "command_list", "screenshot"}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("program", help="the application")
    parser.add_argument("--arg", action="append", default=[], help="an argument for the application, after -mcp")
    parser.add_argument("--screenshot", help="where to keep the screenshot; a temporary file otherwise")
    parser.add_argument("--timeout", type=float, default=60.0, help="how long each call may take, in seconds")
    options = parser.parse_args(argv)
    failures = []

    def check(ok, what):
        print(("PASS  " if ok else "FAIL  ") + what, flush=True)
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as root:
        picture = os.path.abspath(options.screenshot) if options.screenshot else os.path.join(root, "agent.png")
        try:
            with Session(options.program, args=options.arg, allow="capture", timeout=options.timeout) as session:
                name = session.server.get("serverInfo", {}).get("name", "")
                check(bool(name), f"initialize names the server ({name})")
                missing = GENERIC_TOOLS - set(session.tools())
                check(not missing, f"the generic tools are offered{f' (missing {sorted(missing)})' if missing else ''}")

                session.call("ui_state", check=True)
                session.call("wait_until_idle", {"timeout_s": 30}, timeout=options.timeout + 30)
                controls = session.call("ui_controls", check=True)["structuredContent"].get("controls", [])
                check(len(controls) > 0, f"the window, made out of sight, lists its controls ({len(controls)})")
                commands = session.call("command_list", check=True)["structuredContent"].get("commands", [])
                check(isinstance(commands, list), f"its commands are named ({len(commands)})")

                shot = session.screenshot(picture)
                size = decode_png(picture)
                check(size == (shot.get("width"), shot.get("height")) and min(size) >= 100,
                      f"a screenshot decodes at the window's size ({size[0]}x{size[1]})")

                render = session.call("diagnostics", check=True)["structuredContent"].get("render", {})
                paints = render.get("ui", {}).get("paints", 0)
                check(paints > 0, f"diagnostics counts the window's paints ({paints}, {render.get('renderer')})")

                code = session.close()
                check(code == 0, f"the end of input ends the session (exit code {code})")
        except (McpError, ToolError, ValueError, OSError) as e:
            check(False, f"the session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
