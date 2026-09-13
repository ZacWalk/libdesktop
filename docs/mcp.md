# Agent mode

Every libdesktop application can serve its window to an agent - a test, or a
model working for its user - over the Model Context Protocol, or run one tool
from the command line. `ui/agent.h` holds the host they all use: the switches,
what a session may do, jobs and the calls that wait on them, and the tools any
window answers - its state, controls and their input, commands, dialogs, menus,
screenshots and coverage. An application adds its own tools to the host and
answers the `ui::agent_app` hooks for what only it knows. The protocol is core's
([core.md](core.md#serving-an-agent)); `platform::run` serves it on stdin and
stdout ([platform.md](platform.md#the-application)).

## Adopting it

A [shell](ui.md#the-shell) turns it on in one line:

```cpp
bool parse_command_line(const std::string_view command_line) override
{
	return serve_agent(command_line);
}
```

`serve_agent` makes the host when the command line has `-mcp` or `-tool:`, and
gives `parse_command_line` its answer: true for a `-tool:` call, which
`run_console_mode` makes and prints. A session's window is made out of sight and
drawn by the software renderer unless `-mcp-ui:visible` is given. The shell
answers every hook: its window, its frame host and its commands (`commands()`),
which `command_list` names and `command_run` runs by id - `file_open`,
`view_zoom_in`, the same in every language. A menu row with no id is named by
its words in lower case joined by `_`, without its `&` wherever it falls, after
the name of the row whose submenu holds it (`file_open`); a name already taken
gets its place appended. A shell whose menu hangs off a `...` button at the end
of its title bar, not a menu bar, answers `agent_commands` with
`ui::agent_commands_of(menu)`, which names that menu's commands alike, a row's
buttons each by its own id or text; `ui::agent_command_name` names one menu
text. `agent()` is the host, for the application's own tools
([examples/hello](../examples/hello/main.cpp) is a whole one). A shell that owns
its loop - a game, an emulator, whose `owns_loop()` is true - is served from
`platform::pump_events`, the tools running on the UI thread as the loop pumps;
its window can be out of sight too (`tests/ui/agent_loop_app.cpp`).

An application that implements `ui::app` itself implements `ui::agent_app`
beside it - at least `agent_window()` and `agent_window_host()` - and keeps the
host:

```cpp
bool parse_command_line(const std::string_view command_line) override
{
	_agent = ui::agent_host::from_command_line(*this, command_line); // null where neither switch is given
	if (_agent) _agent->add(my_tool(), ui::agent_tier::read, true);
	return _agent && _agent->is_console();
}

int run_console_mode() override { return _agent->run_tool_once(); }
core::mcp::server_ptr agent_server() override { return ui::agent_server(_agent); }
```

It calls `_agent->started()` once `init` has made the window - from then on each
command run is counted and the tiers hold however a command is reached - and,
unless `options().presence` is `visible`, makes the window with
`frame_style::offscreen` and without the GPU. One that defers its window and the
work it loads until a tool needs them - Diffractor defers its index - answers
`make_agent_window`; `agent_window()` is null until then.

Every application documents its MCP server in its own `docs/mcp.md`:
configuration snippets for MCP clients, its permission tiers, the tools and
`ui_state` fields it adds beyond this document, example workflows and how to
test the session.

Every application tests its session with one line beside its target, driving it
as an agent does, with no window on the desktop ([Tests](#tests)):

```cmake
libdesktop_add_agent_test(myapp)
```

## Starting a session

A client starts the application and exchanges JSON-RPC over its pipes, one
message a line. GitHub Copilot reads its servers from
`%USERPROFILE%\.copilot\mcp-config.json`; a workspace's `.vscode/mcp.json` takes
the same entry under `servers`; Claude Desktop and Cursor take its `command` and
`args` under `mcpServers`:

```json
{
  "mcpServers": {
    "hello": {
      "type": "stdio",
      "command": "C:\\path\\to\\libdesktop_hello.exe",
      "args": ["-mcp", "-mcp-allow:capture"]
    }
  }
}
```

| Switch | Effect |
|--------|--------|
| `-mcp` | Serves the tools on stdin and stdout; the end of input ends the session |
| `-mcp-ui:none`, `offscreen` or `visible` | Where the window is. `none`, the default: out of sight, made by the first tool that needs it where the application waits until then, otherwise as it starts. `offscreen`: made at once, out of sight. `visible`: made at once, on the desktop |
| `-mcp-allow:<tiers>` | What the session may do beyond reading, comma-separated ([below](#what-a-session-may-do)) |
| `-tool:<name> name=value ...` | Calls one tool once, without a session ([below](#a-single-call-from-the-command-line)) |

A switch starts with `-`, `--`, or `/` where paths are Windows'; its name ignores
case. What `-mcp-ui` and `-mcp-allow` say that is not understood is reported by
`status` and in the log, never guessed at. Stdout carries only the protocol: the
log goes to its file, and messages for the client to stderr. Start with
`status`, then `help`.

## What a session may do

A session reads by default; the client's configuration, which is the user's,
grants more:

| Tier | Allows |
|------|--------|
| (none) | The session's own tools, the window's state, commands that change nothing outside the window, and cancelling a dialog or a menu |
| `write` | Changing files: `ui_act`, `ui_input`, an application's tools that write, and the commands, dialog buttons, check boxes, fields and menu rows that can change files, the clipboard or the system |
| `capture` | Pictures of the window and of the user's own: `screenshot`, and an application's tools that film or show the user's media; saving one over an existing file needs `write` too |
| `network` | Work that reaches the network on the session's behalf |
| `dev` | The developer's tools an application offers |
| `launch` | Opening another program, a folder or a web page on the user's desktop |

A tool the session may not use is not offered: `status` names each one withheld
and the tier that would allow it, and `help` topic `tiers` lists each tier's
tools. A command needs what the application declares (`agent_command::need`,
with why): `command_list` marks it, and `command_run` refuses one the session
may not run, and any that is `refused` outright - one that ends the session, as
Exit does, whose `user_may_run` leaves it to whoever watches a visible session.
The session offers what the menus show: a command not visible
(`command::visible`), or held by a hidden row's menu
(`agent_command::in_hidden_menu`, set by `agent_commands_of`), is neither listed
nor run. The tiers hold however a command is reached - a key, a toolbar button,
a menu row, a `ui_input` step - and the log says what was not run. A command
that opens a menu opens it; a row chosen from it needs what its own command
needs, or `write` where it has none. Without `launch`, nothing opens another
program, folder or web page, whatever asks (`platform::allow_agent_to_open`),
and the log says what was not opened.

## The window

A tool that needs the window makes it on first call, where the application
waits until then, with the work it loads. A window out of sight never shows on
the desktop or taskbar - on Windows it is cloaked; on Linux, where no display can
be reached, SDL's offscreen video driver draws it - yet it is drawn, laid out
and captured as one on the desktop is. In a Linux session with no display its
menus, context menus and tooltips are borderless windows of their own, out of
sight like it and placed where the popup would be
([platform.md](platform.md#windows-and-input)): they open, are listed, answered
and closed as on Windows. `window` sizes its client area, at which screenshots
are made, first restoring a minimized window, or a maximized one it is to size.

## Long work, waiting and dialogs

A call that starts long work answers within its `wait_s` seconds (50 by
default) with its result, or with its job and how far it has got. `job_wait`
waits again and answers with the result once finished; `job_cancel` stops the
job. A call whose client asked for progress hears it as the work reports it.

A dialog that asks, or a menu that opens, stops the input behind it, and a call
waiting on work it interrupts is answered at once with it: a dialog's title,
text, buttons, check boxes, fields and the rows of a list a search fills, or a
menu's rows level by level. Work that holds the window is waited out, whether
nothing shows or a dialog shows it under way, and a command that starts it is
answered once it has finished. `ui_state` shows the dialog in front and the open
menu.

`dialog_respond` answers the dialog in front: it fills fields by label - a date
as `yyyy-mm-dd hh:mm:ss`, a choice by one of its items - sets check boxes and
radio buttons by their text, chooses a list row by its text as a click does,
then presses a button by its text or cancels as Escape does; without `write` it
can only cancel. It finds everything the answer names before it touches
anything, so a wrong name changes nothing, then finds each control again as it
reaches it - typing in one field can take away those after it - passing over one
that has gone. `menu_respond` chooses a row by its text or its path from the
first level - `Sort by > Name` - or cancels the menu.

The dialogs listed are libdesktop's drawn ones (`ui::shown_dialogs`), the
application's own (`agent_dialogs`) and, last and in front, one the system puts
up while a call into it waits (Windows does, Linux does not): marked `system`,
read as a screen reader reads it and answered by its buttons alone
(`platform::system_prompts`). `wait_until_idle` waits until nothing the
application reports is busy, no dialog shows work under way and the window has
caught up; a system dialog ends the wait at once, since nothing settles until it
is answered.

## The tools

Each tool's description and input schema, from `tools/list`, are its reference.
A result is text for the model and, where it has structure, the same as JSON in
`structuredContent`.

| Tool | Tier | What it does |
|------|------|--------------|
| `status` | read | The application's name, version and build; the window's place, whether it is made and its size; what the session may do, the tools withheld, its jobs, the options not understood, and what the application adds |
| `help` | read | The overview, the tiers, and the application's own topics |
| `wait_until_idle` | read | Waits until the window has settled, or `timeout_s`, and says what is still busy |
| `diagnostics` | read | The version, the system, graphics, memory and what the application adds; the renderer's counters as `render` - painting, the GPU's frames and the software renderer's, as [render.md](render.md#what-rendering-costs) names them, summarised in the text - and the application's own as `counters` |
| `log_read` | read | The log's latest lines, those holding some text, or those since a mark |
| `job_wait`, `job_cancel` | read | Waits for a job again, or stops it |
| `window` | read | Makes the window, and sizes its client area or maximises it |
| `ui_state` | read | What the window shows, as the application describes it; its size, what is busy, the dialogs and the open menu |
| `ui_controls` | read | Everything the window offers now, each with an id, in the order Tab visits it |
| `ui_act` | write | Works one by its id with a user's input: `press`, `double_click`, `right_click`, `hover`, `drag`, `wheel`, `type` or `key` |
| `ui_input` | write | Acts out steps as a user would: `point`, `click`, `double-click`, `right-click`, `drag`, `wheel`, `type`, `text`, `press`, `key`, `key-down`, `key-up`, `hold`, `command`, `wait`, `settle` |
| `command_list`, `command_run` | read | The commands by name, and one run as its menu row, button or key would |
| `dialog_respond`, `menu_respond` | read | Answers the dialog in front, or chooses from the open menu |
| `coverage` | read | How often each command has run and each command's menu opened, and which listed controls have been used |
| `screenshot` | capture | A picture of the window with the menus and bubbles open over it, of the dialog in front, or of what shows on another screen |

`ui_controls` names each control, button, tab, menu title, link and drawn part,
the content itself, the dialog in front and the open menu's rows by place, kind
and text - `window/button/OK`, `panel/edit/Folder`, `menu/item/Sort by > Name` -
numbered where several say the same; an edit with no label before it is named
by its cue. Each says whether it can be used now and why not, its value or
whether it is checked, the command it runs and what that needs - or what it
needs itself, as a link in text (`ui::selectable_text`) needs `launch`, which
`ui_act` refuses a press on without, though not a drag over it or a right-click
- and its bounds:
in the window's client pixels, as its screenshot shows them, for everything in
the window - a pane's own offset by where the pane is - and in their own popup's
client pixels for a menu's rows and a dialog's controls.

`ui_act` gives one a user's input as the platform's own input to its window
(`ui::send_pointer` and its kin, [ui.md](ui.md#working-the-window-from-outside)),
so through whatever is in front: one scrolled out of sight is scrolled into view
first, a box is typed into as a user replaces what it holds, and a key is
pressed with the keyboard taken there first, as Tab takes it. It answers once
the window has caught up, or as soon as a dialog or menu opens. A shell lists
its content as a whole last, `window/content/content`, so content that draws
itself - a game's scene, an emulator's screen - can still be pointed into,
pressed, dragged, wheeled over and given the keyboard.

`ui_input` takes a step a line:

- `point` and `drag` take an anchor: `at <x> <y>`, fractions of the window from
  its top left; `presentation <x> <y>`, fractions of what the application shows
  on another screen; `control <id>`, as `ui_controls` names it; or
  `button <command>`. `click [ctrl] [shift]`, `double-click` and `right-click`
  act where the pointer is; `wheel up|down [<notches>]` turns there.
- `type '<text>'` replaces what has the keyboard - it presses `Ctrl+A` first, as
  a user retyping a box does - and `text '<text>'` types at the caret. In both,
  a `\n` in the text presses `Enter`.
- `key <key>` presses a chord (`ui::parse_key_chord`): `ctrl+`, `shift+` and
  `alt+` before a letter, a digit, a key's name - `enter`, `escape`, `space`,
  `tab`, `backspace`, `delete`, `insert`, the arrows, `home`, `end`, `page-up`,
  `page-down`, `apps`, `f1` to `f12`; `comma`, `period`, `slash`, `semicolon`,
  `quote`, `left-bracket`, `right-bracket`, `backslash`, `grave`, `minus` and
  `equals` or `plus`; `ctrl`, `shift` and `alt` alone; `pause`, `caps-lock`,
  `num-lock`, `scroll-lock`; `numpad0` to `numpad9`, `add`, `subtract`,
  `multiply`, `divide`, `decimal` - or the character a key types, `,` or `/`, or
  one Shift types, `?`, with Shift. Like `ui_act`'s `key`, it presses each
  modifier the chord names as a key of its own before the key and lets it go
  after, as a keyboard does, so a game or an emulator reading keys held sees
  Shift or Ctrl; a modifier `key-down` already holds is not pressed again.
- A game or an emulator reads keys held, not text: `key-down <key>` holds a key
  down, after the modifiers its chord names, each a key of its own, until
  `key-up <key>` lets it go; `hold <key> <seconds>` holds it that long; and
  `press '<text>'` types text as key presses on a US keyboard's keys
  (`ui::key_for_character`), each held a moment, Shift held for a character that
  needs it, with no text typed. Keys go down and up through the platform's own
  path (`ui::send_key_down`, `ui::send_key_up`), without repeating, and a key
  held is let go of as the steps end, however they end - done, cancelled, or
  ended by a dialog or menu.
- `command <name>` runs a command, `wait <seconds>` waits and `settle` waits for
  the window to settle.

Each step is given once the window has caught up with the one before; a dialog
or menu that opens ends them. An application can offer its own `ui_input` in its
place, as Diffractor offers its tutorial player.

`coverage` counts each command run and each menu opened, however reached - one
hidden since it ran included - and which controls `ui_controls` listed have been
used, by `ui_act`, `menu_respond` or any input that reached them
(`ui::on_control_used`), so a sweep that presses everything knows what it
missed.

## Screenshots

`screenshot` captures the window - or, with `target` `dialog`, the dialog in
front, or with `presentation`, what the application shows on another screen -
as drawn, on the desktop or out of sight (`platform::capture_window_surface`):
its client area alone, once the window has settled, waiting up to `settle_s`
seconds (10 by default). The menus, lists and bubbles open over it
(`frame::shown_windows`, each drawn by `frame::capture`, a bubble with its
alpha) are drawn where the user sees them unless `popups` is false; the picture
grows, checkered outside the window, to hold one that reaches past it, and the
result gives `window` and each of `popups` as rectangles in the picture.
`max_size` bounds the longer side: 1600 pixels for a picture returned, none for
one only saved. The picture is returned as a PNG unless it is saved and `image`
is false, and saved where `path` says, as PNG or a type the application encodes
by the path's extension (`agent_image_types`, `agent_encode`). PNG is
libdesktop's own, `platform::encode_png`
([platform.md](platform.md#audio-movies-and-images)); other codecs are
[libfiles'](https://github.com/ZacWalk/libfiles), which an application that
saves other types links. The Python client compresses again what it saves, so a
picture for a README is small on both systems ([below](#the-python-client)).

## The hooks

`ui::agent_app` asks the application what only it knows; each hook has an
answer for an application with nothing more to say. What a hook fills in -
`agent_command`, `agent_dialog`, `agent_element`, `agent_target`,
`agent_region` - has a default for every member, so a designated initializer
names only what it sets.

| Hook | What it answers |
|------|-----------------|
| `agent_info` | The server's name, version and guidance for the model |
| `agent_window`, `agent_window_host` | The main window, and the host that draws it |
| `make_agent_window` | Makes the window when a tool first needs it, where the application waits until then |
| `agent_help` | `help`'s topics beyond the overview and the tiers; one named `tiers` takes that topic's place |
| `agent_commands`, `agent_run`, `agent_open_menu` | The commands, by stable names, with what each needs and why; the outcome of running one; and where a command's menu opens when no button shows it |
| `agent_busy`, `agent_caught_up` | What keeps the window busy - loading, saving, working something out - and whether it has caught up with what was just done |
| `agent_update` | Brings the commands' states up to date before they are read |
| `agent_status`, `agent_window_status`, `agent_view` | What `status` adds for the application and for its window, and what the window shows, for `ui_state` and the acting tools' answers |
| `agent_facts`, `agent_counters` | What `diagnostics` adds |
| `agent_targets` | What the window offers, region by region, through `ui::agent_walk`: a host's elements, a control called by its purpose, one target named outright; by default everything the window's host draws |
| `agent_describe` | What an element of the application's own type is - a title, text, the label of what it holds, the command it runs, its parts, its list's rows; a hover describes its own command (`hover_bubble::command`) |
| `agent_dialogs` | The application's own dialogs, each with whether it only shows work under way and how it is cancelled |
| `agent_image_types`, `agent_encode` | The picture types a screenshot is saved as beside PNG, and the encoding of one |

The host's own readings serve the application's tools too: `read_form` reads a
panel as a dialog is read, `agent_form_answer` fills it in, `answer_when`
answers a call once a condition has held, `start_job` and `wait` run long work,
`run_child` runs a copy of the program as a job, `targets` lists what
`ui_controls` lists, and `command_refusal` says why a command is not run.

## A single call from the command line

`-tool:<name> name=value ...` calls one tool once, without a session, and exits.
Each value is read as the tool's input schema types it - a number, `true` or
`false`, a list split at commas, an object as JSON, or text; quote a pair whose
value has a space. What the tool reports as it works goes to stderr; its result
goes to stdout, as JSON where it has structured content, otherwise as text. The
exit code is 0 for a result, 1 for an error the tool reports, 2 for a call that
could not be made. A call from the command line may use every tier, since it
does only what it names; tools that need the window need a session.

## The Python client

[tools/mcp_client.py](../tools/mcp_client.py) is a client for any of these
applications, using only Python's standard library. From the command line it
starts an application with `-mcp`, makes the handshake, sizes the window, calls
tools in order with `name=value` arguments typed by each tool's schema, and
saves the pictures they answer with:

```powershell
python tools\mcp_client.py --exe build\release\libdesktop_hello.exe --size 960x600 --call screenshot path=hello.png
python tools\mcp_client.py --exe app.exe --allow write --call ui_act id=window/tab/Appearance --call ui_state
python tools\mcp_client.py --exe app.exe --allow write,capture --config vscode
python tools\mcp_client.py --repack docs\screenshot.png
```

`--allow` gives `-mcp-allow`, and `capture` for a screenshot where none is
given; `--ui`, `--args`, `--env`, `--timeout` and `--stderr` say how the
application starts and how long each call may take; `--list` lists the tools;
`--config` (`copilot`, `vscode` or `claude`, with optional `--name`) prints a
JSON snippet registering the executable as a stdio MCP server without starting
it. A screenshot's `path=<file>.png` is saved where the client runs, from the
picture the call answers with, at the window's own size. A PNG it saves is compressed
again unless `--no-optimize` is given - an alpha channel that leaves every pixel
opaque dropped, and its rows left as they are or each filtered as suits it,
whichever deflates smaller at zlib's best level, every pixel's colour as it was
- and `--repack` compresses PNG files again in place, without an application,
for pictures made otherwise.

As a module, `Session` is one application and its session, ended by the end of
its input when closed and killed only where it does not end in time:

```python
from mcp_client import Session

with Session("build/release/libdesktop_hello.exe", allow="write,capture") as session:
    print(session.call("status")["structuredContent"])
    session.call("ui_act", {"id": "window/tab/Appearance"}, check=True)
    session.screenshot("hello.png")
```

`call` answers with the tool's result and raises `ToolError` for the tool's own
error where `check` is true; `call_pairs` takes `name=value` pairs; `screenshot`
saves the picture, compressed again; `optimize_png` compresses any PNG. A call
not answered in time, or a session that ends, raises `McpError` with the last
lines the application wrote to stderr.

## Sweeping an application

[tools/agent_sweep.py](../tools/agent_sweep.py) presses every button of any of
these applications, out of sight. In each state it is given, it runs every
command the session may, opens every menu and submenu, right-clicks each kind of
thing `ui_controls` lists once per scope - an edit among them - and hovers each
button. It pictures each menu, dialog and view it reaches; flags a crash, a
hang, a tool's error, an error logged, a window that does not settle, a context
menu without cut, copy and paste at its top, a row with no name, a row twice, a
level too long to scan, and a bubble far from what it describes or over it; and
writes `report.md` and `report.json` beside the pictures:

```powershell
python tools\agent_sweep.py --out sweep --arg=-profile:C:\tmp\profile --arg=C:\tmp\photos app.exe
python tools\agent_sweep.py --states states.json --write app.exe
```

A states file lists states as
`{"name": ..., "steps": [{"tool": ..., "arguments": {...}}]}`, each entered from
a fresh session. Commands that need `write` run only with `--write`, given data
they may change; cut, copy and paste, and commands named like them
(`copy_path`, but not `copy_to_...`), only with `--clipboard`; what needs
`launch`, `network` or `dev` never runs. `--volatile FIELD` names a `ui_state`
field that changes by itself - a game's score, an emulator's screen text -
rather than by what the sweep did.

## Tests

`libdesktop_add_agent_test(target [NAME name] [ARGS ...] [LABELS ...] [TIMEOUT s])`
(`cmake/libdesktop_add_app.cmake`) registers a CTest test, labelled `headless`
unless asked otherwise, that runs [tools/agent_smoke.py](../tools/agent_smoke.py)
against any application: the handshake, the generic tools offered, the window
made out of sight and its controls listed, its commands named, a screenshot
decoded at the window's size, the renderer's counters showing it painted, and
the end of input ending the session with exit code 0. `ARGS` follow `-mcp` on
the application's command line; on Linux it runs on SDL's offscreen video
driver. Without Python 3.9 it registers nothing. By hand:
`python tools/agent_smoke.py --screenshot shot.png <program>`.

- `libdesktop-hello-agent` runs
  [tools/test_agent_session.py](../tools/test_agent_session.py) against
  examples/hello: `status`, `ui_controls`, `ui_act` pressing a check box and
  typing into a box, `ui_input`'s steps choosing a tab, a screenshot saved by
  the client and one by the application, each decoded as a PNG of the window's
  size, and the end of input ending the session.
- `libdesktop-ui-agent-loop` runs it against `tests/ui/agent_loop_app.cpp`, a
  shell whose own loop steps at 60 a second, its tools answered from
  `pump_events`: its steps counted, a button and a key that pause it, keys named
  by their punctuation and typed as key presses, a key held while it steps and
  let go of as the steps end, its content pressed, dragged and wheeled over, a
  screenshot, and its menus - its Game menu opened by `command_run` and by its
  title's `ui_act` press, its rows listed by `ui_state` and `ui_controls`, one
  chosen by `menu_respond` and the menu cancelled, and a context menu opened by
  a right click and chosen from. On Linux those menus are SDL's offscreen
  driver's stand-ins for popup windows ([The window](#the-window)).
- `libdesktop-mcp-client` tests the client alone: its typing of arguments and
  its PNG compression, pixel for pixel against a decoder of its own.

On Linux each runs on SDL's offscreen video driver. The ui suite tests the
switches, the tool arguments, the keys and the characters they type, and the
commands' names and which are offered; the core suite structured results and a
tool taken away; the platform suite `encode_png`.
