#!/usr/bin/env python3
# This file is part of libdesktop, a platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Drives any libdesktop application's agent session, as libdesktop_add_agent_test registers it: the handshake, the
generic tools a session that may read and capture is offered, its diagnostics, the window made out of sight and listed
with its views, its controls read from its snapshot, a screenshot saved and decoded at the window's size, its log read,
and the end of input ending the session with exit code 0.

    agent_smoke.py [--arg=ARG ...] [--screenshot PATH] <program>
"""

import argparse
import os
import sys
import tempfile

# The client is imported from beside this file, and leaves no cache there.
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mcp_client import McpError, Session, ToolError, text_of  # noqa: E402
from test_agent_session import decode_png  # noqa: E402

# What every session that may read and capture offers, whatever the application adds.
GENERIC_TOOLS = {"status", "diagnostics", "help", "list_windows", "snapshot", "wait_until_idle", "screenshot",
                 "log_read", "job_wait", "job_cancel"}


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

                diagnosed = session.call("diagnostics", check=True)
                check(bool(text_of(diagnosed).strip()), "diagnostics says what the application and the system are")
                session.call("wait_until_idle", {"timeout_ms": 30000}, timeout=options.timeout + 30)
                # A session started without its window makes it when a tool first needs one, as list_windows does.
                windows = session.call("list_windows", check=True).get("structuredContent", {}).get("windows", [])
                main_window = windows[0] if windows else {}
                check(main_window.get("width", 0) > 0 and len(main_window.get("views", [])) > 0,
                      f"list_windows names the window and the views it shows ({main_window})")
                status = session.call("status", check=True).get("structuredContent", {})
                check(status.get("windows", 0) >= 1, f"status counts the window, made out of sight ({status})")
                nodes = session.call("snapshot", check=True).get("structuredContent", {}).get("nodes", [])
                check(len(nodes) > 0, f"its snapshot lists its controls ({len(nodes)})")

                shot = session.screenshot(picture)
                size = decode_png(picture)
                check(size == (shot.get("width"), shot.get("height")) and
                      size == (main_window.get("width"), main_window.get("height")) and min(size) >= 100,
                      f"a screenshot decodes at the window's size ({size[0]}x{size[1]})")

                logged = session.call("log_read", {"lines": 40}, check=True)
                check(bool(text_of(logged).strip()), "its log is read")

                code = session.close()
                check(code == 0, f"the end of input ends the session (exit code {code})")
        except (McpError, ToolError, ValueError, OSError) as e:
            check(False, f"the session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())