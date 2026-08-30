#!/usr/bin/env python3
# This file is part of libdesktop, a C++20 platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Presses every button of any libdesktop application through its agent session, drawn out of sight
(docs/agent.md#sweeping-an-application). In each state it is given - the window as it starts, or as a states file's
tool calls leave it - it runs every command the session may run, opens every menu and submenu, right-clicks each kind of
thing the window lists for its context menu, and hovers each button for its bubble. It pictures each menu, dialog and
view it reaches, checks that the process lives, that no tool fails, that the log shows no new error and that the window
settles, and reads each menu and bubble for what a user would trip over: cut, copy and paste below other rows of a
context menu, a row twice, a level too long to scan, a bubble far from what it describes or over it. It ends with what
coverage says was not exercised, in report.json and report.md beside the pictures.

    agent_sweep.py [--arg=ARG ...] [--out DIR] [--states FILE] [--write] [--clipboard] <program>

A states file is JSON: a list of {"name": ..., "steps": [{"tool": ..., "arguments": {...}}, ...]}, each state entered
from a fresh session. Commands that need write are run only with --write - give it data it may change - and the clipboard
commands only with --clipboard, as they change the user's clipboard.
"""

import argparse
import json
import os
import re
import shutil
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mcp_client import McpError, Session, text_of  # noqa: E402

# Log lines that report a fault.
ERROR_LINE = re.compile(r"\b(error|exception|assert(ion)?|failed|fault|crash(ed)?)\b", re.IGNORECASE)
# Log lines that name no fault of the application's: a session that cannot open the clipboard, which another program
# holds or the session's desktop does not reach.
BENIGN_LINES = [r"OleGetClipboard failed", r"OpenClipboard"]
# Commands that change the user's clipboard: cut, copy and paste, and copies of a path or text - not a copy to a folder.
CLIPBOARD_NAME = re.compile(r"(^|_)(cut|copy|paste)($|_(?!to_))", re.IGNORECASE)
CLIPBOARD_TEXT = {"cut", "copy", "paste"}
# What ui_state reports that changes without the window changing. A field that changes by itself in one application -
# an emulator's screen text, a game's score - is named with --volatile.
VOLATILE = {"busy", "menu", "menu_open", "dialogs", "dialog_open", "window", "scanning", "jobs", "focused", "time",
            "seconds", "position", "progress", "playback", "status", "frame", "fps"}
# What is hovered for its bubble: what a user points at to learn what it does.
HOVERED = {"button", "tab", "crumb", "crumb-menu", "crumb-more", "link", "toggle", "icon", "menu-title"}
LONG_MENU = 24
BUBBLE_GAP = 32


def slug(text, limit=60):
    return re.sub(r"[^A-Za-z0-9]+", "-", text).strip("-")[:limit] or "x"


def gap_between(a, b):
    """How far apart two rectangles (x, y, width, height) are; 0 where they touch or overlap."""
    dx = max(0, b[0] - (a[0] + a[2]), a[0] - (b[0] + b[2]))
    dy = max(0, b[1] - (a[1] + a[3]), a[1] - (b[1] + b[3]))
    return max(dx, dy)


def contains_point(r, x, y):
    return r[0] <= x < r[0] + r[2] and r[1] <= y < r[1] + r[3]


def menu_problems(levels, context):
    """What a user would trip over in an open menu's levels, as ui_state gives them."""
    problems = []
    for depth, level in enumerate(levels or []):
        rows = level.get("rows", [])
        texts = []
        clipboard_at, other_before = None, False
        for i, row in enumerate(rows):
            if not row.get("separator") and not row.get("buttons") and not row.get("content") and \
                    not row.get("text", "").strip():
                problems.append(f"level {depth}: row {i} has no name - a separator drawn as a row?")
            cells = row.get("buttons") or ([row] if row.get("text") else [])
            for cell in cells:
                text = cell.get("text", "").strip().rstrip(".").strip().lower()
                if not text:
                    continue
                texts.append(text)
                if text in CLIPBOARD_TEXT or CLIPBOARD_NAME.search(cell.get("command", "")):
                    if clipboard_at is None:
                        clipboard_at = i
                elif clipboard_at is None:
                    other_before = True
            if row.get("separator") and i + 1 < len(rows) and rows[i + 1].get("separator"):
                problems.append(f"level {depth}: two separators together at row {i}")
        twice = sorted({t for t in texts if texts.count(t) > 1})
        if twice:
            problems.append(f"level {depth}: the same row more than once: {', '.join(twice)}")
        if len(rows) > LONG_MENU:
            problems.append(f"level {depth}: {len(rows)} rows, too many to scan")
        if rows and rows[0].get("separator"):
            problems.append(f"level {depth}: starts with a separator")
        if rows and rows[-1].get("separator"):
            problems.append(f"level {depth}: ends with a separator")
        if context and depth == 0 and clipboard_at is not None and other_before:
            problems.append("cut, copy and paste are not at the top of the context menu")
    return problems


def menu_outline(levels):
    lines = []
    for depth, level in enumerate(levels or []):
        for row in level.get("rows", []):
            if row.get("separator"):
                lines.append("  " * depth + "---")
            elif row.get("buttons"):
                lines.append("  " * depth + " | ".join(c.get("text", "") for c in row["buttons"]))
            elif row.get("content"):
                lines.append("  " * depth + "[content]")
            else:
                mark = (" >" if row.get("submenu") else "") + ("" if row.get("enabled", True) else " (dimmed)")
                lines.append("  " * depth + row.get("text", "") + mark)
    return lines


class Sweep:
    def __init__(self, options):
        self.options = options
        self.out = os.path.abspath(options.out)
        self.session = None
        self.restarts = 0
        self.mark = 0
        self.state = {"name": "start", "steps": []}
        self.home = None
        self.findings = []
        self.menus = []
        self.hovers = []
        self.skipped = {}
        # Every command offered in any state, with why it could not run where it did not, and those run.
        self.offered = {}
        self.ran = set()
        self.pictures = []
        self.actions = 0
        self.started = time.monotonic()

    # ------------------------------------------------------------------ the session

    def start(self):
        # Acting as a user does - ui_act, ui_input - needs write; what the commands may change is held back below.
        stderr = os.path.join(self.out, f"stderr-{self.restarts}.txt")
        self.session = Session(self.options.program, args=["-mcp-ui:offscreen"] + self.options.arg,
                               allow="write,capture", timeout=self.options.timeout, stderr_path=stderr)
        width, height = (int(v) for v in self.options.size.lower().split("x"))
        self.call("window", {"width": width, "height": height})
        self.idle(60)
        self.mark = self.structured(self.call("log_read", {"lines": 1})).get("mark", 0)

    def stop(self):
        if self.session:
            try:
                self.session.close(timeout=20)
            except (McpError, OSError):
                pass
            self.session = None

    def alive(self):
        return self.session is not None and self.session.process.poll() is None

    def restart(self, why):
        self.restarts += 1
        if why:
            self.find("session", why)
        if self.session:
            try:
                self.session.process.kill()
            except OSError:
                pass
            self.session = None
        self.start()
        self.enter(self.state, picture=False)

    def call(self, name, arguments=None, timeout=None):
        return self.session.call(name, arguments or {}, timeout=timeout or self.options.timeout)

    @staticmethod
    def structured(answer):
        return (answer or {}).get("structuredContent") or {}

    def idle(self, seconds=30):
        return self.structured(self.call("wait_until_idle", {"timeout_s": seconds, "quiet_ms": 200},
                                         timeout=seconds + 30))

    def find(self, kind, what, detail=""):
        finding = {"state": self.state["name"], "kind": kind, "what": what, "detail": detail}
        self.findings.append(finding)
        print(f"  FINDING [{finding['state']}] {kind}: {what}{(' - ' + detail) if detail else ''}", flush=True)

    def picture(self, name, **arguments):
        path = os.path.join(self.out, f"{slug(self.state['name'], 24)}--{slug(name)}.png")
        answer = self.call("screenshot", {"path": path, "image": False, "settle_s": 3, **arguments})
        if answer.get("isError"):
            self.find("screenshot", name, text_of(answer)[:200])
            return None
        self.pictures.append(os.path.basename(path))
        return self.structured(answer)

    # ------------------------------------------------------------------ states

    def ui_state(self):
        return self.structured(self.call("ui_state"))

    def signature(self, shown=None):
        shown = shown if shown is not None else self.ui_state()
        volatile = VOLATILE | set(self.options.volatile)
        return json.dumps({k: v for k, v in shown.items() if k not in volatile}, sort_keys=True)

    def close_modal(self):
        for _ in range(6):
            shown = self.ui_state()
            if shown.get("menu_open"):
                self.call("menu_respond", {"cancel": True})
            elif shown.get("dialogs"):
                answer = self.call("dialog_respond", {"cancel": True})
                if answer.get("isError"):
                    self.call("ui_input", {"steps": "key escape"})
            else:
                return shown
        return self.ui_state()

    def enter(self, state, picture=True):
        self.state = state
        for step in state.get("steps", []):
            answer = self.call(step["tool"], step.get("arguments", {}))
            if answer.get("isError"):
                self.find("setup", f"{step['tool']} {json.dumps(step.get('arguments', {}))}", text_of(answer)[:300])
            self.idle(60)
        self.close_modal()
        self.idle(60)
        self.home = self.signature()
        if picture:
            self.picture("state")

    def back_home(self, toggled=None):
        shown = self.close_modal()
        if self.signature(shown) == self.home:
            return
        if toggled:
            self.call("command_run", {"command": toggled})
            shown = self.close_modal()
            if self.signature(shown) == self.home:
                return
        self.restart(None)

    # ------------------------------------------------------------------ one action

    def act(self, what, tool, arguments):
        """Does one thing, then checks the process lives, the answer is no error, the window settles and the log shows
        no new error."""
        self.actions += 1
        if self.options.verbose:
            print(f"    {self.actions:5} {time.monotonic() - self.started:7.1f}s {what}", flush=True)
        try:
            answer = self.call(tool, arguments)
        except McpError as e:
            self.restart(f"no answer after {what}: {str(e).splitlines()[0]}")
            return None
        if not self.alive():
            self.restart(f"the process ended after {what}")
            return None
        if answer.get("isError"):
            self.find("error", what, text_of(answer)[:300])
        try:
            settled = self.idle(30)
            if not settled.get("idle", True):
                shown = self.ui_state()
                if not shown.get("dialogs") and not shown.get("menu_open"):
                    self.find("busy", what, ", ".join(settled.get("busy", [])))
            logged = self.call("log_read", {"since": self.mark, "lines": 400})
        except McpError as e:
            self.restart(f"no answer after {what}: {str(e).splitlines()[0]}")
            return None
        self.mark = self.structured(logged).get("mark", self.mark)
        errors = [line for line in text_of(logged).splitlines()
                  if ERROR_LINE.search(line) and not line.startswith("mark ") and
                  not any(re.search(p, line, re.IGNORECASE) for p in BENIGN_LINES + self.options.benign)]
        if errors:
            self.find("log", what, " | ".join(errors[:4])[:500])
        return answer

    # ------------------------------------------------------------------ menus, dialogs, bubbles

    def menu_open(self):
        shown = self.ui_state()
        return shown.get("menu") if shown.get("menu_open") else None

    def record_menu(self, name, context):
        """Pictures the open menu and each submenu of its first level, and reads them."""
        menu = self.menu_open()
        if not menu:
            return
        levels = menu.get("levels", [])
        self.picture(f"menu-{name}")
        record = {"state": self.state["name"], "menu": name, "context": context, "outline": menu_outline(levels),
                  "problems": menu_problems(levels, context), "submenus": {}}
        for row in levels[0].get("rows", []) if levels else []:
            if not row.get("submenu") or not row.get("enabled", True):
                continue
            answer = self.call("ui_act", {"id": f"menu/item/{row['text']}", "action": "hover"})
            if answer.get("isError"):
                continue
            time.sleep(0.4)
            opened = self.menu_open()
            if opened and len(opened.get("levels", [])) > 1:
                self.picture(f"menu-{name}-{row['text']}")
                record["submenus"][row["text"]] = menu_outline(opened["levels"][1:])
                record["problems"] += [f"{row['text']} > {p}" for p in menu_problems(opened["levels"][1:], False)]
        for problem in record["problems"]:
            self.find("menu", f"{'context menu' if context else 'menu'} {name}", problem)
        self.menus.append(record)

    def record_dialog(self, name):
        shown = self.ui_state()
        for dialog in shown.get("dialogs") or []:
            title = dialog.get("title", "") or name
            self.picture(f"dialog-{name}", target="dialog")
            self.menus.append({"state": self.state["name"], "dialog": title, "from": name,
                               "buttons": [b.get("text", "") for b in dialog.get("buttons", [])]})
            break

    def hover(self, control, origin):
        """Points at a control and reads the bubble that shows: whether one does, and where it is."""
        self.call("ui_act", {"id": control["id"], "action": "hover"})
        placed = None
        for _ in range(3):
            time.sleep(0.6)
            path = os.path.join(self.out, "hover.png")
            placed = self.structured(self.call("screenshot", {"path": path, "image": False, "settle_s": 1}))
            if any(p.get("kind") == "bubble" for p in placed.get("popups", [])):
                break
        bubbles = [p for p in (placed or {}).get("popups", []) if p.get("kind") == "bubble"]
        x, y, w, h = control["bounds"]
        window = (placed or {}).get("window", {"x": origin[0], "y": origin[1]})
        anchor = (x + window["x"], y + window["y"], w, h)
        record = {"state": self.state["name"], "control": control["id"], "bubble": bool(bubbles)}
        if bubbles:
            b = bubbles[-1]
            rect = (b["x"], b["y"], b["width"], b["height"])
            record["gap"] = gap_between(anchor, rect)
            centre = (anchor[0] + anchor[2] // 2, anchor[1] + anchor[3] // 2)
            if record["gap"] > BUBBLE_GAP:
                self.find("bubble", control["id"], f"its bubble is {record['gap']} pixels from it")
                self.keep_picture("hover.png", f"hover-{control['id']}")
            elif contains_point(rect, *centre):
                self.find("bubble", control["id"], "its bubble covers it")
                self.keep_picture("hover.png", f"hover-{control['id']}")
        self.hovers.append(record)

    def keep_picture(self, name, as_name):
        target = f"{slug(self.state['name'], 24)}--{slug(as_name)}.png"
        shutil.copyfile(os.path.join(self.out, name), os.path.join(self.out, target))
        self.pictures.append(target)

    # ------------------------------------------------------------------ the sweep

    def runnable(self, command):
        name = command["name"]
        needs = command.get("needs", "")
        if any(re.search(p, name) for p in self.options.skip):
            return "skipped by --skip"
        if needs in ("launch", "network", "refused", "dev"):
            return f"needs {needs}"
        if CLIPBOARD_NAME.search(name) and not self.options.clipboard:
            return "changes the user's clipboard: --clipboard"
        if needs == "write" and not self.options.write:
            return "needs write: --write"
        return None

    def sweep_commands(self):
        commands = self.structured(self.call("command_list")).get("commands", [])
        print(f"  {len(commands)} commands", flush=True)
        for command in commands:
            name = command["name"]
            why = self.runnable(command)
            if why:
                self.skipped[name] = why
                continue
            if not command.get("enabled", True):
                self.offered.setdefault(name, command.get("why_disabled") or "dimmed")
                continue
            self.offered[name] = ""
            self.ran.add(name)
            answer = self.act(f"command {name}", "command_run", {"command": name})
            if answer is None:
                continue
            shown = self.ui_state()
            if shown.get("menu_open"):
                self.record_menu(name, False)
            elif shown.get("dialogs"):
                self.record_dialog(name)
            elif self.signature(shown) != self.home:
                self.picture(f"command-{name}", max_size=960)
            self.back_home(name if "checked" in command else None)

    def sweep_context_menus(self):
        controls = self.structured(self.call("ui_controls", {"limit": 5000})).get("controls", [])
        seen = set()
        for control in controls:
            key = (control.get("scope"), control.get("kind"))
            if key in seen or control.get("scrolled_away") or not control.get("enabled", True):
                continue
            if control.get("kind") in ("button", "slider", "crumb-menu", "crumb-more"):
                continue
            seen.add(key)
            answer = self.act(f"right-click {control['id']}", "ui_act", {"id": control["id"], "action": "right_click"})
            if answer is None:
                continue
            if self.menu_open():
                self.record_menu(f"{control['scope']}-{control['kind']}", True)
            self.back_home()

    def sweep_hovers(self):
        controls = self.structured(self.call("ui_controls", {"limit": 5000})).get("controls", [])
        hovered = 0
        for control in controls:
            if control.get("kind") not in HOVERED or control.get("scrolled_away") or control.get("scope") == "menu":
                continue
            if hovered >= self.options.hovers:
                break
            hovered += 1
            try:
                self.hover(control, (0, 0))
            except McpError as e:
                self.restart(f"no answer hovering {control['id']}: {str(e).splitlines()[0]}")
        self.call("ui_input", {"steps": "point at 0.5 0.5"})

    def run(self, states):
        os.makedirs(self.out, exist_ok=True)
        for state in states:
            print(f"state: {state['name']}", flush=True)
            self.stop()
            self.state = state
            self.start()
            self.enter(state)
            if not self.options.no_commands:
                self.sweep_commands()
            if not self.options.no_context:
                self.sweep_context_menus()
            if not self.options.no_hover:
                self.sweep_hovers()
        coverage = self.structured(self.call("coverage", {"list": 500})) if self.alive() else {}
        self.stop()
        return coverage

    def report(self, coverage):
        report = {"program": self.options.program, "actions": self.actions, "restarts": self.restarts,
                  "seconds": round(time.monotonic() - self.started, 1), "findings": self.findings,
                  "menus": self.menus, "hovers": self.hovers, "skipped": self.skipped, "pictures": self.pictures,
                  "coverage": coverage}
        with open(os.path.join(self.out, "report.json"), "w", encoding="utf-8") as f:
            json.dump(report, f, indent=1)

        lines = [f"# Sweep of {os.path.basename(self.options.program)}", "",
                 f"{self.actions} actions, {self.restarts} restarts, {report['seconds']} s, "
                 f"{len(self.findings)} findings.", ""]
        if self.findings:
            lines += ["## Findings", "", "| State | Kind | What | Detail |", "|---|---|---|---|"]
            lines += [f"| {f['state']} | {f['kind']} | {f['what']} | {f['detail']} |" for f in self.findings]
            lines.append("")
        lines += ["## Menus and dialogs", ""]
        for m in self.menus:
            if "dialog" in m:
                lines.append(f"- dialog **{m['dialog']}** from `{m['from']}`: {', '.join(m['buttons'])}")
                continue
            lines.append(f"- {'context menu' if m['context'] else 'menu'} **{m['menu']}** ({m['state']})")
            lines += [f"    - `{row}`" for row in m["outline"]]
            for title, rows in m["submenus"].items():
                lines.append(f"    - {title} >")
                lines += [f"        - `{row}`" for row in rows]
        bubbles = [h for h in self.hovers if h["bubble"]]
        lines += ["", f"## Bubbles", "", f"{len(bubbles)} of {len(self.hovers)} controls hovered show one; none: "
                  + ", ".join(h["control"] for h in self.hovers if not h["bubble"]), ""]
        if self.skipped:
            lines += ["## Not run", ""] + [f"- `{k}`: {v}" for k, v in sorted(self.skipped.items())] + [""]
        never = {name: why for name, why in self.offered.items() if name not in self.ran}
        if never:
            lines += ["## Dimmed in every state swept", ""] + [f"- `{k}`: {v}" for k, v in sorted(never.items())]
        controls = (coverage or {}).get("controls") or {}
        if controls:
            lines += ["", f"The last session used {controls.get('used', 0)} of the {controls.get('listed', 0)} "
                      "controls it listed."]
        with open(os.path.join(self.out, "report.md"), "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        print(f"{len(self.findings)} findings; report in {os.path.join(self.out, 'report.md')}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("program", help="the application")
    parser.add_argument("--arg", action="append", default=[], help="an argument for the application, after -mcp")
    parser.add_argument("--out", default="sweep", help="where the pictures and the report go")
    parser.add_argument("--states", help="a JSON file of states to sweep, each a list of tool calls")
    parser.add_argument("--size", default="1280x800", help="the window's client size")
    parser.add_argument("--write", action="store_true", help="run the commands that need write")
    parser.add_argument("--clipboard", action="store_true", help="run cut, copy and paste")
    parser.add_argument("--skip", action="append", default=[], help="a pattern of command names not to run")
    parser.add_argument("--benign", action="append", default=[], help="a pattern of log lines that are no fault")
    parser.add_argument("--volatile", action="append", default=[],
                        help="a ui_state field that changes by itself - a game's score - not a change the sweep made")
    parser.add_argument("--hovers", type=int, default=60, help="how many controls to hover in each state")
    parser.add_argument("--no-commands", action="store_true")
    parser.add_argument("--no-context", action="store_true")
    parser.add_argument("--no-hover", action="store_true")
    parser.add_argument("--timeout", type=float, default=120.0, help="how long each call may take, in seconds")
    parser.add_argument("--verbose", action="store_true")
    options = parser.parse_args(argv)

    states = [{"name": "start", "steps": []}]
    if options.states:
        with open(options.states, encoding="utf-8") as f:
            states = json.load(f)

    sweep = Sweep(options)
    try:
        coverage = sweep.run(states)
    except (McpError, OSError, ValueError) as e:
        sweep.find("session", "the sweep could not go on", str(e)[:800])
        coverage = {}
        sweep.stop()
    sweep.report(coverage)
    return 1 if any(f["kind"] in ("session", "error", "log") for f in sweep.findings) else 0


if __name__ == "__main__":
    sys.exit(main())
