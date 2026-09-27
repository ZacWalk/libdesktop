#!/usr/bin/env python3
# This file is part of libdesktop, a platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Presses every control of any libdesktop application through its agent session, drawn out of sight
(docs/mcp.md#sweeping-an-application). In each state it is given - the window as it starts, or as a states file's
tool calls leave it - it pictures the window, reads its snapshot, and, with --write, presses each control a person
could: every enabled button, link, tab, menu row, check and choice the snapshot lists. After each it checks that the
process lives, that no tool failed, that the log shows no new error and that the window settles, and pictures what the
press opened - a dialog, a menu, a page - before it starts the state again. It ends with what it found, in report.json
and report.md beside the pictures.

    agent_sweep.py [--arg=ARG ...] [--out DIR] [--states FILE] [--write] [--clipboard] <program>

A states file is JSON: a list of {"name": ..., "steps": [{"tool": ..., "arguments": {...}}, ...]}, each state entered
from a fresh session. Without --write nothing is pressed: give it data it may change. A control named for the
clipboard - cut, copy, paste - is pressed only with --clipboard, as it changes the user's clipboard.
"""

import argparse
import json
import os
import re
import shutil
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mcp_client import McpError, Session, text_of  # noqa: E402

# Log lines that report a fault.
ERROR_LINE = re.compile(r"\b(error|exception|assert(ion)?|failed|fault|crash(ed)?)\b", re.IGNORECASE)
# Log lines that name no fault of the application's: a session that cannot open the clipboard, which another program
# holds or the session's desktop does not reach.
BENIGN_LINES = [r"OleGetClipboard failed", r"OpenClipboard"]
CLIPBOARD_NAME = re.compile(r"\b(cut|copy|paste)\b", re.IGNORECASE)
# What a person presses.
PRESSED = {"button", "toggle_button", "split_button", "menu_button", "link", "tab", "menu_item", "check_box", "radio",
           "switch", "list_item", "tree_item"}
STATE_DISABLED = 0x0001
CAN_SELECT = 0x0020


def slug(text, limit=60):
    return re.sub(r"[^A-Za-z0-9]+", "-", text).strip("-")[:limit] or "x"


class Sweep:
    def __init__(self, options):
        self.options = options
        self.session = None
        self.findings = []
        self.pictures = []
        self.pressed = []
        self.state = {"name": "start", "steps": []}
        self.log_seen = 0

    # ---- The session ----------------------------------------------------------------------------------------------

    def start(self):
        self.stop()
        allow = "write,capture" if self.options.write else "capture"
        self.session = Session(self.options.program, args=self.options.arg, allow=allow,
                               timeout=self.options.timeout)
        self.idle()
        self.log_seen = len(self.log_lines())

    def stop(self):
        if self.session is not None:
            try:
                self.session.close(timeout=30)
            except (McpError, OSError):
                pass
            self.session = None

    def alive(self):
        return self.session is not None and self.session.process.poll() is None

    def call(self, name, arguments=None):
        return self.session.call(name, arguments or {}, timeout=self.options.timeout)

    def idle(self):
        answer = self.call("wait_until_idle", {"timeout_ms": 30000, "quiet_ms": 200})
        if answer.get("isError"):
            self.find("not idle", "the window did not settle", text_of(answer))

    def log_lines(self):
        return text_of(self.call("log_read", {"lines": 2000})).splitlines()

    def find(self, kind, what, detail=""):
        finding = {"state": self.state["name"], "kind": kind, "what": what, "detail": detail}
        self.findings.append(finding)
        print(f"  {kind}: {what} {detail}".rstrip(), flush=True)

    def picture(self, name):
        path = os.path.join(self.options.out, f"{slug(self.state['name'])}-{slug(name)}.png")
        try:
            self.session.screenshot(path)
            self.pictures.append({"state": self.state["name"], "what": name, "path": os.path.basename(path)})
        except (McpError, ValueError) as e:
            self.find("picture", f"{name} could not be pictured", str(e))

    def snapshot(self):
        answer = self.call("snapshot")
        if answer.get("isError"):
            self.find("tool", "snapshot failed", text_of(answer))
            return []
        return answer.get("structuredContent", {}).get("nodes", [])

    def signature(self):
        windows = self.call("list_windows").get("structuredContent", {}).get("windows", [])
        return json.dumps([[w.get("title"), w.get("views")] for w in windows])

    # ---- A state, and what is pressed in it -----------------------------------------------------------------------

    def enter(self, state):
        self.state = state
        self.start()
        for step in state.get("steps", []):
            answer = self.call(step["tool"], step.get("arguments", {}))
            if answer.get("isError"):
                self.find("state", f"{step['tool']} failed entering the state", text_of(answer))
        self.idle()

    def check_after(self, what):
        if not self.alive():
            self.find("crash", f"the process ended after {what}", "\n".join(self.session.stderr_tail(20)))
            return False
        self.idle()
        lines = self.log_lines()
        for line in lines[self.log_seen:]:
            if ERROR_LINE.search(line) and not any(re.search(b, line) for b in BENIGN_LINES):
                self.find("log", f"the log has an error after {what}", line)
        self.log_seen = len(lines)
        return True

    def pressable(self, n):
        if n.get("role") not in PRESSED or (n.get("state", 0) & STATE_DISABLED) != 0:
            return False
        if CLIPBOARD_NAME.search(n.get("name", "")) and not self.options.clipboard:
            return False
        return True

    @staticmethod
    def identity(n):
        return n.get("view"), n.get("id"), n.get("key"), n.get("role")

    def listed(self):
        """The controls to press, and which of them are a chart's points: those are selected, as a click does."""
        controls = []
        points = set()
        chart = None
        for n in self.snapshot():
            if n.get("role") == "chart":
                chart = n
            elif chart is not None and (n.get("view"), n.get("id")) != (chart.get("view"), chart.get("id")):
                chart = None
            if self.pressable(n):
                if chart is not None:
                    if n.get("actions", 0) & CAN_SELECT == 0:
                        continue
                    points.add(self.identity(n))
                controls.append(n)
        return controls, points

    def sweep(self):
        home = self.signature()
        listed, points = self.listed()
        print(f"  {len(listed)} controls to press", flush=True)
        for n in listed:
            key = n.get("key")
            key_part = f" key {key}" if key else ""
            what = f"{n.get('role')} \"{n.get('name', '')}\" [view {n.get('view')} id {n.get('id')}{key_part}]"
            args = {"view": str(n.get("view")), "id": n.get("id")}
            if key:
                args["key"] = key
            # An earlier press may have turned the page this control is on.
            if self.identity(n) not in {self.identity(c) for c in self.listed()[0]}:
                self.enter(self.state)
            if self.identity(n) in points:
                answer = self.call("act", dict(args, action="select"))
            else:
                answer = self.call("press", args)
            detail = text_of(answer)
            is_refused = bool(answer.get("isError")) and (
                "is refused" in detail or "needs the " in detail or "never run by an agent" in detail
            )
            self.pressed.append({"state": self.state["name"], "control": what,
                                 "error": bool(answer.get("isError")) and not is_refused})
            if answer.get("isError") and not is_refused:
                self.find("tool", f"pressing {what} failed", detail)
            if not self.check_after(f"pressing {what}"):
                self.enter(self.state)
                continue
            if self.signature() != home:
                self.picture(f"after {n.get('name') or n.get('id')}")
                self.enter(self.state)

    def run(self, states):
        for state in states:
            print(f"{state['name']}", flush=True)
            try:
                self.enter(state)
                self.picture("window")
                if self.options.write:
                    self.sweep()
            except McpError as e:
                self.find("session", "the session failed", str(e))
        self.stop()
        self.report()

    def report(self):
        report = {"findings": self.findings, "pictures": self.pictures, "pressed": self.pressed}
        with open(os.path.join(self.options.out, "report.json"), "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)
        lines = ["# Agent sweep", "", f"{len(self.pressed)} controls pressed, {len(self.findings)} findings.", ""]
        for finding in self.findings:
            lines.append(f"- **{finding['kind']}** in {finding['state']}: {finding['what']}")
            if finding["detail"]:
                lines.append(f"  `{finding['detail'][:200]}`")
        lines += ["", "## Pictures", ""]
        lines += [f"- {p['state']}: {p['what']} - {p['path']}" for p in self.pictures]
        with open(os.path.join(self.options.out, "report.md"), "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        print(f"{len(self.findings)} findings; report in {self.options.out}", flush=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("program", help="the application")
    parser.add_argument("--arg", action="append", default=[], help="an argument for the application, after -mcp")
    parser.add_argument("--out", default="agent-sweep", help="where the pictures and the report go")
    parser.add_argument("--states", help="a JSON file of the states to sweep, each a list of tool calls")
    parser.add_argument("--write", action="store_true", help="press the controls: give it data it may change")
    parser.add_argument("--clipboard", action="store_true", help="press cut, copy and paste too")
    parser.add_argument("--timeout", type=float, default=60.0, help="how long each call may take, in seconds")
    options = parser.parse_args(argv)
    if os.path.isdir(options.out):
        shutil.rmtree(options.out)
    os.makedirs(options.out)
    states = [{"name": "start", "steps": []}]
    if options.states:
        with open(options.states, encoding="utf-8") as f:
            states = json.load(f)
    sweep = Sweep(options)
    sweep.run(states)
    return 1 if any(f["kind"] in ("crash", "session") for f in sweep.findings) else 0


if __name__ == "__main__":
    sys.exit(main())