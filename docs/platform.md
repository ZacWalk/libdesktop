# platform

`platform` is libdesktop's top layer: the application and its loop, windows and popups, input, the system's services,
presentation, the accessibility providers and the agent's transport. Its prefix is `pf_`. It stands on ui, draw, sys and
base ([the layers](design.md#the-layers)). Windows has a backend of its own - Win32, Direct3D 11, DirectWrite through
draw's adapter, UI Automation - and Linux and macOS share SDL3's, with fenced Objective-C on macOS
([the platforms](design.md#the-platforms)). Its target is `libdesktop-platform`, alias `libdesktop::platform`, which
links those four layers publicly and `libdesktop::draw_native`, the system's text engines, privately. Each header's
comments are its reference.

## An application

An application is its state and three callbacks, and its `main` hands them to `pf_run`
([the run](../../dd/docs/apps.md#the-run) says what each is for). [examples/hello](../examples/hello/hello.c),
abbreviated:

```c
static const ui_app_def hello_tables = {.name = DD_STR("Hello")};
static hello_app app;

static dd_status app_start(void* ctx, const pf_start* start)
{
	hello_app* a = (hello_app*)ctx;
	const pf_window_desc desc = {.title = DD_STR("libdesktop hello"), .size = {640, 420}};
	dd_status status = pf_window_open(WINDOW_MAIN, &desc);
	if (status != DD_OK)
	{
		return status;
	}
	ui_window* w = pf_window_ui(WINDOW_MAIN);
	ui_window_set_slots(w, (ui_slot_list){hello_slots, sizeof hello_slots / sizeof hello_slots[0]});
	a->main.view.def = hello_def;
	a->main.view.count = (uint32_t)(sizeof hello_def / sizeof hello_def[0]);
	a->main.view.size = (uint32_t)sizeof a->main;
	return ui_window_set_view(w, SLOT_MAIN, &a->main.view, hello_heard, a);
}

int main(void)
{
	const pf_config config = {.name = hello_tables.name, .ui = &hello_tables, .alloc = sys_heap_allocator()};
	const pf_app callbacks = {.ctx = &app, .start = app_start};
	return pf_run(&config, &callbacks);
}
```

`pf_config` names the application and says how it runs. Zero is the default of every field but `alloc`, and the platform
copies what it keeps.

| Field | What it says |
|---|---|
| `name` | The name a person reads, at most `PF_NAME_MAX` (200) bytes, whose lower case is the stem of its files; with none the log has no file and the settings last the run |
| `app_id` | Wayland's app_id, X11's `WM_CLASS`, Windows' application user model id; the stem where empty |
| `args` | The command line, program first; the process's own where empty |
| `alloc` | Required: the platform makes every block from it ([memory and results](#memory-and-results)) |
| `ui`, `agent` | The ui's tables (`ui_app_def`); what the agent is told beyond the generic tools (`ui_agent_app`) |
| `steps_per_second`, `render`, `keep_running` | A game's fixed step; how windows are drawn ([drawing](#drawing-and-presenting)); a run that outlives its last window |
| `fonts`, `data_place`, `data_folder` | The faces ([text](#text)); where the files are kept ([the data folder](#the-log-the-settings-and-the-data-folder)) |
| `crash_reports`, `crash_notify_only`, `build_id`, `crash_notify`, `crash_ctx` | sys's crash reports, to the data folder or to `crash_notify` alone; none for an agent session or a run with no name |

- **`start`** opens the first window and starts the workers; anything but `DD_OK` ends the run without a loop - `stop`
  is called first, so a start that failed part way lets go of what it made - and `pf_run` returns 1. `pf_start` carries the command line less the renderer's switches, the name, and `agent`, set for
  `-mcp` or `-tool:`.
- **`step`** runs at `steps_per_second`, at most five at once - a stall is dropped, not caught up - and then each canvas
  that wants it hears `UI_EV_STEP`. `pf_step_rate` changes the rate from the loop's thread; 0 stops the steps.
- **`stop`** is called once in every run whose `start` was called, as the loop ends or as a failed start is undone,
  before any window still open is closed, so the application saves what it must - `pf_window_get`'s placement among
  it - and stops its workers.

Each is called on the loop's thread, never inside another, and may be null; everything else reaches the application's
views.

## The loop

`pf_run` is `pf_begin`, the loop and `pf_end`, whose exit code it returns, or 1 where `pf_begin` fails. On SDL the loop
is SDL's main callbacks, each iteration `pf_pump(0)` and a timer armed for `pf_core_wait_ms()`; on Windows,
`pf_pump(PF_WAIT_FOREVER)` until it answers false. The three are public for whatever else owns the thread: a test, a
tool, a host. One run at a time, on the thread that called `pf_begin`: the loop's thread (`pf_is_ui_thread`).

`pf_begin` refuses a second run (`DD_EXISTS`) and a configuration with no allocator or with a `steps_per_second` of
more than a billion (`DD_INVALID_ARGUMENT`). It reads
the command line, opens the log and the crash reporter, reads the crash guard, begins the backend, sets the locale
(`C.UTF-8` off Windows), makes the mailbox, the text engine, the rasteriser's threads (half the processors, at most
eight), the textures and any agent session, and calls `start`, undoing everything where that fails. Each pass of
`pf_pump`:

```text
events      the reports that waited for a callback to return, each to its window
backend     its own work: a file dialog's answer posted, Windows' lost device recovered
agent       the client's line, to the session
mailbox     every post, to every window's ui; what assistive technology asked, to its window
steps       the fixed steps that are due, then the canvases that want them
windows     each window, then each popup: its ui ticked where it asked to be woken, a frame drawn where one is
            owed, the accessibility tree told, the damage presented
reap        the windows closed in the pass destroyed, each view hearing it
menu        the system's menu bar told which window it serves, where the system has one
```

A report goes to its window as the backend takes it (`pf_core_event`) - input to its ui, a popup's to its owner's -
unless one of the application's callbacks is running, when it waits for the callback to return. `pf_pump(timeout_ms)`
returns at once inside a pass or a callback; otherwise it waits on the system for the shorter of `timeout_ms` and
`pf_core_wait_ms()` - 0 while anything waits or a window wants a pass, else the soonest of the next step, the session's
tick and each window's wake - then runs a pass. A window hidden, minimised or covered wants no pass for the frame it
owes, so a window opened hidden and not shown yet draws no frame. A due UI timer still wakes the loop and the window's
tick runs even while the window is hidden, minimised or covered. Nothing nests: a dialog is a surface or a thread of its own, and its
answer an event. While Windows runs its own move, size or menu loop, a 16 ms timer (`WIN_TIMER_ITERATE`) runs the passes
through `pf_core_iterate`.

`pf_quit(code)` ends the loop after the pass it is in, from any thread; so do the system's quit and, unless
`keep_running`, the last window's closing. `pf_end` calls `stop` while the windows are open, ends the session, closes
every window, gives back what the run took, clears the GPU's crash marker and closes the log last. Called inside the
loop - a callback of a pass, `start` or `stop` - it only asks the run to end, as `pf_quit` does, and the `pf_end` after
the loop ends it. The locks and the allocator the run lends other threads - the mailbox's, the log's queue's, the
agent's output - outlive the run's state, so a worker still posting as the run ends finds `DD_NOT_FOUND`, never a lock
wiped under it. Windows' `WM_ENDSESSION` waits for the session's end (`PF_SYS_SESSION_ENDING`) to be heard, even while a
callback holds the loop, so the application saves before the system ends the process.

## Windows

A window is the system's - a caption, a frame, a place on the screens - and one block of the platform's holding its
`ui_window` (`pf_window_ui`), whose slots the application fills. The application names its windows by keys of its
choosing: `pf_window_open(key, &desc)` answers `DD_EXISTS` for a key in use, `DD_NOT_FOUND` for an owner not open,
`DD_INVALID_ARGUMENT` for a popup's kind or none, and `DD_LIMIT` at sixty-four windows and popups.

- **Kinds.** `PF_WINDOW_APP` is a top-level window. `PF_WINDOW_DIALOG` stands over its owner - the first window where
  `owner` is 0 - with no taskbar button, closes with it, and is modal where it says. `PF_WINDOW_PRESENTATION` is
  borderless at the rectangle its placement gives and never takes the keyboard. `PF_WINDOW_POPUP` is the ui's alone
  ([below](#popups-and-dialogs)).
- **Flags** (`PF_WINDOW_*`): `DRAWN_CAPTION`, `FIXED_SIZE`, `MAXIMISED` (its placement is where it restores to),
  `HIDDEN` (until `PF_CMD_SHOW`), `OFFSCREEN`, `SOFTWARE` or `GPU` (a dialog or a presentation is drawn on the CPU
  unless it asks for the GPU), `NO_FOCUS`, `MODAL`, `ACCEPTS_DROPS`. A window is shown with its first frame, never
  empty; it is 960 by 600 logical units where no size is given, and an application's window at least 640 by 320.
- **Offscreen** is a real window the desktop never shows - cloaked on Windows, kept hidden on SDL - drawn, composed and
  captured as any, with no keyboard, no taskbar button and no screen, so its popups stay inside it. Tests open every
  window so, and an agent's session too unless the client asks to see them.
- **Placement.** An application's window opens where `desc.placement` says, fitted to the work area of the screen
  nearest it where it would reach no screen, be larger than that work area or show less of itself there than a caption's
  width and height; with none, in the middle of the primary screen's work area, no larger than it. `pf_window_get`
  reports where it is, for the application to save. Other windows are made where they are asked.
- **Closing.** The user's close asks the window's views (`ui_window_may_close`); `pf_window_close` closes it outright.
  Either closes it, its dialogs and its popups as the pass ends, each view hearing it, so a view may close its own
  window.
- **Requests** - the cursor, the pointer's capture, the input method's place - reach the system once for each change,
  and `pf_window_requests` reads them back. The pointer is captured from the first button pressed in a window until the
  last is released or the system takes it away, its points coming in the pressed surface's pixels.

### What each window's ui is given

The platform makes each window's `ui_window` over a `ui_host` it fills ([the host tables](design.md#the-host-tables)):

| Host | What the platform does |
|---|---|
| `text`, `font` | The run's text cache, and the window's faces at its scale and zoom |
| `now`, `invalidate`, `wake` | The clock; a frame owed; a wake at a time, which ticks the ui (`ui_window_tick`) |
| `popup_open`, `popup_move`, `popup_close`, `work_area` | Popups and dialogs as native windows, kept in the work area |
| `clipboard_set`, `clipboard_get`, `drag_out` | The system's clipboard; `pf_drag_start`, where the platform can drag out |
| `cursor`, `ime` | The pointer's shape; the input method's place and whether it is active |
| `access` | What the ui says changed, for the accessibility tree |
| `format_time`, `spelled`, `suggest` | A time as the user's locale writes it; the system's spell checker, where there is one |
| `texture_put`, `texture_drop` | The run's texture table (`pf_textures`) |
| `window_command`, `window_state` | The drawn caption's minimise, maximise or restore, and close; whether the window is active, maximised, full screen |

What the system reports goes to `ui_window_input`: the pointer, the wheel, keys and text, composition, focus, the size
and the scale, drags and drops, the close. The theme follows the system's appearance, dark or light, unless the
application's tables name one.

### Popups and dialogs

A menu, a list, a tooltip or a dialog of a window's ui is a surface of that window, which the platform makes a native
window of its own (`PF_WINDOW_POPUP`): a menu or a dialog takes the keyboard and a tooltip never does, a layered surface
has per-pixel alpha where the system has it (`PF_CAP_LAYERED`), and a popup takes its owner's offscreen and drawing
flags. Its input goes to the owner's ui with the surface's number, in the surface's pixels; it is drawn from the owner's
frame and closes with its owner.

### The drawn caption

A window opened `PF_WINDOW_DRAWN_CAPTION` has no system caption: its view draws one, and the platform answers the
system's hit test with `pf_window_hit`. A restored, resizable window's edges come first - nine logical units inside its
top and sides and six inside its bottom, the first and last twenty-four along each gripping its corners - then the ui's
(`ui_window_hit`), whose caption moves the window and whose maximise button, `PF_HIT_MAXIMISE`, has Windows' snap
layouts. `pf_window_titlebar_insets` says what the system draws over the client area: macOS's traffic lights.

## Input

A backend turns the system's messages into `pf_event`s for the loop (`pf_core_event`). Keys are Windows' virtual-key
codes everywhere: SDL's are mapped by what a key types where that is a Latin letter, a digit or a mark, else by where it
sits on a US keyboard. A double click is a press with `clicks` 2; the wheel is in notches of 48 logical pixels
(`pf_wheel_pixels`); one finger is the pointer, and two pan and pinch as the wheel and the wheel with Ctrl; a mouse's
side buttons are the browser's Back and Forward. A key the window took types nothing.

`pf_window_input` gives a window input as a person's would be, by the same path - for tests and an agent's session - and
says whether the window handled it (`PF_INPUT_HANDLED`) or it waits for the running callback (`PF_INPUT_DEFERRED`), at
most 64 reports and 8 KiB of their text (`DD_LIMIT`). `pf_key_down` and `pf_modifiers` are the keyboard as the loop has
seen it, for a game that reads its keys each step.

### Drags and drops

A drag from outside over a window opened `PF_WINDOW_ACCEPTS_DROPS` reaches its ui as it comes, moves and goes, with the
effects the source allows - all three where the system does not say, as SDL does not - or the one the keys held ask for:
Shift a move, Ctrl a copy, both a link. The ui says what a drop there would do (`ui_window_drop_effect`), which the
pointer shows where the system lets it, as OLE does. A drop is one `pf_paths_block` - files, text or addresses - handed
to the ui with its point, and the source is told the effect the ui chose; a source that allows none is refused first.
On Windows, add `PF_WINDOW_DROP_IMAGES` to `PF_WINDOW_ACCEPTS_DROPS` for copy-only PNG or DIB drops.
Files take priority. A picture has a non-null `ui_drop.image`, empty until drop. Its BGRA pixels are borrowed
only during the callback. An unanswered picture drop is refused. SDL offers files and text only.
`pf_drag_start` drags files, text or a picture out from the press that is down, where the system can
(`PF_CAP_DRAG_OUT`), and the ui hears how it ended as `UI_IN_DRAG_DONE`.

## The services

Each answers `DD_UNSUPPORTED`, its capability bit clear (`pf_capabilities`), for what the system has not got - never a
success it did not have.

- **The clipboard** (`clipboard.h`): text, files - copied or cut - PNG, pixels and HTML, read back as packed results or
  into the caller's pixels. A clipboard another program holds answers `DD_ACCESS_DENIED` after a few short retries,
  never a wait. SDL's offscreen driver keeps a clipboard inside the process. On Windows a picture's DIBs, and its PNG
  when the caller gave none, are rendered when a program first asks for them (`WM_RENDERFORMAT`), not as they are
  set, from a copy of the pixels the platform keeps; the run's end renders what is still owed
  (`WM_RENDERALLFORMATS`), so a paste after the program has gone still finds them.
- **File dialogs** (`dialogs.h`): `pf_file_dialog_show` shows an open, save or folder dialog over its window and returns
  at once, one at a time over each window on Windows and one at a time on SDL (`DD_LIMIT`). The answer is posted to
  the view that asked, with its token and generation, as a `pf_paths_block`: the paths and their filter
  (`PF_PATHS_FILES`), or `PF_PATHS_CANCELLED`. An answer the mailbox refuses is offered again on the passes after; one
  refused for good, or on every one of those passes, is dropped and the log says so. The run's end closes a Windows
  dialog still showing, as its Cancel would, waits a second for it, and drops its answer; one still showing on SDL is
  let go and its answer dropped. Either way the next run's dialogs are not refused for it. `pf_fatal` is the one message
  box that waits.
- **The system's prompts**: the message boxes the system shows over the application, listed, asked after and answered
  (`pf_system_prompts`, `pf_system_prompt_shown`, `pf_answer_system_prompt`) through MSAA on Windows, none on SDL;
  `pf_shell_delete_items` deletes or recycles through the shell, so that they can appear.
- **The shell** (`shell.h`): the taskbar button's progress and attention; a tray icon (`pf_tray_set`), whose click, menu
  and balloon are posted to a view as a `pf_tray_event`; keeping the machine awake; the spell checker, Windows'
  `ISpellChecker` and macOS's NSSpellChecker.
- **Audio** (`audio.h`): an output in its device's mix format, with the clock of what it has played; sounds, mixed in
  voices by fixed arithmetic that makes the same samples everywhere; streams of 16-bit blocks. WASAPI on Windows, SDL's
  audio elsewhere. On Windows the output that plays sounds and streams stops its device a second after the last of them
  and starts it for the next. An output on the default device follows it: when the system names another default, the
  output is lost and its owner opens it again, while the output that plays sounds and streams opens the new one itself.
  Its render thread holds no lock a writer waits on while it calls the system, and an open the system keeps waiting
  answers `DD_TIMEOUT` and leaves the thread to finish on its own.
- **Images** (`image.h`, any thread): decoding within budgets, to a size or a thumbnail, turned upright, cancellable,
  with progress; probes of the header alone; compound-document previews; the application's icon; PNG encoding. WIC on
  Windows; elsewhere SDL's PNG and BMP, and JPEG through libjpeg-turbo on Linux and ImageIO on macOS.
- **The system** (`system.h`): the appearance, high contrast, the screens with their work areas and scales, the refresh
  rate of a window's screen (`pf_display_hz`), idle time, the caret's blink, a wall-clock date in the system's short
  form; the renderer's device for a video decoder (`pf_gpu_device`, Direct3D 11 on Windows, none on SDL) and its name
  for people to read (`pf_gpu_description`); and the session's reports (`PF_SYS_*`) - sleep, the screen locked, the
  session ending, devices, screens, the appearance, a device lost - to the one listener `pf_system_listen` names.

## Drawing and presenting

`pf_tone_mapper_apply` converts 8- or 10-bit 4:2:0 through a colour cube on a worker's own Direct3D 11 compute
device. It reads back opaque pixels for the layer rasteriser, independent of window presentation. A worker reuses
one mapper across frames. Without compute support (including SDL) the caller converts in software.

A window's ui draws each frame as a layer for each view (`ui_window_frame`), which the platform keeps, draws again over
their damage on draw's rasteriser and composes as [drawing](design.md#drawing) says. Each surface - the window and each
popup - is a short list of its layers' pictures, which the backend shows ([the platforms](design.md#the-platforms))
through one device for every window, refusing a software one - WARP, llvmpipe, SwiftShader - since the rasteriser is
faster. On Windows, Direct3D 11 composites the ground and the layers, uploading only changed pixels.

`pf_video_surface_create` publishes a progressive NV12 or P010 decoder slice. An even-sized SDR frame stays
planar: the decode device copies the slice into a shared keyed texture, and the renderer copies that texture once
into reusable NV12/P010 views sampled by its final YUV shader. HDR and an odd-sized frame use the existing compute
path, including its optional HDR cube, and share RGBA instead. The device textures, shared handles, synchronization
objects, shader pipeline and render-side views are pooled by decoder dimensions and format; each immutable frame
holds one entry until its final owner lets it go. An entry idle for two seconds goes when another video needs one,
and all of them go with the last frame, so a closed video keeps no video memory. A device that cannot share or sample
the planar formats takes the RGBA path for SDR too. A keyed mutex hands the producer's completed picture to each
reader without waiting for presentation.

`pf_video_surface_set_frame` keeps the owner alive in the texture table. The first opaque, square-cornered video
image outside a nested group is drawn through a clipped opening in the layer. Subtitles and controls stay above it.
Unchanged overlay commands and texture versions need no new upload. Screenshots and software rendering convert a
device picture to opaque CPU pixels on first demand. Failed device imports fall back to ordinary frame pixels.

A list the shaders cannot draw, or a picture past the
device's largest texture (16384 pixels a side at feature level 11, 8192 below), is drawn by the rasteriser over the
frame's damage into the window's surface, and only what the back buffer lacks is copied to it. A window whose GPU
present failed draws on the CPU until it has another size or there is another device; one larger than the device's
largest texture is never given to it. Without a GPU a layered popup is shown by `UpdateLayeredWindowIndirect`. SDL_GPU
blits the rasteriser's frame, so what is shown is its picture to the bit; without a GPU, as on SDL's offscreen and dummy
drivers, the rasteriser draws into the window's surface. Each layer's pixels, SDL's canvas and SDL_GPU's texture grow
with the window and are kept as it shrinks, until it is less than a quarter of what they hold, so a resize does not
remake them at each step; SDL_GPU uploads only the damage. A swapchain with no image free does not wait for the
display: the frame is offered again a few milliseconds later, so one window waiting for its vsync holds up no other.
Where SDL_GPU fails a window draws on its surface and tries the GPU again one, two, four and eight seconds later, and on
the CPU for good after a fifth failure or a device lost.

If recording or drawing a frame is refused, the window schedules a delayed retry that records its drawable layers
whole. Ordinary frames still redraw only changed layers and do not postpone the retry.

`PF_RENDER_SOFTWARE`, `PF_WINDOW_SOFTWARE` and every agent session draw on the CPU alone, for the same pixels on every
machine. A window nobody can see takes no frame until it can be seen. Under `PF_RENDER_SOFTWARE_DEFAULT` the run takes
[the renderer's switches](../../dd/docs/apps.md#rendering) before `--` out of `start`'s arguments, the last winning -
`-gpu` or `--gpu` for `PF_RENDER_AUTO`, `-cpu` or `--cpu` for `PF_RENDER_SOFTWARE` - and they never override a software
window, an agent session or the crash guard.

A device lost is told to the application once (`PF_SYS_GRAPHICS_DEVICE_LOST`) and loses nothing shown, the layers'
pixels being the platform's. Windows makes a new device at most twice in a run, five seconds apart at least; past that,
as on SDL, the run goes on on the CPU.

**The crash guard** (`pf_guard.c`) keeps a run that crashed in a driver from crashing the next: a marker in the
settings - section `crash`, name `gpu_render_active` - is set before the GPU is first made and cleared by its first
frame presented, and a device lost beyond use leaves it set. A start that finds it set draws on the CPU, says so in the
log and clears it at a clean end. Hardware decoding's marker (`hw_decode_active`, through `sys_guard_*`) is a decode
crash, never taken for the GPU's. An agent session reads and writes no marker.

## Text

One draw text cache and one glyph atlas serve the run (`pf_text.c`) over the system's engine - DirectWrite, Pango,
CoreText - and `pf_text_cache` lends the cache to the application. Each window's faces are made at its scale and zoom
from `pf_fonts.size` (16 pixels where it is 0): the body that size, the small 5/6 of it, the title 3/2, the largest 9/4,
the code 4/5, the icons 11/10 and the small icons 11/16; the Markdown headings are the code face's size plus 12, 8 and 4
logical units, in its family. A family is a CSS list, resolved once to the first the system has: `Calibri, Segoe UI`,
`Consolas, Cascadia Mono` and `Segoe Fluent Icons, Segoe MDL2 Assets` on Windows; `Calibri, Carlito, Sans` and
`Consolas, Monospace` on Linux; `Helvetica Neue` and `Menlo` on macOS. An icon font the application gives
(`pf_fonts.icon_font`) must outlive the run.

## Accessibility

Once assistive technology asks for a window - UI Automation's `WM_GETOBJECT` on Windows - the loop hands its provider
the window's snapshot (`ui_window_snapshot`) after each change the ui reports - structure, focus, a name or a value
([accessibility and the agent](design.md#accessibility-and-the-agent)), not after a frame that changed only pixels - and
the provider raises what differs from its last generation as UI Automation's events. A snapshot that says what the last
generation says - the same records, strings, places and focus, a number only where a node holds a range - is dropped and
the generation kept. A changed one is compared position by position first, and only nodes that moved are matched by
key; a client's hit test walks the tree pruned by each subtree's bounds rather than every node. What a client asks -
invoke, toggle, a value, focus - is posted (`pf_access_post`) as a `ui_action` and done at the next pass by
`ui_window_act`, never inside the call. SDL has no provider, and `PF_CAP_ACCESSIBILITY` is clear there.

## Agent mode

Every application serves agent mode with no code of its own ([agent mode](../../dd/docs/apps.md#agent-mode));
[mcp.md](mcp.md) has the switches and the session. `pf_begin` makes ui's session (`ui/agent.h`) before `start`, over a
host table of the platform's (`pf_session.c`) - the windows and their input, screenshots, the pump, the log. The
transport (`agent.h`, `pf_agent.c`) claims the standard streams: a thread reads the client's lines and wakes the loop,
which hands each to `ui_agent_line`; standard output carries the protocol alone; the end of input is `ui_agent_ended`.
The loop ticks the session after each pass and wakes for the tick it asks for next. Where `start` calls `pf_quit`,
neither a session nor a `-tool:` call is served, and that exit code is kept.

## The log, the settings and the data folder

The platform owns what is named from the application, so everything in a run writes one log and reads one store.

- **The log** (`pf_log()`, any thread), opened first and closed last: `<stem>.log`, the last run's kept as
  `<stem>.previous.log`, beside the program where that is writable (not on macOS), else in the data folder; with no
  name, no file. An agent's session hears every line, other threads' through a queue of 64.
- **The settings** (`pf_settings()`, any thread): the registry key `Software\<name>` where it exists on Windows, else
  `<stem>.ini` in the data folder; in memory for the run with no name or where the store cannot be opened. An agent's
  session keeps what it sets in memory, so the user's next start finds nothing changed.
- **Where they are kept** (`data_place`): the system's places (`PF_DATA_SYSTEM`); beside the program with no registry
  (`PF_DATA_BESIDE_PROGRAM`, a portable application's); or in `data_folder`, an absolute path made with its parents
  (`PF_DATA_FOLDER`). `pf_begin` refuses a place that is none, a folder missing or relative, or a folder given to
  another place (`DD_INVALID_ARGUMENT`); a folder that cannot be made or written leaves the log without a file and the
  settings in memory.
- **The data folder** (`pf_app_data_folder`, any thread): sys's (`sys_app_data_folder`) - `%LOCALAPPDATA%\<name>` on
  Windows, `<stem>` in `$XDG_DATA_HOME` or `~/.local/share` on Linux and in `~/Library/Application Support` on macOS -
  or the folder `data_place` names; `DD_NOT_FOUND` with no name or no run, `DD_TOO_SMALL` for storage too short.

## Memory and results

The shapes are [memory.md](../../dd/docs/memory.md)'s. Everything the platform makes comes from the application's
allocator (`pf_config.alloc`, which `pf_allocator()` lends during the run), which any thread may call
([the run](../../dd/docs/apps.md#the-run)):

| What | Where it lives |
|---|---|
| The run: windows, mailbox, pass arena, text cache, glyph atlas, textures | Made by `pf_begin`, given back by `pf_end` |
| A window, a popup or a dialog | One block: the loop's record, the backend's (`pf_native_size`) and a window's `ui_window`, made as it opens and given back when it closes |
| A view's layer, a surface's composite | Pixels kept between frames, given back when the view, the surface or the window goes |
| A drop, a file dialog's answer | A `pf_paths_block`, the view's for the call |
| A posted block | The poster's, then the platform's once posted ([posted work](#posted-work)) |
| The clipboard's text, HTML, files and PNG; a decoded picture; an encoded PNG | The caller's `dd_pack` - its buffer, then its allocator - with its scratch arena |
| The clipboard's pixels | The caller's memory, sized by `pf_clipboard_image_size` |
| A picture set on the clipboard (Windows) | A copy, from the run's allocator, kept until each format is rendered, another program empties the clipboard, or the run ends |
| The system's prompts; an audio output, sound or stream | One block each, from the allocator the caller passes |
| The agent's session, its arena, the transport's two line buffers | The run's allocator |

The process heap holds what the system decides the end of, in five fenced files that say why
([fenced files](../../dd/docs/c.md#the-operating-system-and-fenced-files)): OLE's drag objects (`drag_win.c`), the UI
Automation elements clients release on threads of their own (`access_win.c`), a file dialog's job, which may be answered
after the run (`dialogs_win.c`), an audio output's open, which may be answered after its opener stopped waiting
(`audio_output_win.c`), and the context of the thread that reads agent mode's input, which may outlive the run
(`win_stdio.c`). No source calls the C runtime's allocator
([the `alloc-sites` check](../../dd/docs/build.md#the-checks)).

A key not open, or a call with no run, answers `DD_NOT_FOUND`; a service the system has not got, `DD_UNSUPPORTED`; a
packed result too large for the caller's buffer and allocator, the pack's status
([results](../../dd/docs/memory.md#results)).

## Threads

The rules are [threads.md](../../dd/docs/threads.md#the-rules)'s, and [design.md](design.md#threads) lists libdesktop's
threads and how each hands over its work. The platform is for the loop's thread where a header does not say otherwise,
and `pf_pump`, `pf_end`, `pf_window_open`, `pf_step_rate` and `pf_system_listen` check it (`LD_CHECK`). Any thread may
call `pf_quit`, `pf_post`, `pf_post_owned`, `pf_post_block`, `pf_access_post`, `pf_log`, `pf_settings`, `pf_app_data_folder` and the
image service; audio's calls are for the thread that opened the handle or feeds the output. Within the platform:

- **A file dialog's answer**: Windows' dialog thread, one for each dialog showing, stores it in its job and wakes the
  loop; SDL's dialog callback stores it likewise. The next pass packs it (`pf_paths_pack`) and posts it with
  `pf_post_block` (`win_dialogs_pass`, `sdl_dialogs_pass`), and a refused post leaves it for the passes after. While a
  Windows dialog shows, the system joins its thread's input to its owner's, so a long pass on the loop's thread slows
  the dialog's typing and clicks too.
- **A drag out**: Windows runs `DoDragDrop` on the loop's thread, which holds the press's capture. `pf_drag_start`
  posts the sink a message, dispatched outside any pass, and while OLE's loop waits for the user a timer runs the
  platform's passes, as a system move loop's does. The next pass after it returns ends the source window's press and
  reports the result without a posted message. Closing that window discards its result.
- **UI Automation's clients** ask from other processes, and COM brings their calls to the loop's thread while it waits
  or pumps. The provider still reads its generation of the tree under a lock and posts what they ask, so nothing in it
  depends on the thread.

### Posted work

A worker never touches a view's block ([posting](../../dd/docs/threads.md#posting)): it posts the view a token, which
says what the result is, and the generation the work is for - the view's `ui_view.generation` when it asked.

- `pf_post(view, token, generation, payload)` copies up to `PF_POST_PAYLOAD` (64) bytes.
- `pf_post_owned(view, token, generation, payload, discard, ctx)` is `pf_post` for a payload that owns something - a
  block, a handle, a reference. With `DD_OK` it is handed over exactly once: the view hears it, or `discard(ctx, token,
  payload)` is called on the loop's thread where no window shows the view or the run ends first.
- `pf_post_block(view, token, generation, block)` hands over a packed block whole - a listing, a decoded picture - made
  from `pf_allocator()`. With `DD_OK` it is the platform's, given back on the loop's thread whether the view heard it or
  not; with any other status it is still the caller's.

Neither waits for the loop: the mail goes into the mailbox under its lock, and the loop is woken. The mailbox starts
with room for 1024 posts and 256 KiB of payloads and grows, its arrays made outside the lock, while a long callback or a
native dialog holds the loop up, to `PF_MAILBOX_MAX` (1048576) posts and 64 MiB: `DD_LIMIT` past that, `DD_NO_MEMORY`
where the growth is refused, `DD_INVALID_ARGUMENT` for a null view or block or a payload too long, `DD_NOT_FOUND` with
no run.

Each pass takes everything posted (`pf_mailbox_drain`) and offers each post, in the order made, to the windows' uis in
turn (`ui_window_post`) until one answers that its view heard it. Each ui compares the address with the views it shows:
the view shown hears `UI_EV_POSTED` with the token, the payload - a block's bytes - for the call, and the generation,
which it compares with its own to drop the work of a showing since ended; where no ui shows it the post is dropped, so a
view since closed, its block freed, is safe to name. A block is given back after, heard or not, and an owned post no
view heard is discarded; one still waiting when the run ends is given back or discarded by `pf_end`.

## The backends

What a backend has is `pf_capabilities()`'s bits (`PF_CAP_*`). On SDL, `GPU`, `FILE_DIALOGS`, `TRAY` and
`TASKBAR_PROGRESS` also need a video driver that is not headless.

| Bit | Windows | SDL |
|---|---|---|
| `POPUPS`, `LAYERED`, `DRAWN_CAPTION`, `CLIPBOARD_FILES`, `CLIPBOARD_HTML` | Always | Always |
| `DARK_CAPTION` | Always | macOS |
| `GPU` | A hardware device made, where the GPU is allowed | The same, not lost |
| `CLIPBOARD_IMAGES` | Always | Where SDL writes and reads PNG |
| `DRAG_IN`, `DRAG_OUT` | Where COM started | In always; out on macOS |
| `FILE_DIALOGS` | Where COM started | macOS; Linux where `zenity --version` answers |
| `TRAY` | Always | macOS; Linux where GTK 3 and an app indicator library load |
| `TASKBAR_PROGRESS` | Where `ITaskbarList3` is made | Always |
| `NOTIFICATIONS`, `ACCESSIBILITY` | Always | Never |
| `AUDIO` | Where there is a default playback device, asked once | Where SDL's audio opens |
| `SPELLING` | Where `ISpellChecker` has the language or en-US | macOS |
| `GLOBAL_MENU` | Never | macOS |

### Linux

`src/platform/linux/os_linux.c` gives SDL what is Linux's: the arguments from `/proc/self/cmdline`; Pango's text over
fontconfig; SDL's `offscreen` driver for a session with no screen; the wheel turned back to its own direction where SDL
follows the desktop's; copied and cut files in GNOME's, MATE's and KDE's types and as `text/uri-list`; the window's icon
from the embedded `app-icon.bmp`; file dialogs through the desktop portal or zenity. X's `BadWindow` for a window SDL
has destroyed is ignored. It has no dark caption, accent colour, high contrast, title bar insets or dragging out.

### macOS

`src/platform/macos/os_macos.c`, with the fenced Objective-C of `appkit_macos.m` and `image_macos.m`, gives SDL what is
macOS's: the arguments from `_NSGetArgv`; CoreText's text; SDL's `dummy` driver for a session with no screen, its
offscreen driver needing EGL; natural scrolling followed; the caption's appearance (NSAppearance), the accent colour and
high contrast; the traffic lights as the title bar's insets; the tray as an NSStatusItem; dragging out through AppKit's
dragging session; the system's menu bar, whose entries reach the loop as `PF_EV_MENU`; NSOpenPanel and NSSavePanel. A
window has no icon of its own: the Dock shows the bundle's.

## Using it

An application builds libdesktop from the sibling checkout or the pin through dd's dependencies
([dependencies](../../dd/docs/build.md#dependencies)), as potato does:

```cmake
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
dd_dependency_arguments("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json" libdesktop acquisition)
FetchContent_Declare(libdesktop ${acquisition})
FetchContent_MakeAvailable(libdesktop)
```

Under another project the seven layers' targets are `EXCLUDE_FROM_ALL`, built as the application needs them, and
libdesktop's tests are the top-level build's alone. The backend follows the system (`LIBDESKTOP_BACKEND`): `win` on
Windows, `linux` and `macos` over SDL; any other system stops the configuration. CMake 3.21 at least.

### libdesktop_add_app

`cmake/libdesktop_add_app.cmake` declares an application, as potato's is:

```cmake
libdesktop_add_app(potato
    SOURCES     ${pt_core_sources} src/pt_main.c
    ICON        src/res/potato.ico
    DESCRIPTION "Potato browser"
    OUTPUT_NAME potato-64
    EMBED       src/res/test.htm src/res/FluentSystemIcons-Resizable.ttf
)
```

| Argument | What it gives |
|---|---|
| `SOURCES` | The application's sources; required |
| `CONSOLE` | A console program: Windows' console subsystem, no macOS bundle |
| `OUTPUT_NAME`, `DESCRIPTION` | The executable's name and description; the target's where not given |
| `VERSION` | The version in the generated manifest, the version information and the bundle: `PROJECT_VERSION` where not given, else 0.0.0.0 |
| `COMPANY` | The company in Windows' version information |
| `ICON` | Windows' `.ico`, the program's icon; the folder it is in holds the artwork below |
| `ICON_BITMAP` | The artwork, else the `app-icon.bmp` beside `ICON`, embedded as `app-icon.bmp` unless `EMBED` names one: what `pf_image_app_icon` decodes, and Linux's window icon |
| `ICON_ICNS`, `BUNDLE_ID` | The bundle's icon, else the `app-icon.icns` beside `ICON`; its identifier, `org.libdesktop.<target>` where not given |
| `MANIFEST` | Windows' manifest: made from `cmake/app.manifest.in` where not given, none for `NONE`, else the file named |
| `EMBED` | Files compiled into the program, each read by its file name |

It links `libdesktop::platform`. On Windows it adds a resource script with the icon and the version information and,
unless `CONSOLE`, makes a `WIN32` program entered at `mainCRTStartup`, so `main` serves both; on macOS, unless
`CONSOLE`, a bundle from `cmake/Info.plist.in`. `EMBED`'s files are compiled into
`generated/<target>/embedded_resources.c`, each followed by a NUL it does not count, and registered before `main` runs,
so `sys_resource_bytes` and `sys_resource_text` read them on every backend; a file named and missing stops the
configuration.

`libdesktop_add_agent_test(target)` registers a test of an application's agent session ([tests](mcp.md#tests)).
`tools/iconlib.py` draws and writes an application's icons - `.ico`, `.icns`, `.png`, `.bmp` - with Python's standard
library alone.

### What a build needs

- **Windows**: the Windows SDK, whose newest `fxc` compiles the shaders in `src/platform/win/shaders/` - without
  it the configuration stops - and the cursors in `src/platform/win/res/`, which become C arrays (`pf_cursor_<name>`).
- **macOS**: AppKit, Foundation, ImageIO and CoreGraphics; the Objective-C compiles with ARC.
- **SDL3** 3.4.22, off Windows: a release archive pinned by SHA-256 in `cmake/dd-dependencies.json`, built static by
  `cmake/sdl3.cmake` with its GPU API and without the camera, haptics, HID, joysticks, sensors or power; a project that
  has made `SDL3::SDL3-static` already gives that.
- **JPEG**: `LIBDESKTOP_JPEG_TARGET` names a CMake target to link for it, defining `LIBDESKTOP_STATIC_JPEG` - Diffractor
  and ImageWalker give `libfiles::jpeg`. Without it Linux compiles against the system's headers and loads libjpeg-turbo
  at run time, and macOS decodes with ImageIO.

**Linux** needs the packages the CI installs on Ubuntu 24.04: SDL's video and audio, Pango, fontconfig and FreeType
(found by pkg-config), web's libcurl (7.85 at least) and libjpeg-turbo's headers.

```sh
sudo apt-get install -y ninja-build pkg-config libpango1.0-dev libfontconfig-dev libfreetype-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
  libxkbcommon-dev libwayland-dev wayland-protocols libegl-dev libgl-dev libgles-dev libdrm-dev \
  libgbm-dev libdecor-0-dev libdbus-1-dev libudev-dev \
  libpulse-dev libasound2-dev libpipewire-0.3-dev libcurl4-openssl-dev libjpeg-turbo8-dev
```

## Writing a backend

A backend is a folder of fenced files that defines what `backend.h` declares; the loop is shared, so that is the whole
of a port, and the Windows files are the worked example.

- **The run.** `pf_native_begin_run` fills `pf_native_begin` - the default families and the optional hooks: the PNG
  encoder, the title bar's insets, the system's menu bar, its own work in each pass, the locale's times.
  `pf_native_args` is needed before anything is begun, and `pf_native_wake` is called from any thread.
  `pf_native_run_loop` runs a loop where the system calls the application, or answers `DD_UNSUPPORTED` for `pf_run`'s; a
  loop of the system's own runs passes through `pf_core_iterate`.
- **Windows** are made hidden in the window's block (`pf_native_size`), and told their title, bounds, commands, cursor,
  capture, input method, dark caption and enabled state.
- **Presenting**: `pf_native_present(native, frame, &presented)`, with `pf_frame_raster` the CPU path. A frame nobody
  can see is no error: `*presented` is false, and `PF_EV_EXPOSE` follows once it can be seen.
- **Reports** go to `pf_core_event` on the loop's thread; a drop comes with the effects the source allows (0 where the
  system does not say) and is answered with the effect the ui chose. A drawn caption's hit test asks `pf_core_hit`.
- **The GPU's guard**: `pf_core_gpu_arm` before the device is first made, `pf_core_gpu_confirm` at its first frame
  presented, `pf_core_gpu_release` where the GPU is not used and nothing faulted, and `pf_core_gpu_fail` where the
  device is lost beyond use; the backend reports a lost device once itself, as `PF_SYS_GRAPHICS_DEVICE_LOST`.
- **The services** answer `DD_UNSUPPORTED`, their bits clear, until they are written; what fails out of the
  application's sight is a line in `pf_log()` under the backend's own context.

## Tests

`libdesktop_platform_tests` (`cmake/platform_tests.cmake`) is one C program on the dd runner
([the runner](../../dd/docs/testing.md#the-runner)), from `tests/platform/` and its backend's folder, `win/` or `sdl/`.
Each suite, `platform_<name>`, is a CTest test of its own, `libdesktop-platform-<name>` with `-` for `_`, labelled
`libdesktop-platform` and `headless`, with five minutes to run. Every window is offscreen - on SDL, on the drivers CTest
sets where `SDL_VIDEODRIVER` is not set already, with dummy audio and, on Linux, a session bus address that opens
nothing - and a test waits for what is bound to happen by pumping the loop, at most a minute (`PT_PATIENCE_MS`), never
for a fixed time. Files are made in a folder of the run's own (`tests/sys/sys_test_temp.h`), and the application's
allocator is the test's tally, so a leak fails the test. The `services` and `agent` suites start the program again as a
child, and `services` and `win` hold CTest's `libdesktop-clipboard` lock.

| Suite | What it holds the platform to |
|---|---|
| `platform_loop` | The run and its misuse, the exit code, the renderer's switches, steps, the system's reports, the log, settings and data folder in each place, the crash guard, the insets, the menu bar |
| `platform_post` | Posts from other threads, to a view not shown, with the generation, in order with input; blocks handed over, unheard and refused; the mailbox's growth |
| `platform_data` | Text, bytes and paths packed into a buffer and from the allocator, too small, each allocation refused |
| `platform_window` | Commands, full screen, placement, the least size, a dialog's owner, a presentation, several windows, the dark caption, popups |
| `platform_ui` | The wiring through a minimal view: input, the input method, the cursor, drags and drops, capture lost, timers, steps, the theme, the host, the drawn caption, accessibility's actions |
| `platform_present` | The pixels against the rasteriser, blending, damage, resizes, a window nobody sees, screenshots, textures |
| `platform_services` | The clipboard's formats and another process's clipboard, the taskbar, the tray, dragging out, spelling, a file dialog's answer the mailbox refuses, keeping awake, every call outside a run |
| `platform_audio` | The mixer against its golden data in every format; the devices, an output's format, clock and room, a stream, bad input |
| `platform_image` | PNG with alpha and a colour key, BMP's alpha, JPEG turned upright, probes, reductions, damaged files, encoding, the icon, workers, each allocation refused |
| `platform_agent` | The transport's lines, standard output kept to the protocol, the client's end, one session at a time, a `-tool:` call |
| `platform_guard` | The marker left set, a decode crash, a run that asks for the CPU, an agent session, the GPU released |
| `platform_win`, `platform_sdl` | The system's messages or events: input, the hit test, scale, commands, cloaking, the window's icon, the clipboard's bytes, the file dialogs, an audio output's open and its default device |
| `platform_win_gpu`, `platform_sdl_gpu` | The GPU's pictures against the rasteriser, a software device refused, a device lost, Windows' recovery, the guard end to end |
| `platform_win_image`, `platform_sdl_image` | WIC's TIFF, GIF and compound previews, COM apartments; SDL's refusals, CMYK JPEG, damaged files |
| `platform_win_uia`, `platform_sdl_access` | UI Automation's tree, an unchanged frame keeping it, its hit test, its actions, focus and stale elements; SDL's answer that it has no provider |

Beside them, `libdesktop-platform-embed` runs `libdesktop_platform_embed_tests`, a `CONSOLE` program of
`libdesktop_add_app`'s that reads back what it embeds from `tests/platform/embed/`, and `libdesktop-icon-tools` runs
`tools/test_iconlib.py`; the agent's tests over examples/hello are [mcp.md's](mcp.md#tests). One suite runs alone as:

```powershell
.\build\debug\libdesktop_platform_tests.exe "platform_post.*"
```

A test that would change the machine beyond the run's folder runs only where its variable is set, to anything but empty,
`0` included ([what a test may touch](../../dd/docs/testing.md#what-a-test-may-touch)):

- `LD_TEST_CLIPBOARD_TAKEOVER`: the live clipboard's round trips, which put back what it held; without it they use a
  clipboard of the process's own.
- `LD_TEST_FILE_DIALOGS`: the file dialogs shown and answered; the common dialog keeps its size in the user's registry.
- `LD_TEST_TRAY_ICON`: the tray icon, with its balloon.
- `LD_TEST_SPELLING_USER_DICTIONARY`: a word added to the user's dictionary and taken back out.

The backends' seams for tests are in `win_internal.h`, `sdl_internal.h`, `services_sdl.h` and `backend.h`. Under
LeakSanitizer on Linux, `tests/platform/sdl/lsan.supp` and `os_linux.c`'s `__lsan_default_suppressions` name the two
leaks that are not the platform's: fontconfig's state, and the block PulseAudio's thread leaves.

## Where this lives

- **Headers**: `include/libdesktop/platform.h` and `include/libdesktop/platform/`, whose `backend.h` is the seam a
  backend implements.
- **The loop**, in `src/platform/`: the run (`pf_core.c`), windows (`pf_window.c`), reports (`pf_event.c`), the mailbox
  (`pf_mail.c`), each window's ui and host (`pf_ui.c`), presenting (`pf_present.c`), text (`pf_text.c`), the log and the
  settings (`pf_log.c`), the crash guard (`pf_guard.c`), the agent (`pf_session.c`, `pf_agent.c`), packed results, the
  menu bar, images and the mixer (`pf_data.c`, `pf_menu.c`, `pf_image.c`, `pf_audio_mix.c`), and the loop's state
  (`pf_internal.h`).
- **Windows**: `src/platform/win/` - the run (`win_core.c`), windows (`win_window.c`, `win_wndproc.c`), Direct3D
  (`win_d3d.c`, `win_present.c`), UI Automation (`access_win.c`, `uia_provider_win.c`), a file for each service,
  `shaders/` and `res/`.
- **SDL**: `src/platform/sdl/` - the run (`sdl_core.c`), events (`sdl_events.c`), windows (`sdl_window.c`), SDL_GPU
  (`sdl_gpu.c`, `sdl_present.c`) and a file for each service - with each system's own in `src/platform/linux/` and
  `src/platform/macos/`.
- **Build**: `cmake/platform.cmake`, `sdl3.cmake`, `libdesktop_add_app.cmake`, `embed_resources.cmake`,
  `app.manifest.in` and `Info.plist.in`; `tools/iconlib.py` and `tools/agent_smoke.py`.
- **Tests**: `cmake/platform_tests.cmake` and `tests/platform/`.
