# Agent mode

Every libdesktop application can serve its windows to an agent - a test, or a model working for its user - over the
Model Context Protocol, or run one tool from the command line. The session is ui's (`ui/agent.h`): the switches, what
a session may do, jobs and the calls that wait on them, and the generic tools any window answers through its views -
reading them, working their controls through the same events as a person's input, keys, waiting, screenshots and the
log. An application adds tools only for what those cannot reach, as a table, and answers `ui_agent_app`'s hooks for
what only it knows. The platform serves the session on the process's standard input and output
([platform.md](platform.md#agent-mode)).

## Adopting it

An application on `pf_run` serves agent mode with no code of its own: `pf_begin` reads the switches below, makes the
session before `start`, and opens every window the application opens out of sight ([below](#the-windows)), unless the
client asked to see them; `pf_start.agent` tells `start` that a session asked for the run. The commands a session runs
are the application's tables' (`ui_app_def`), by name, each needing the tier its table gives it. What the application
adds goes in `pf_config.agent`:

```c
static app_state state;

static void tool_export(void* ctx, ui_agent_call* call)
{
	app_state* app = ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	dd_string path = ui_agent_arg_text(call, dd_string_cstr("path"), dd_string_cstr(""));
	if (document_export(app, path) != DD_OK)
	{
		ui_agent_result_fail(result, dd_string_cstr("the document could not be written there: name another path"));
		return;
	}
	ui_agent_result_say(result, dd_string_cstr("exported"));
}

static const ui_agent_tool tools[] = {
	{DD_STR("export"), DD_STR("Export"), DD_STR("Writes the document as a PDF file."),
	 DD_STR("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}"),
	 DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_NEEDS_WINDOW, tool_export, &state},
};
static const ui_agent_app agent = {.version = DD_STR("1.2"), .tools = tools, .tool_count = 1};

int main(void)
{
	const pf_config config = {.name = DD_STR("My app"), .alloc = sys_heap_allocator(), .agent = &agent};
	const pf_app app = {.ctx = &state, .start = app_start};
	return pf_run(&config, &app);
}
```

A tool runs on the loop's thread and must not block: it answers at once, or starts a job and waits for it
([below](#long-work-and-waiting)). One named as a generic tool takes its place. An application that makes its window
only when a tool first needs it - one that loads a library first - answers `make_window`.

Every application documents its MCP server in its own `docs/mcp.md`: configuration snippets for MCP clients, its
permission tiers, the tools it adds beyond this document, example workflows and how to test the session. Every
application tests its session with one line beside its target, driving it as an agent does, with no window on the
desktop ([Tests](#tests)):

```cmake
libdesktop_add_agent_test(myapp)
```

## Starting a session

A client starts the application and exchanges JSON-RPC over its pipes, one message a line. GitHub Copilot reads its
servers from `%USERPROFILE%\.copilot\mcp-config.json`; a workspace's `.vscode/mcp.json` takes the same entry under
`servers`; Claude Desktop and Cursor take its `command` and `args` under `mcpServers`:

```json
{
  "mcpServers": {
    "hello": {
      "type": "stdio",
      "command": "C:\\path\\to\\libdesktop_hello.exe",
      "args": ["-mcp", "-mcp-allow:write,capture"]
    }
  }
}
```

| Switch | Effect |
|--------|--------|
| `-mcp` | Serves the tools on standard input and output; the end of input ends the session and the run |
| `-mcp-ui:none`, `offscreen` or `visible` | Where the windows are. `none`, the default, and `offscreen`: out of sight - `none` making a window the application defers only when a tool first needs it. `visible`: on the desktop, drawn as the user's would be |
| `-mcp-allow:<tiers>` | What the session may do beyond reading, comma-separated; given again, it adds ([below](#what-a-session-may-do)) |
| `-tool:<name> name=value ...` | Calls one tool once, without a session ([below](#a-single-call-from-the-command-line)) |

A switch starts with `-`, `--` or `/`, its name matched without regard to case, and `:` or `=` follows `mcp-ui`,
`mcp-allow` and `tool`; `-mcp-ui` starts a session as `-mcp` does, and takes `lazy` for `none`, `hidden` for
`offscreen` and `desktop` for `visible`. What `-mcp-ui` and `-mcp-allow` say that is not understood is said on
standard error, never guessed at, and what is understood is kept. Standard output carries only the protocol: the log
goes to its file, and anything else printed to standard error. The session speaks MCP's `initialize`,
`server/discover`, `ping`, `tools/list`, `tools/call` and `notifications/cancelled`; a line longer than a mebibyte ends
it. Start with `status`, then `help`.

## What a session may do

A session reads by default; the client's configuration, which is the user's, grants more:

| Tier | Allows |
|------|--------|
| (none) | Reading: the session's own tools, the windows, their views and the log, and waiting |
| `write` | Acting on the windows - `act`, `press`, `set_text`, `run_command`, `keys`, `type_text`, `resize_window`, `window_command` - saving a screenshot to a file, and an application's tools and commands that change files, the clipboard or the system |
| `capture` | Pictures of the windows and of the user's own: `screenshot`, and an application's tools that film or show the user's media |
| `network` | Work that reaches the network on the session's behalf |
| `dev` | The developer's tools an application offers |
| `launch` | Opening another program, a folder or a web page on the user's desktop |

A tool or command may also be refused outright (`UI_AGENT_TIER_REFUSED`): one that would end the session, as Exit
does. A tool the session may not use is not listed; called anyway, it answers with the tier that would allow it and
the switch that grants it, and `help` with the topic `tiers` says what each allows.

A command whose tier, in the application's tables, the session has not been granted runs by no path: not by
`run_command` or `press` naming it, nor by a control whose press runs it, a menu row, a default button or a key the
session presses. Before it acts the session tells the window its tiers (`ui_window_set_agent_tiers`), and the window
refuses every command it is asked to run via `UI_VIA_AGENT` beyond them, whoever asks; the tool answers with the command
and the tier that would allow it (`ui_window_agent_refused`).

## The windows

`list_windows` lists the application's windows, the main window first and then the others in the order they opened,
each with its title, size and the views it shows; a tool's `window` is a number from that list, 0 by default. A window
out of sight never shows on the desktop or the taskbar - Windows cloaks it and gives it no taskbar button; SDL never
shows it and draws it on the CPU, and where SDL can open no display a session runs on SDL's offscreen video driver on
Linux and its dummy one on macOS - yet it is drawn, laid out and captured as one on the desktop is. Its menus, lists,
tooltips and dialogs are surfaces of its ui: the snapshot holds them, and a screenshot shows them where they lie over
it. `resize_window` sizes a window's client area in pixels, and `window_command` restores or maximises it.

## Reading and working the views

`snapshot` reads every view of a window - or one, by its name or number - and what it holds: each control's role,
name, value, state, view number and id, in the order Tab visits them. The tools that act name a control by `view` and
`id` as the snapshot gives them, or by `name` where no id is given:

- `act` does one of the actions a control takes, as a person's input or assistive technology would: `press`,
  `toggle`, `focus`, `set_text`, `set_value`, `select`, `expand`, `collapse`, `scroll` (`dx`, `dy`), `open`, `rename`,
  `dismiss` or `context`. It goes through the window's ui as UI Automation's actions do (`ui_window_act`), and answers
  whether it was done - and why not: no such control, one disabled, hidden or under a dialog, or one that does not take
  the action - with what the application says it shows (`view`).
- `press` presses a control - a button, a link, a menu row - or, given `command`, runs that command; `set_text` sets an
  entry's text and commits it, as Enter would.
- `run_command` runs one of the application's commands by its name in the tables, with an `item` where it takes one,
  as its menu row or key would.
- `keys` presses keys and chords in turn, each down and up through the platform's input: `ctrl+`, `shift+`, `alt+` and
  `cmd+` before a letter, a digit, a key's name - `enter`, `escape`, `space`, `tab`, `backspace`, `delete`, `insert`,
  the arrows, `home`, `end`, `page-up`, `page-down`, `apps`, `f1` to `f12`; `comma`, `period`, `slash`, `semicolon`,
  `quote`, `left-bracket`, `right-bracket`, `backslash`, `grave`, `minus` and `equals` or `plus`; `ctrl`, `shift` and
  `alt` alone; `pause`, `caps-lock`, `num-lock`, `scroll-lock`; `numpad0` to `numpad9`, `add`, `subtract`, `multiply`,
  `divide` and `decimal` - or the character a key types, a character Shift types taking Shift.
- `type_text` types text into what has the keyboard, as typed text; a line end in it presses Enter and a tab Tab.

## Long work and waiting

`wait_until_idle` waits until every window has caught up - nothing due to be laid out, drawn or presented, nothing in
the mailbox - and the application says nothing is busy (`busy`, `caught_up`), for `quiet_ms` (50) together, or until
`timeout_ms` (10,000) has passed - or `timeout_s`, in seconds, where `timeout_ms` is not given - and says which. A timer
yet to fire does not count.

A call that starts long work answers within its `wait_s` seconds (50 by default) with its result, or with its job and
how far it has got. `job_wait` waits again and answers with the result once finished; `job_cancel` stops the job. A
call whose client asked for progress (`progressToken`) hears it as the work reports it, and one the client cancels
(`notifications/cancelled`) is answered no more, its job cancelled. A call waiting on work that a dialog or a menu
interrupts is answered at once where the tool said it may be.

A tool starts its job on the session its call came to, `ui_agent_call_agent(call)`: `ui_agent_job_start` there, and
the call waits with `ui_agent_call_wait`. A job is the loop's thread's: a worker hands what it has to the loop, which
reports it with `ui_agent_job_progress` and `ui_agent_job_output` and completes the job with `ui_agent_job_complete`.
A job keeps its result until the call waiting on it is answered. It keeps a sixteenth of `result_bytes`, at least
4 KiB, of each of the result's words, structure and image: `ui_agent_job_complete` answers `DD_LIMIT` for more, its words
cut at a character and the call told what was left out.

## The tools

Each tool's description and input schema, from `tools/list`, are its reference. A result is text for the model and,
where it has structure, the same as JSON in `structuredContent`.

| Tool | Tier | What it does |
|------|------|--------------|
| `status` | read | The application's name, version and system, its windows, what is busy, and what the application adds |
| `diagnostics` | read | What the application, the platform and the system report of themselves - the application's facts and counters, the graphics, the memory - and the tiers granted: what a bug report needs |
| `help` | read | The overview, the tiers and the application's own topics, and the tools the session offers |
| `list_windows` | read | The windows and the views each shows |
| `snapshot` | read | A window's views and controls, or one view's |
| `wait_until_idle` | read | Waits until the windows have caught up and nothing is busy, or the time runs out |
| `log_read` | read | The application's log's last `lines` (50) |
| `job_wait`, `job_cancel` | read | Waits for a job again, or stops it |
| `act`, `press`, `set_text` | write | Works a control by its view and id, or by its name |
| `run_command` | write | Runs a command by its name |
| `keys`, `type_text` | write | Presses keys and chords, or types text |
| `resize_window`, `window_command` | write | Sizes a window's client area; restores or maximises it |
| `screenshot` | capture | A picture of a window as it was last drawn, with its popups; saved to a file, write too |

## Screenshots

`screenshot` pictures a window as it was last drawn: its views' layers composited by the CPU rasteriser from the pixels
the platform keeps, its popups over them where they lie - what the window shows, on the desktop or out of sight, on
every backend. It is a PNG, made by the system's encoder where there is one (WIC on Windows, SDL's elsewhere) and
uncompressed otherwise. Without a `path` the picture is returned as an image, with its width and height as text
(`640x420`). With one the application writes the file there and says so, which needs the `write` tier too: as PNG for
`.png` or no extension, or as a type the application lists in `image_types` - matched without regard to case - which
its `encode` makes. A file already there is replaced only with `overwrite`. A window that has drawn no frame yet
answers an error that says to wait until idle first.

## The hooks

`ui_agent_app` holds what the application tells the session that only it knows; each member may be empty or null.

| Member | What it says |
|--------|--------------|
| `name`, `version`, `instructions` | The server's name - where empty, the application's (`pf_config.name`), else its tables' - its version, and guidance for the model, which `initialize` and `help` give |
| `topics` | `help`'s topics beside the overview and the tiers; one named `overview` or `tiers` takes that topic's place |
| `tools` | The application's own tools, offered where the tiers allow |
| `make_window` | Makes the window when a tool first needs it, for an application that waits until then |
| `update` | Brings what the windows show up to date before each tool runs: its command states |
| `busy`, `caught_up` | What keeps the application busy - loading, saving, working something out - and whether it has caught up beyond what the platform knows, for `status` and `wait_until_idle` |
| `status` | What `status` adds, and a phrase for its summary |
| `view` | What the application shows - its mode, what is selected - which the acting tools answer with |
| `facts`, `counters` | What `diagnostics` reports of the application: facts as names and values, and counters as members of its JSON |
| `image_types`, `encode` | The types `screenshot` saves as beside PNG, by extension, and the encoder that makes each |

A tool reads its arguments - which have passed its input schema, including nested object and array rules, required
members, string and item limits, numeric ranges and union types - through `ui_agent_arg_*`, answers through the call's
result (`ui_agent_result_say`, `_json`, `_fail`: an error the model can act on says what failed, why and what to do),
and runs long work as a job (`ui_agent_job_start`, `ui_agent_call_wait`, `ui_agent_job_complete` from the loop's thread
once a worker has posted its result) or waits for a condition (`ui_agent_call_answer_when`). A schema that cannot be
read when the tool is called - not a JSON object, or no room to parse it in - passes nothing: the call is refused, and
the application's log says why.

## A single call from the command line

`-tool:<name> name=value ...` calls one tool once, without a session, after the application's `start`, and exits.
Each value is read as the tool's input schema types it - a number, `true` or `false`, a list split at commas, an object
as JSON, or text; quote a pair whose value has a space. What the tool reports as it works goes to standard error; its
result goes to standard output as one line, its structured content as JSON where it has some, otherwise its text. A
tool that waits is waited for by pumping the loop; where the loop stops first, its job is cancelled and the call is not
answered. The exit code is 0 for a result, 1 for an error the tool reports, 2 for a call that could not be made or was
not answered. A call from the command line may use every tier, since it does only what it names.

## The Python client

[tools/mcp_client.py](../tools/mcp_client.py) is a client for any of these applications, using only Python's standard
library. From the command line it starts an application with `-mcp`, makes the handshake, sizes the window, calls tools
in order with `name=value` arguments typed by each tool's schema, and saves the pictures they answer with:

```powershell
python tools\mcp_client.py --exe build\release\libdesktop_hello.exe --size 960x600 --call screenshot path=hello.png
python tools\mcp_client.py --exe app.exe --allow write --call press id=10 --call snapshot
python tools\mcp_client.py --exe app.exe --allow write,capture --config vscode
python tools\mcp_client.py --repack docs\screenshot.png
```

`--allow` gives `-mcp-allow`; where it is not given, `write` is asked for `--size` and for a screenshot the application
saves - one whose path is not a PNG - and `capture` for a screenshot.
`--ui`, `--args`, `--env`, `--timeout` and `--stderr` say how the application starts and how long each call may take;
`--list` lists the tools; `--config` (`copilot`, `vscode` or `claude`, with optional `--name`) prints a JSON snippet
registering the executable as a stdio MCP server without starting it. A screenshot's `path=<file>.png` is saved where
the client runs, from the picture the call answers with, at the window's own size. A PNG it saves is compressed again
unless `--no-optimize` is given - an alpha channel that leaves every pixel opaque dropped, and its rows left as they are
or each filtered as suits it, whichever deflates smaller at zlib's best level, every pixel's colour as it was - and
`--repack` compresses PNG files again in place, without an application, for pictures made otherwise.

As a module, `Session` is one application and its session, ended by the end of its input when closed and killed only
where it does not end in time:

```python
from mcp_client import Session

with Session("build/release/libdesktop_hello.exe", allow="write,capture") as session:
    print(session.call("status")["structuredContent"])
    session.call("press", {"id": 10}, check=True)
    session.screenshot("hello.png")
```

`call` answers with the tool's result and raises `ToolError` for the tool's own error where `check` is true;
`call_pairs` takes `name=value` pairs; `screenshot` saves the picture, compressed again, and answers with its size;
`optimize_png` compresses any PNG. A call not answered in time, or a session that ends, raises `McpError` with the last
lines the application wrote to standard error.

## Sweeping an application

[tools/agent_sweep.py](../tools/agent_sweep.py) works any of these applications through its session, out of sight. In
each state it is given - the window as it starts, or as a states file's tool calls leave it - it pictures the window and
reads its snapshot, and with `--write` presses each control a person could: every enabled button, link, tab, menu row,
check and choice the snapshot lists. After each it checks that the process lives, that no tool failed, that the log
shows no new error and that the window settles, and pictures what the press opened - a dialog, a menu, a page - before
it starts the state again. It selects a chart's points too, and enters a state again where a press turned the page. A
command the application never runs for an agent is reported as refused, not failed. It writes `report.md` and
`report.json` beside the pictures:

```powershell
python tools\agent_sweep.py --out sweep --arg=--profile=C:\tmp\profile app.exe
python tools\agent_sweep.py --states states.json --write app.exe
```

A states file lists states as `{"name": ..., "steps": [{"tool": ..., "arguments": {...}}]}`, each entered from a fresh
session. Without `--write` nothing is pressed: give it data it may change. A control named for the clipboard - cut,
copy, paste - is pressed only with `--clipboard`, as it changes the user's clipboard.

## Tests

`libdesktop_add_agent_test(target [NAME name] [ARGS ...] [LABELS ...] [TIMEOUT s])`
(`cmake/libdesktop_add_app.cmake`) registers a CTest test, labelled `headless` unless asked otherwise, that runs
[tools/agent_smoke.py](../tools/agent_smoke.py) against any application: the handshake, the generic tools a session
that may read and capture is offered, its diagnostics, the window made out of sight and listed with its views, its
controls read from its snapshot, a screenshot saved and decoded at the window's size, its log read, and the end of
input ending the session with exit code 0. `ARGS` follow `-mcp` on the application's command line; on Linux it runs
on SDL's offscreen video driver with no session bus, on macOS on its dummy one. Without Python 3.9 it registers
nothing. By hand: `python tools/agent_smoke.py --screenshot shot.png <program>`.

- `libdesktop-hello-agent-smoke` is that test for examples/hello. Out of sight, hello's session has no name, so its log
  and settings stay in memory and it writes no file; it still tells the agent it is Hello.
- `libdesktop-hello-agent` runs [tools/test_agent_session.py](../tools/test_agent_session.py) against examples/hello:
  the generic tools a session that may write and capture is offered, the window listed with its view, its controls read
  from the snapshot and worked - the button pressed, the check toggled, a name typed and one set - a screenshot answered
  and one saved by the application - replaced only with `overwrite` - the window resized, a command that does not
  exist refused, and the end of input ending the session.
- `libdesktop-mcp-client` tests the client alone: its typing of arguments and its PNG compression, pixel for pixel
  against a decoder of its own.
- The platform's `libdesktop-platform-agent` holds the transport to its contract - lines in and out, standard output
  the protocol's alone, the client's end, `-tool:` calls - and ui's suite (`tests/ui/core/agent_tests.c`) the session:
  key chords, the switches and the command line, the tools' arguments, the protocol, reading, pressing and setting, a
  command its tier refuses by every path that could run it, diagnostics, screenshots saved by type, an application's
  tools and jobs, and the end of input.
