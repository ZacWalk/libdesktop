# libdesktop::platform

What an application asks of the operating system. platform never draws:
`render` binds a device to a window, and the window's events go to `ui`'s
frames or to an application that draws for itself. Windows has a Win32 backend;
Linux and macOS build SDL3's windows and desktop over POSIX services, with what
only each Unix has beneath them
([the Unix backends](#the-unix-backends-linux-and-macos)).

## Using it

`libdesktop_add_app()` links it ([below](#libdesktop_add_app-and-embedded-resources));
a console tool links `libdesktop::platform` itself. `libdesktop/platform.h`
brings in core and every platform header except `platform/storage.h` and the
semi-public `platform/win32.h` and `platform/posix.h`.

On Linux:

- SDL3 is built statically, at the pin in `cmake/dd-dependencies.json`, with
  its PulseAudio, ALSA and PipeWire backends only where their development
  packages are installed when it is configured.
- The web client is the system's libcurl, 7.85 or later
  (`libcurl4-openssl-dev` to build). JPEG decoding uses a caller-provided static
  JPEG target when `LIBDESKTOP_JPEG_TARGET` is set (e.g. `libfiles::jpeg`,
  bypassing `dlopen`/`dlsym`), or else the system's libjpeg-turbo
  (`libjpeg-turbo8-dev`); the Flatpak runtime ships both.

On Windows `LIBDESKTOP_STORE_PACKAGE` defines `WINSTORE` for a Store package,
which updates itself: `download_and_verify` and `install` are left out, crash
reports are not written, settings stay in the INI file and the cache moves to
the package's LocalCache.

## Headers

Each header's comments are its reference.

| Header | What it holds |
|---|---|
| `platform/app.h` | `platform::app`, `run`, zero-inheritance `run_app`, `quit`, `pump_events`, the frame delay, `run_ui`, modal loops, shutdown hooks |
| `platform/tasks.h` | The worker pool (`run_async`) and `parallel_for`, `executor`, work queues and their workers, serial executors, worker threads, pumping UI tasks |
| `platform/process.h` | Child processes, by line or as binary streams; `find_executable`, `quote_command_arg`; the console |
| `platform/resources.h` | The data files `EMBED` compiled into the executable |
| `platform/window.h` | `create_window`, `window_options`, `window_events`, `window`, placement and work areas |
| `platform/input.h` | Strong `enum class platform::key : uint16_t`, `key_state`, keyboard accelerators (`primary` and `standard_shortcut`), `alt_activates_menu_bar`, cursors, the wheel |
| `platform/file.h` | Known and local folders; opening, hashing and mapping files; moving, copying and deleting them, to the wastebasket where asked; atomic writers and how they publish, canonical and contained paths, `buffered_file`, `read_file` / `read_text_file` / `read_json_file` returning `core::expected`, and legacy whole-file helpers |
| `platform/settings.h` | The settings store and its typed values, a folder of the application's, an overlay in memory, and the crash guards kept in it |
| `platform/clipboard.h` | The clipboard and dragged files: text, files and pictures put on it and pasted, and the data a paste or a drop works from |
| `platform/drives.h` | The drives a machine has, and ejecting them |
| `platform/storage.h` | What kind of storage backs a path, before concurrent reads are scheduled on it |
| `platform/threads.h` | `thread_init`, the UI thread, and waits on events |
| `platform/system.h` | The system and the process: name and identity, memory, display refresh, the user, the environment, the session's lock, the command line, the caret's blink |
| `platform/locale.h` | Local time, and numbers, sizes and dates as the user reads them |
| `platform/messages.h` | The words the platform shows or reports, which the application translates and installs |
| `platform/crash.h` | The crash reporter a run holds, so a crash leaves a report - on Windows with a minidump beside it; the reports a later start finds, reads and removes; the text and the work an application keeps for one |
| `platform/crash_send.h` | What a start does with the reports earlier runs left: what a run tells its report, whether each is sent, dropped or kept, and the sending - zipped, to a host that takes crash reports as diffractor.com does |
| `platform/dialogs.h` | Message boxes, choices, modal field dialogs and the file pickers |
| `platform/shell.h` | The tray, single-instance locks, signals and requests, the spell checker, file drags; opening and running programs; shell metadata, properties and thumbnails; printing, scanning, mail, sharing and installers |
| `platform/media.h` | Movie writing, the audio endpoint, sounds and streams, playback devices |
| `platform/image.h` | Image decoding, trusted or bounded, probes and compound-document previews, and PNG encoding |
| `platform/web.h` | The asynchronous HTTP session, `is_online`, the synchronous client and `fetch`, `data:` URLs, and `download_and_verify` |
| `platform/text.h` | URLs, code pages and transcoding to UTF-8, UTF-16, Unicode normalisation |
| `platform/environment.h` | The platform identity `environment()` reports, and its packed form |
| `platform/win32.h` | Semi-public, including `<windows.h>`: the main window's `HWND`, conversions for shell APIs, COM helpers, the registry store, MAPI's result codes and test seams, for an application's own Windows code |
| `platform/posix.h` | Semi-public, with no system header: the test seams of the SDL and POSIX backends (Linux and macOS) - file, settings and crash failures staged on purpose, the hooks before a copy, claim or replace, and the text clipboard a test installs |
| `platform/test_support.h` | For tests, in `platform::test`: `temp_files`, the paths a test run makes, in a folder of the run's own that the run removes, and that the next run removes when a killed one could not |

## The application

The application owns `main` and returns `platform::run(app, argc, argv)`, which
drives a `platform::app` on the UI thread. The application is the caller's - a
local of `main` - so everything it makes goes before it does:

1. Start the log, then `pre_init()`. Windows turns on per-monitor DPI awareness,
   Winsock, COM and OLE; Linux sets the C.UTF-8 character locale. Crash handling
   is in place by then: `run` holds a `crash_reporter`
   ([crash reports](#crash-reports)), which stays until the log closes.
2. `parse_command_line()` answering true selects a headless mode: `run` returns
   `run_console_mode()`'s result once the worker pool has drained. Answering
   false, an application whose `agent_server()` returns a `core::mcp::server`
   is served to an agent on stdin and stdout
   ([core.md](core.md#serving-an-agent)): `run` claims both before anything can
   print - stdout output goes to stderr from then on - reads a line at a time
   once `init()` returns, runs each tool on the UI thread and quits at the end
   of input. A process with no stdin or stdout fails. `is_agent_session()` says
   whether one is served; ui's agent host ([mcp.md](mcp.md)) makes the
   server and its tools.
3. Linux opens the display, failing without one. Then `load_settings()` with
   `platform::settings()`, and `init()`, which makes the windows, shown once it
   returns.
4. The loop: `main_loop()` where `owns_loop()` is true, else `run`'s own, which
   calls `idle()` and `frame_tick()`, reports `folder_changed`, `open_files`
   (for Finder "Open With" and Dock drops on macOS, falling back to a window
   drop when unhandled) and `system_event`, and runs what `run_ui` queued. Input
   that keeps arriving - a drag, a held wheel - holds it on messages for at most
   a frame before `idle()` runs, so queued UI work is not held for the whole
   gesture. A request to end the session, and in a `ui` application closing the
   main window, asks `can_exit()` first.
5. `exit()`, then `final_exit()` and the shutdown hooks (the renderer's among
   them); the log closes last. Windows tears COM down after the hooks; on Linux
   the windows have closed and SDL has quit before `final_exit`.

The frame delay is 200 ms until `set_frame_delay` changes it ([Time](#time)).
A crash leaves a report, which the next start finds
([crash reports](#crash-reports)). On Windows the application then hears
`crash()`, from the reporter's thread while the thread that crashed waits, so
what it does there must not wait on another thread or send to a window;
`save_recovery_state()` and `restart_command_line()` serve Windows' recovery.

Every event the platform hands the application - a window's message, a task
`run_ui` queued, a tick, a system event - runs inside a `dispatch_scope`, and so
does input given from outside (`ui::send_pointer` and its kin). An
object derived from `deferred_deletion` - a window, and ui's elements,
controllers, frames and hosts - that is deleted while one is open is destroyed
once the outermost has returned, so a handler may let go of the object it is
running in; it hears `released()` at once, so nothing finds it or is called back
from it meanwhile. Deleted outside any event, it goes at once. What may outlive
it is made safe through it: `guard(f)` is a callable that does nothing -
answering a value-initialised result - once it has been let go of, and a
`borrowed<T>` of it - a part a bar shows, a pane a split lays out - answers null
from then on, so neither dangles. It is let go of as it is deleted, before any
wait, or as it is destroyed in place, as a member is.

`monitor_folders` names the folders whose changes reach `folder_changed`. A
folder watched with its subfolders reports a change as the subfolder it is in,
so an application showing the tree knows which folder to read again. Linux's
inotify watches one directory at a time, so a tree is watched up to 4096
folders.

`platform::messages` is the platform's text, in English and naming no
application; the application installs its translation with
`platform::install_text`. On Windows the application also sets the C locale the
narrow conversions (`utf8_to_a`) follow.

A thread the application starts holds a `platform::thread_init` for its
purpose: `thread_purpose::shell`, the single-threaded apartment the shell's
functions ask; `worker`, the shared multithreaded one, for a thread without
windows; `windows`, plus OLE, for a thread with windows that uses the clipboard
or drag and drop. `ready()` says COM took the thread (it refuses one already in
the other apartment); Linux needs no apartment. On both it readies the thread's
stack for a crash report. Image decoding balances its own.

`command_line_arguments()` is the process's arguments as the system gave them,
in UTF-8, program first - Windows' UTF-16 command line split as
`CommandLineToArgvW` splits it, Linux's `/proc/self/cmdline` - for code that
reads them before or beside `run`. `environment_variable(name)` is a variable's
UTF-8 value: empty where set to nothing, none where not set.

`system_appearance()` is what the desktop's theme asks: dark rather than light
(Windows' app colour setting; SDL's reading of the Linux desktop's preference)
and high contrast (Windows' contrast themes; never on Linux). A high-contrast
theme's colours are `system_color_value`'s - the window, its text, the desktop,
a button's face and text, the highlight and its text, grey text and the
scrollbar - and `options_changed` follows a change to either.
`is_screen_locked()` says whether nothing the application shows can be seen:
Windows' lock screen or a secure prompt over the desktop, or an X11 session's
screen saver on Linux; false where the system cannot say. `system_event`
brings `screen_locked` and `screen_unlocked`; Linux checks once a second.

## Time

There is one clock: `core::now()` in seconds, with `now_ms()` and `now_us()` in
whole units of it - steady, from an arbitrary start. Everything that keeps time
reads it, and every duration handed to the library is a `std::chrono` duration:

- **Frame ticks.** `app::frame_tick` comes every `set_frame_delay`; zero stops
  them.
- **Frames asked for.** `request_frame(frame)` calls `frame` once at the
  display's next refresh, whatever the frame delay; what animates asks again
  while it still moves. ui's animations run on these
  ([ui.md](ui.md#animations)). Outside `run`'s loop nothing is called, and
  `request_frame` answers false.
- **Window and pane ticks.** A window or dialog's host ticks five times a
  second, a pane's at its `frame_style::timer` ([ui.md](ui.md#frames)).
- **Steps.** `ui::step_pacer` paces a realtime application's fixed steps, from
  the clock or an audio stream; its `wait()` says how long until the next
  ([ui.md](ui.md#the-shell)).
- **The user's activity.** `seconds_since_user_action()` is the time since a
  key, a button, the pointer or a touch in one of the application's windows,
  or input sent as the user's. `note_user_action()` counts input the platform
  does not see.
- **Waits and timers.** `pump_ui_tasks`, `wait_for`, a worker's `wait`,
  `serial_executor::replace_after`, `run_modal_loop`, a dialog's
  `wait_for_close`, an audio output's or stream's `wait_for_buffer` and
  `send_instance_request` take `std::chrono` durations, where `max()` waits as
  long as it takes; so do a window's `start_timer` and the caret's
  `caret_timer`, which blinks at `caret_blink_time()`.
- **The log.** Each line's time is milliseconds since the first line.

## Names made from the application's name

| What | Name |
|---|---|
| The log | `<stem>.log`, and the run before as `<stem>.previous.log`: beside the executable when that folder is writable on Windows and Linux, otherwise in app data (always in app data on macOS so signed `.app` bundles are never modified). Each line is flushed as it is written, so a process that is ended rather than closed leaves its log |
| Settings | `<stem>.ini` in app data, or in the folder `use_settings_folder` names; on Windows the key `HKEY_CURRENT_USER\Software\<name>` instead of app data when it already exists, so existing users keep their settings (never in a Store package) |
| App data and cache | `%LOCALAPPDATA%\<name>`; `$XDG_DATA_HOME/<stem>` and `$XDG_CACHE_HOME/<stem>` on Linux; `~/Library/Application Support/<stem>` and `~/Library/Caches/<stem>` on macOS. `known_path` makes each where it is missing, so the log opens there on a first run |
| Temporary files (`temp_file`) | `<stem>_…` |
| The window's application ID | `core::app_id()`: `<stem>` unless the application sets another with `core::set_app_id`; Linux's Wayland `app_id` and X11 `WM_CLASS` |
| The startup scope | Windows: the mutex `Local\<name>StartupScope`; Linux: the lock `<name>StartupScope` |
| An instance lock | Windows: the mutex `Global\pf.instance.<user SID>.<lock name>`, whose prefix lets a release find an older one running; Linux: `libdesktop-instance-<hash>.lock` in the runtime folder |
| A crash report | `<stem>-crash-<yyyymmdd>-<hhmmss>-<pid>.txt` (UTC) in app data, `.part` until it is whole; on Windows its minidump beside it, `.dmp` |

`<stem>` is `core::app_file_stem()`, the name in lower case.

## Windows and input

`create_window(options, events)` makes a native window - the application's, a
dialog, a popup, a child or a presentation - or null when the system refuses
one. The window is the caller's (`window_ptr`, a `std::unique_ptr`) and reports
to `events`, which outlives it; a window refers to its parent by the parent's
native handle, found again when it is needed. `window_options::client_size` and `minimum_client` are physical pixels;
closing is the handler's decision. Windows gives a child window its own surface
and SDL does not, so on Linux `child_windows()` answers false and a caller
composes child regions into the parent's surface.

A presentation is what an application shows on another screen: a borderless
window owned by the application's window, over the bounds it is placed at - a
monitor's - in that monitor's scale, with no taskbar button, never taking the
keyboard. On Windows it is an owned popup the shell keeps off the taskbar,
whose size the monitor's scale does not change; on Linux a borderless utility
window SDL places at top level, since its parent's window would keep a popup.
`monitors()` lists the screens the desktop spans, in screen coordinates with
their work areas, primary first, each with an identity an application can
remember it by from one run to the next - on Windows the path of the display
plugged in, from the display configuration, on Linux what SDL calls it and its
place among screens of that name - and the name the screen gives itself, where
it gives one, for a person choosing among them. `other_monitor(bounds)` picks
the first screen other than the one a window falls on most - none with a single
screen - or, given a preferred identity, that screen wherever it is another.

Restored, resizable windows that draw their own captions paint to the edge; the
platform hit-tests a narrow band inside it for resizing, in physical client
pixels scaled with the UI. Maximized, fullscreen and fixed-size windows have no
band; a native caption keeps its own resize frame.

`window_options::offscreen` keeps a real, drawable window from the desktop and
refuses focus. On Windows it is cloaked - the shell never shows it and the
pointer passes it by - yet drawn, composed and captured
(`capture_window_surface`) as a window on the desktop is, with no taskbar
button or Alt+Tab entry; its dialogs and popups are cloaked too. On Linux its
SDL window stays hidden while offscreen paint passes run. To the application it
is shown on both: once `show` or `set_bounds` has shown it, `is_visible` is
true, so a frame over it is laid out, hit and drawn as on the desktop, and it
has its bounds when `set_bounds` returns (SDL sizes a window once the display
server answers, so Linux waits). SDL's offscreen video driver has no popup
windows: there, and for a popup of an offscreen window wherever SDL cannot make
one, a popup is a borderless window of its own, kept from the display as an
offscreen window is (that driver gives a window it shows the keyboard) and
placed where the popup would be - its parent's place plus the popup's offset.
It is drawn, captured and given input as any window is and closes with its
parent, so menus, context menus and tooltips open in an agent session that can
reach no display.

Native windows must be made on the registered UI thread: `platform::run`
registers it, and a standalone host or test runner calls
`platform::set_ui_thread()` at startup. COM initialisation with `thread_init`
alone registers no UI thread.

Key codes are the strong `enum class platform::key : uint16_t` throughout the
window and modal-filter APIs (`platform::key::a` to `platform::key::z`,
`platform::key::d0` to `platform::key::d9`, `platform::key::enter`,
`platform::key::escape`, `platform::key::left_bracket`, etc.). They are never
typed text and cannot be mixed with Unicode `char32_t` characters or
case-folded; `platform::key_from_ascii` and `platform::key_to_ascii` convert
explicitly where ASCII letters or digits are mapped.
`platform::format_keyboard_accelerator` writes a shortcut's modifiers in order,
and `platform::format_key` names a key in the platform's translatable words,
and the same in every language the number pad (`num0` to `num9`, `num+`,
`num-`, `num*`, `num/`, `num.`), punctuation, by what it types, `apps`,
`pause`, `caps-lock`, `num-lock` and `scroll-lock`. Uncommitted IME and
dead-key preedit arrives as `platform::window_text_editing_event`.

On both systems `screen_to_client` undoes `client_to_screen`; `placement()` is
where a window returns when restored - while maximized, minimized or full screen
too - in screen coordinates, and whether it is maximized;
`is_hidden_from_desktop()` is whether the system keeps it from the desktop as an
offscreen window asks (Windows' cloak by the application, while it is not the
foreground window; a hidden SDL window without the keyboard); and
`set_dark_caption` draws the system's title bar dark or light where the system
draws one. `post_key`, `post_pointer` and `post_focus` queue input on the window
as the system queues a person's, so it arrives through the event loop between
steps: on Windows as the messages a keyboard and mouse send, Alt's as system
keys with the context bit; on Linux as SDL events. A posted key types no text on
Linux, where text is SDL's own event, and on Windows only where the window's
handler declines the key.

`spawn_child_process` delivers stdout and stderr as separate lines on the UI
thread; on normal exit the final lines come before the exit code, even if a
descendant still has the pipe open. The binary process interface reads the
streams to EOF or cancellation.

## libdesktop_add_app and embedded resources

```cmake
libdesktop_add_app(<target> [CONSOLE]
    SOURCES <files> [ICON <file.ico>] [ICON_BITMAP <file.bmp>] [ICON_ICNS <file.icns>] [BUNDLE_ID <id>]
    [DESCRIPTION "<text>"] [OUTPUT_NAME <name>] [VERSION <a.b.c>] [COMPANY "<text>"]
    [MANIFEST <file> | NONE] [EMBED <files>])
```

It makes a Windows-subsystem executable whose entry point is `main` (`CONSOLE`
keeps the console), generates its version resource, manifest and icon (icon 1,
which the shell and the windows show), and links `libdesktop::platform`. On
macOS, GUI targets are built as `MACOSX_BUNDLE`s with a generated `Info.plist`
(high-resolution capable, minimum macOS 12.0, `BUNDLE_ID` or
`org.libdesktop.<target>`) and bundle `ICON_ICNS` (or `app-icon.icns` beside
`ICON`) into `Contents/Resources/`. The manifest selects per-monitor-V2 DPI
awareness, UTF-8 as the ANSI code page, long paths, the segment heap and Common
Controls 6, which task dialogs need: without it `show_choice` answers 0. An
application needs no resource script and includes none of libdesktop's: the
cursors are compiled into platform, the shaders into render.

`EMBED` compiles each file into a generated translation unit that registers it
before `main`; the application reads it back by name on every platform:

```cpp
const std::string_view css = platform::embedded_resource_text("master.css");  // null-terminated
const std::span<const uint8_t> logo = platform::embedded_resource_data("logo.png");
```

### Reproducible application icons

`ICON` is the application's Windows icon, not a drawn UI glyph. The generated
resource tracks the ICO as a build dependency; the Windows backend uses resource
1 for the window class, small caption icon and large taskbar icon. The
application's colour artwork is a 32-bit V4 BMP embedded as `app-icon.bmp` on
every platform: on Linux SDL decodes its explicit alpha masks and sets the X11
window icon, with no image-decoder dependency, and `platform::load_app_icon()`
decodes it on every platform for a drawn title bar. `libdesktop_add_app`
embeds `ICON_BITMAP` under that name, or else the `app-icon.bmp` the icon
generator writes beside `ICON`, so an application names its icon once for every
platform; one that embeds its own `app-icon.bmp` keeps it. Wayland takes its
icon from a matching desktop launcher instead, and macOS bundles `ICON_ICNS`
(or `app-icon.icns` beside `ICON`). The window's application ID - Wayland's
`app_id`, X11's `WM_CLASS` - is `core::app_id()`, which the launcher's
filename, less `.desktop`, must match.

`tools/iconlib.py` is a small Python vector rasteriser and PNG/BMP/ICO/ICNS
writer using only the standard library. Application repositories keep a
byte-identical copy beside their own `tools/generate_icon.py`, so a fresh clone
regenerates its icons with no sibling source, font, Pillow or network; update
the copies together. Generators draw each ICO frame at its own size (16, 20,
24, 32, 40, 48, 64, 128 and 256) and write PNG-in-ICNS bundles across
16..1024; `--output <file.png|file.icns> --size <pixels>` exports another
format or size, and `--check` compares generated bytes without writing. Binary
Git attributes preserve the artwork and the vendored helper exactly.

`python tools\test_iconlib.py` runs the renderer and file-format checks. On
Windows, `python tools\check_ico.py <file.ico> ...` also decodes every frame
with the native icon loader, without opening a window. Linux platform tests
check V4 alpha decoding and malformed icon rejection without a display.

## Files and settings

Paths are core's. `to_file_system_path` makes the form an OS call or a
third-party library takes - UTF-16 with the `\\?\` prefix a long path needs on
Windows, the UTF-8 bytes on Linux - and `to_stream_path` the one `std::fstream`
takes. The file services never guess: a failed query answers
`file_presence::unknown`, not absence; a failed `file_op_result` carries a
diagnostic and the backend's `std::error_code`; `move_file` never turns a
permission or sharing failure into a copy; and an operation given an
`open_file_lock` token acts on the object it pins, or fails where the backend
cannot. Take the token before checking anything about the path;
`open_file_lock_result` says why there is none - a file another holds open, one
that is not there - with the system's error in a `file_op_result`. A token
renamed by `move_file` goes on naming its file where it now is.
`known_folder::home` is the user's own folder: the profile on Windows, `$HOME`
on Linux.

A library that reads and writes through an interface of its own - libfiles'
`stream` and `writable_stream` - reads a file the application opened through
`platform::file_stream<Base>` and `writable_file_stream<Base>`, where `Base` is
that interface: they answer its `size()` and `read(offset, data, size)`, and
`write`, `resize` and `flush`, at offsets on the file, so the handle's position
is shared with nothing. Platform names no such library; `Base` brings its
shape.

`storage_probe` (`platform/storage.h`) checks the volume backing a folder: yes
only for a local device that reports no seek penalty on Windows, or
non-rotating storage on Linux; never for a remote volume or a device that
cannot report its medium. Reuse a probe on a worker for one pass only, so a
drive changed between passes leaves no stale answer.

`platform::settings()` is the process's one store, for any thread. A setting is
read and written as the application holds it - `get<T>(section, name)` answers
an `std::optional`, `get(section, name, fallback)` the value or the fallback,
`read` fills a value and says whether it did, `write` keeps one - for a flag, a
whole number of up to 64 bits, an enumeration, a floating-point number, text, a
list of texts, or bytes. Underneath, the registry and an INI file keep four
kinds - 32-bit and 64-bit whole numbers, text and bytes - and each type is kept
as one: a flag as 0 or 1, a signed number as its two's complement, a fraction as
the shortest text that reads back as it, a list as a versioned JSON array (older
quoted lists remain readable). A numeric read outside the requested type's range
leaves the caller's default intact. A backend implements the four as protected
`store_` and `load_` calls, which the typed calls are made of. A line break in
an INI value survives as DLE and a letter (DLE itself as two), since a backslash
could not escape values full of Windows paths.

`use_settings_folder` keeps the process's settings in a folder the application
chooses - a profile the user named, a portable install - instead of the
default; an empty folder returns them there. Call it before anything keeps
`settings()`. `overlay_settings` makes a store in memory over another: it reads
what is beneath, keeps what is written, and writes nothing beneath. While `run`
serves an agent session, `settings()` is such an overlay, so nothing an agent
does changes what the user's next start finds. `create_ini_file_settings` and
Windows' `create_registry_settings` are the backends themselves, for a test.

The crash guards, kept in the store, record that a graphics subsystem was
running, so the next launch can fall back.

### Writing a file atomically

`write_file_atomically(destination, bytes, commit)` publishes a complete buffer
and returns the original file operation result. Use the staged writer for
incremental writes, or for commits held to a reviewed destination. Either
publishes a bare file name in the working folder, staging it there.

`create_atomic_file_writer_result(destination, options)` stages a file beside
its destination - a new file of a hidden name,
`.libdesktop-stage-<pid>-<random>.tmp`, in the destination's folder, so
publishing is a rename on one volume - and `commit` flushes the stage and
publishes it. The stage is held open for the writer's life, on Windows shared
with readers alone, and removed through that handle unless a commit publishes
it; it is removed by name only once a `replace` has closed it, or where the
handle cannot remove it and the name still holds it, so a file that has taken
the stage's name is never removed in its place. `write` appends; `write_at`,
`read_at` and `size` reach any part of the stage, for a writer that goes back -
a muxer filling in an index - and reads back what it wrote, without moving where
`write` appends. After a failed call the writer answers every later one with
that failure, and a failed commit removes the stage.

`atomic_file_writer_options::commit` says what becomes of a file already at the
destination:

- `replace`, the default, renames the stage over it by name, once the stage is
  closed.
- `no_replace` publishes only where nothing is there: a file there, even one
  that arrives as the stage is renamed, refuses the commit with
  `already_exists`. Windows renames the stage through the handle that holds it,
  `SetFileInformationByHandle` with `FileRenameInfo` and no `ReplaceIfExists`;
  POSIX renames it with the seam's rename that never replaces - Linux's
  `renameat2` with `RENAME_NOREPLACE` - and, on a file system that cannot refuse
  that way, links it to the destination with `linkat`, which also refuses a name
  in use, before unlinking the stage's name.
- `keep_original` moves the file there aside, to the first free name of
  `<stem>-original<ext>`, `<stem>-original (2)<ext>` and on, up to 4096, and
  keeps it there, naming it in the result's `original_path`. Stem and extension
  are split as `std::filesystem` splits them: a name that starts with its only
  dot is all stem, so a hidden file's copy is hidden too - `.bashrc-original`.
  Each name is tried with a rename that never replaces, so no file is
  overwritten to find one. If the stage then cannot be published, the file is
  put back; only where that fails too does the failed result's `original_path`
  say where it is. With nothing at the destination the commit publishes as
  `no_replace` does; a folder or a link there refuses it.

`expected_destination` holds a commit to the file a caller reviewed, as
`file_attributes` answered for it. The commit pins the file at the destination
with `open_file_lock` and compares what it reads through the pin - the identity
where the expected attributes have one, the size, the modified and created times
and the read-only flag - then asks `validate`, compares again, and only then
moves it aside and publishes: never a check by name and a rename after it. A
file that is gone or not the one expected refuses the commit with
`already_exists`, before `validate` is asked; `validate` answering false refuses
it with `cancelled`; either way nothing at the destination changes. `replace`
held to a file moves it aside under a hidden name, renames the stage into its
place without replacing, then deletes it through the pin; it refuses a
read-only file, as Windows' rename over one does. A destination expected
missing must still be missing, and the commit publishes as `no_replace` does;
`no_replace` itself expects no file, and an expected destination whose presence
was never read is refused when the writer is made.

The pin is as strong as the system makes it. On Windows it is a handle that
shares reading alone, so from the first comparison to the move aside no other
process can write, rename or delete the file, and the move aside renames that
handle; the identity is the volume's serial number and the file's ID, read as
`file_attributes` reads them. On POSIX it is a descriptor opened without
following a link, its identity the device and inode. Nothing there stops
another process renaming the name, so each comparison also checks the name still
holds the pinned file - a file renamed over the destination while the commit
validates refuses it with `already_exists`, as does a link found there in place
of the file expected - and each rename by the pin checks that the name still
holds the pinned file and that the new name holds it afterwards, putting it back
where another has taken its place. A rename between that check and the system
call is the one race it cannot see.

`copy_of` starts the stage as a copy of a file, which must be a plain file, not
a folder or a link; `write` appends to it. Windows makes the copy with
`CopyFileExW` while holding the source against writers, renames and deletes, so
it has the source's streams, attributes and modified time, and claims only the
file `CopyFileExW` made; a read-only copy stays read-only while the writer's
handle goes on writing it. POSIX copies the bytes into a stage made with the
source's permissions, then sets them with `fchmod`, and its access and modified
times with `futimens`.

`move_file(token, destination, options)` publishes a file or folder that an
`open_file_lock` token pins as a commit publishes a stage, under the same
options, by its own rename: a move within one volume, never a copy, leaving it
in place where it fails. A `replace` held to nothing renames it over the
destination through the token.

## Tasks

Work runs off the UI thread in five shapes:

- `run_async` and `run_on_pool` submit work to the shared priority-aware,
  idle-shrinking worker pool (capped near `hardware_concurrency`, retiring
  idle threads automatically to zero). `parallel_for(count, body, max_threads)`
  spreads one job over the same shared pool and the calling thread.
- `start_strand(queues, options)` serves one or more `work_queue`s on the
  shared pool with zero dedicated threads when idle, preserving serial ordering
  (or bounded `max_concurrency`) and priority across queues.
- `start_worker(queues, options)` dedicates OS thread(s) to queues when thread
  affinity is required (such as a single-thread database connection).
- A `serial_executor` is a dedicated queue and thread that can drain past
  shutdown until `stop()`.
- `start_thread` gives a long-running loop of the application's - an
  emulator's, a player's - a thread.

`read_files_async` reads a batch of files concurrently into memory (using
`FILE_FLAG_OVERLAPPED` and an I/O completion port on a single loop on Windows,
and the shared pool on POSIX) without spawning a thread per file.

A `ui_scope` an object owns queues what should run only while the object is
there: its `run_ui` queues as `platform::run_ui` does, from any thread, and
`guard(f)` is a callable that does nothing - answering a value-initialised
result - once the scope has gone, for a callback a worker, a shared command or a
later event calls. So queued work may capture its owner by reference; the scope
is made, destroyed and run on the UI thread. A `deferred_deletion` - in ui an
element, controller, frame or host - needs none: its own `guard(f)` is the same,
and `platform::run_ui(guard(f))` queues ([the application](#the-application)).

Each answers whether it took the work (false for empty work, and once the
process has closed) and logs what a piece throws. Outside `platform::run`'s
loop - on another thread, or before the loop starts - `pump_ui_tasks()` runs
what `run_ui` queued. When a GUI run ends, queued pool work is dropped and
running jobs get five seconds before they are left to finish alone; queued UI
tasks are discarded and later ones ignored. A headless run drains the pool.

An `executor` pairs the two places work runs, `background` and `foreground`:
`executor::process()` is `run_async` and `run_ui`; `executor::immediate()` runs
each piece at once on the thread that hands it over. Code handed an executor,
rather than calling those itself, runs under a test with the test's - work run
inline, or held until the test pumps it to see production's order without
threads. `ui::completion_box` takes one.

`parallel_for` runs on its own pool - one worker fewer than the processors, up
to 31 - and on the calling thread, which takes its share and returns once every
index has run. A call from inside a body finishes, its caller taking what no
worker is free for; the first exception a body throws reaches the caller once
every other index has run.

A `work_queue` runs work in the order posted. `replace` drops what waits, which
a newer request has made moot, and adds this; `replace_after(delay, work)` does
the same but holds the queue until the delay has passed with nothing newer, so
a burst of requests settles once, and work posted meanwhile waits with it.
Dropped work is destroyed outside the queue's lock; `size` counts what waits.
`start_worker(queues, options)` serves one or more queues:

- One thread takes what is due a batch at a time, from the first queue that has
  any, so a long piece delays the queues before it by that piece alone.
- `threads` greater than one share the queues, a piece each, side by side - a
  pool of decoders.
- `starting`, `after_batch` and `stopping` run on each thread: say, opening a
  database connection only that thread may use, flushing after each batch, and
  closing it.
- A `work_observer` hears each batch and each piece - how long it waited after
  it was due, and how long it ran - for the application's own counters.

A worker's threads stop taking work when `stop` is called or the process closes,
since what waits would then run against what is being torn down; its queues
close, and what they hold is dropped.

A `serial_executor` takes the same `post`, `replace` and `replace_after`, but
runs until stopped, whether or not the process is closing, so the work that
finishes a file still runs at shutdown. `stop(pending_work::run)` runs what
waits first and `stop(pending_work::drop)` drops it - the first stop decides -
and it joins the thread unless called by the work itself. A pool job may wait
for a serial executor, never for more of the pool.

`start_thread(name, loop, purpose)` runs `loop(worker_thread&)` on a thread
made ready for its purpose. The loop asks `stopping()` and waits through
`wait(timeout)`, which `wake()`, a stop or the process closing ends early. A
loop that waits as the platform does instead - an audio output's or stream's
`wait_for_buffer` - waits on `wake_event()`, which the same three set and only
the loop's own `wait` clears: such a loop takes each wake with `wait({})`, or
every later wait ends at once. Its owner's `stop`, or letting it go, asks the
loop to end and joins the thread; `request_stop` asks without waiting.

`wait_for(events, timeout)` answers which `core::thread_event` was set - none at
the timeout - and ends at once when the process closes. On the UI thread, while
`platform::run`'s loop runs, it goes on handling the window's events, the tasks
`run_ui` queued, and `idle()` for work queued with `queue_idle`, because what it
waits for is often set by work queued for that thread. On any other thread it
waits plainly.

## The shell, dialogs and the web

- `try_lock_instance(name)` takes a per-user lock across login sessions without
  waiting; the name is 1 to 128 ASCII letters, digits, `.`, `_` or `-`. Windows
  holds a named mutex without owning it, so even a second attempt on the same
  thread is refused; Linux locks a file in the runtime folder -
  `$XDG_RUNTIME_DIR`, per user and login session, or under Flatpak the
  `$XDG_RUNTIME_DIR/app/$FLATPAK_ID` every instance of an app shares, or else a
  folder in `/tmp` only the user can use.
- Instance request receivers own a separate per-user, per-login-session name on
  their creating UI thread. On Windows a hidden window accepts bounded,
  versioned file-path messages and acknowledges them; the sender waits only for
  its configured timeout, including the receiver's startup, and grants the
  receiver foreground permission. A handler only accepts and queues work, since
  messages can arrive inside modal loops; destroying the receiver releases its
  window and claim. On Linux a receiver claims its name with a lock in the
  runtime folder and listens on a Unix socket beside it, on its own thread; each
  request - a length-prefixed list of UTF-8 paths, bounded as on Windows - is
  queued through `run_ui`, and the sender is answered once the handler returns.
  Each end checks the other is the same user, a socket nothing answers is taken
  over, and a request whose sender has given up is not handed on. Signals are a
  datagram socket per registering process. No activation token is forwarded.
- A window's activation system command restores it only if minimized, keeps
  maximized placement and requests the foreground. Windows restrictions can
  refuse that; the taskbar then flashes instead.
- On Windows `message_box`, `show_choice`, `show_modal_dialog` and the file
  pickers are the system's own, and a null owner is the application's window,
  which keeps them modal to it; a frame names the window that owns what is
  shown over it with `ui::native_window`. A choice is placed over its owner,
  and a cancel - Escape, or its close button - answers 0, which names no
  button, even where a button's own id is 2, Windows' own for a cancel.
- Linux has no form dialog or pickers to call, and SDL's message boxes look
  foreign and show nothing under SDL's offscreen driver or on a Wayland desktop
  without zenity, so a layer above installs its own: `set_message_boxes` takes
  a `message_boxes` (`message_box`, `show_choice`), `set_modal_dialog` a form
  dialog and `set_file_pickers` a `file_pickers` (`browse_for_folder`,
  `open_paths`, `save_path`); `ui::create_app_frame` installs drawn ones. Each
  call hands the hook what it was given, a null owner where it had none, and a
  picker's prompt leaves its paths as they were unless the picker answers true.
  With none installed, a message box and a choice are SDL's
  (`sdl/message_boxes.cpp`), the form dialog answers nullopt
  (`posix/shell.cpp`) and each picker false (`posix/file_pickers.cpp`); a member
  of `message_boxes` left empty leaves its prompt to SDL; a prompt already
  showing finishes with the hook it began with. Windows has the setters and
  ignores them.
- A save picker offers the types its caller names - the application's, never a
  set the library chooses - and opens on the type of its suggested name, so a
  name ending `.png` is not offered as a JPEG.
- In an agent session no prompt is shown, since nobody is there to answer: each
  answers as cancelled - a message box `none`, a choice 0 - and the properties
  sheet, the disc burner and the share sheet are not opened. Nor does a session
  open another program, a folder or a web page - `open`, `run`,
  `open_terminal`, `show_in_file_browser`, an Open with handler - which would
  open on the user's desktop, beyond the session, until the application allows
  it with `allow_agent_to_open`, as its client grants; each skipped is logged.
- What the system puts up itself while a call into it waits - the shell's
  confirmation, or an error such as a file another program holds - cannot be
  skipped, since the call goes on only once it is answered. `system_prompts`
  reads each - its title, text and buttons, as a screen reader reads them -
  `system_prompt_shown` says cheaply whether one shows, and
  `answer_system_prompt` presses a button by its text or cancels it, so an
  agent session can show it to its client like the application's own dialogs.
  On Linux the system puts up none.
- `delete_items` takes a `delete_mode`: `recycle` lets Windows confirm before it
  destroys what it cannot recycle; `recycle_where_possible`, for a delete the
  application has already confirmed as permanent because `can_recycle` said so,
  recycles what it can and destroys the rest without asking again;
  `recycle_only` recycles and never destroys or asks - an item it cannot find
  fails the call before anything has moved, and one it cannot recycle (held open
  by another program, or on a drive with no Recycle Bin) is left in place and
  fails it; `permanent` destroys without asking. On Linux there is no one to
  ask, so `recycle` and `recycle_only` both leave what they cannot trash and
  fail; the Recycle Bin is the [Trash](#the-trash). `wastebasket_name()` is what
  to call it: "Recycle Bin" or "Trash".
- `launch(exe, arguments)` starts a program with each argument as it is -
  quoted for `CommandLineToArgvW` on Windows, passed as its own word on Linux -
  where `run(exe, command_line)` passes a command line the platform splits as
  it does its own.
- `open_terminal(folder, command, title)` opens the system's console in a
  folder: Windows Terminal, else PowerShell in a console window of its own, on
  Windows; Terminal on macOS; on Linux `$TERMINAL`, else the first of
  `x-terminal-emulator` and the desktops' consoles installed. A command runs in
  PowerShell, given it encoded so that nothing in it is misquoted, or in `sh`,
  which hands over to the user's shell once it ends, and the console stays
  open; `plan_terminal` is the program and words it would start, for a test.
- A picture put on the clipboard on Windows is offered as a bitmap and a
  device-independent bitmap, made when a target asks, and - when its
  `clipboard_image` offers one - in the registered `PNG` format browsers, Office
  and the Snipping Tool use, which keeps the alpha a bitmap's target may drop.
  Windows defines no clipboard format for more than eight bits a channel or for
  HDR. A paste or drop takes an offered PNG before the bitmap, and saves it as it
  came, through its IEND chunk. `clipboard_bitmap::image()` reads its pixels
  instead: a top-down BGRA surface of straight alpha, the PNG's alpha included,
  a bitmap's opaque.
- `send_mail` puts the attachments in a new message of the system's mail
  program - MAPI on Windows, where `can_send_mail` says one is set up - and
  answers `mail_result::sent`, `canceled` or `failed`; Linux has none, and
  fails.
- `connect_to_host` and `send_request` are the synchronous client, which blocks
  its thread, so a worker makes every call. The user agent is the application's
  name unless a request's headers name another; redirects are followed, TLS is
  checked against the system's trust, and the system's proxy applies. A host is
  made without asking the network, and a transfer that fails or is cut short is
  no response at all - status 0, no body, and what it downloaded removed. A
  response's `url` is where the redirects led, so what it holds can be read
  against the server's own address. `fetch` is a GET of a whole URL through the
  same client: an http or https URL is split into its host, port and path, the
  fragment left off and what a request line cannot carry percent-encoded; any
  other scheme, or a URL with a user in it, is a failed transfer. `is_online`
  answers without waiting on the network; callers skip their network work when
  it is false.
- The asynchronous session's `on_url` is called once, just before
  `on_headers`, with the URL the response came from, on either system.
- A `data:` URL is answered by both clients without the network, as a server
  would answer a GET of it: status 200, its media type and its bytes - by
  `fetch`, and by the asynchronous session on a worker, with `on_url` naming the
  URL itself; one that cannot be read is a failed transfer, or `on_error`.
  `parse_data_url` reads one as the WHATWG Fetch standard does: the media type,
  `text/plain;charset=US-ASCII` where it names none or none that parses, its
  type and parameter names in lower case; the bytes percent-decoded, then, where
  the media type ends `;base64`, decoded by the standard's forgiving base64 -
  whitespace and missing padding allowed, nothing outside the alphabet. The
  fragment is no part of it.

## Audio, movies and images

`sound_buffer` and `audio_stream` are a mixer that plays through the default
endpoint (`create_audio_output`) on its own thread, so a new system needs only
the endpoint: WASAPI on Windows, SDL3's audio on Linux. A stream takes blocks of
16-bit samples, as many as it was made to hold; a thread feeding one waits for
room with its `wait_for_buffer`, as a thread feeding an output does.
`create_movie_writer` writes H.264 and AAC in MP4.

`load_image_file` and `load_image_memory` decode with what the system has: WIC
on Windows; on Linux SDL3's PNG and BMP decoders and libjpeg-turbo
([below](#the-unix-backends-linux-and-macos)). `encode_png` writes packed pixels, a
`core::surface_view`, as a PNG - a bgrx8 view's picture opaque, whatever its
fourth bytes hold - and is what an agent's screenshot is saved as
([mcp.md](mcp.md#screenshots)): on Windows WIC, unfiltered or with its
adaptive row filters, whichever comes out smaller, an opaque picture without
its alpha; on Linux SDL3's PNG writer, which writes alpha whatever the picture
and deflates quickly. Codec libraries are
[libfiles'](https://github.com/ZacWalk/libfiles), not platform's.

## The Windows backend

`src/platform/win/` is written over a private service layer, `os.h` - UTF-8 and
extended-path files, dialogs, the escaped INI store, WinINet and WinHTTP,
clipboard text, known folders and the WASAPI endpoint - which asks nothing of
an application ([AGENTS.md](../AGENTS.md#where-code-goes)).

## The Unix backends (Linux and macOS)

Linux and macOS build three of platform's backend folders, each over the one
below:

- `src/platform/sdl/` - what any SDL3 desktop shares: the event loop and the
  windows (`app.cpp`, `window.cpp`), audio, the clipboard and dropped files,
  message boxes, the image decoders, and the screen, the cursor and a thread's
  initialisation (`desktop.cpp`);
- `src/platform/posix/` - what any POSIX system shares: files and folders,
  settings, child processes, single-instance locks and requests, starting and
  opening programs, the web client and the asynchronous session over libcurl,
  crash reports, and the stand-ins for what the desktop lacks (`desktop.cpp`);
- `src/platform/linux/` - what only Linux has: the mount table and the drives
  read from it, the freedesktop.org Trash, the file managers' clipboard formats,
  X11's session lock and wake-up guard, and Linux's half of each seam;
- `src/platform/macos/` - what only macOS has: AppKit/CoreServices desktop
  integration (`desktop_services.mm`: Finder Trash via `NSFileManager`, native
  file clipboard via `NSPasteboard` `NSURL`s, `NSOpenPanel`/`NSSavePanel` file
  pickers, `NSStatusItem` tray, `NSSpellChecker`, Finder reveal / Open With /
  eject via `NSWorkspace`, `NSSharingServicePicker`, the global `NSMenu` bar
  with `NSMenuDelegate::menuNeedsUpdate:` and Application-menu hoisting,
  `NSWindowStyleMaskFullSizeContentView` traffic-light insets,
  `NSWindow.appearance` for `set_dark_caption`, and Dock reopen handling),
  `FSEvents` folder watching (`folder_watcher.cpp`), Apple `ImageIO` JPEG
  decoding (`image.mm`), `CGSessionCopyCurrentDictionary` screen-lock queries
  (`session.mm`), `getfsstat`/`IOKit` mounts and storage probes (`mounts.cpp`,
  `storage.cpp`), Mach-O `LC_UUID` crash identity (`crash.cpp`), and Darwin
  seams (`system.cpp`).

A seam is one small call the SDL and POSIX folders make where each Unix answers
its own way - a wake event, a pipe or socket made close-on-exec as it is made, a
rename that never replaces, a file's birth time, the user's folders, the
session's runtime folder, the desktop's opener, a folder watcher, the
wastebasket, the clipboard's file formats, native caption/appearance hooks,
native pickers, and what a crash report reads of a thread and the program. Each
is declared in `src/platform/posix/system.h` and implemented in both `linux/`
and `macos/`; core's are in `src/core/posix/system.h`. On Linux a seam makes
the atomic call: `pipe2`, `accept4` and `SOCK_CLOEXEC` make a descriptor
close-on-exec in the call that makes it, so no fork on another thread takes it
in between. CMake picks `win` on Windows, `sdl` + `posix` + `linux` on Linux,
and `sdl` + `posix` + `macos` on macOS, and stops on any other system.

Files: creation time comes from birth-time metadata where the file system has
it, and an absent one stays absent; a directory move needs an atomic no-replace
rename, not a check and then a rename; a read token pins its file without
Windows' sharing exclusions; and a file opened `create_exclusive` is held with
an exclusive lock before it is emptied, so a second writer in that mode is
refused with a sharing error as on Windows, and a closed one can be replaced. A
file's identity is its device and inode, from `statx` or `stat`; a name that is
itself a link is `is_reparse`, as a Windows reparse point is, while the rest of
what is described is what the link reaches. A move or a delete by the token
that pins a file, which the kernel does not offer, checks the name still reaches
what was pinned, renames it without replacing - by a hard link where the file
system cannot rename that way, and aside to a hidden name first, for a delete -
and checks again, putting it back where the second check fails; a rename that
races between a check and the system call is the one case it cannot see. Dates
are core's FILETIME units here too, and path identity and dates follow core's
rules ([paths](core.md#paths), [dates](core.md#dates)).

Done with what Linux has:

- **The loop.** `platform::run`'s loop, and `pump_events`, which an application
  that owns its loop - a game's `ui::shell` - turns, handle the events and
  `run_ui` tasks that had arrived when they began, so a thread that posts work
  as fast as it runs cannot hold the UI thread in them; `pump_events` then
  fires the windows' timers and paints what was invalidated, as Windows'
  message pump does through `WM_TIMER` and `WM_PAINT`. The screen saver runs
  while an application does, as on Windows - SDL would hold it off from
  `SDL_Init` - and `enable_screen_saver(false)` holds it off.
- **Audio** plays through SDL3's audio API (`sdl/audio.cpp`). SDL's audio
  subsystem starts on first use, and `platform::run` closes every output and
  quits it before SDL quits, so an output still held when the loop ends answers
  as a lost device. An output opens the default device or a listed one by its
  id - the name SDL reports - starts stopped, and keeps a ring of the length
  asked for or two device buffers, whichever is longer. `time()` is the frames
  the device has taken less one device buffer, carried by the clock between
  takes: it starts at zero at each `reset`, never runs backwards and stands
  still while stopped; it does not count what the hardware holds beyond SDL's
  buffer. A device SDL reports removed marks the outputs on it lost. Without a
  backend or a device, `create_audio_output` answers null.
- **The web client** is libcurl's (`posix/web.cpp`) and sends what the Windows
  client sends, multipart boundary included. A host keeps a few idle handles,
  so threads sharing it get connections of their own and requests in turn reuse
  one. TLS is verified, 1.2 or later; the proxy is the environment's, except for
  the machine's own addresses; an https host is never redirected to http.
  Connecting is given 30 seconds, and a transfer that moves no data 30 seconds.
  `is_online` is true when an interface other than the loopback is up with an
  address other than a link-local one, and where interfaces cannot be listed.
  `download_and_verify` has no signature to check: it takes the SHA-256 the
  publisher serves as `<file_name>.sha256`, and renames the download into place
  only once it matches.
- **The asynchronous HTTP session** is libcurl's too (`posix/async_web.cpp`),
  its GETs made under the web client's policy - TLS, proxy, redirects and
  timeouts. The user agent is the one given, else `libdesktop/1.0` as on
  Windows, and a compressed answer is inflated. A session has one worker
  thread, which drives its transfers through a multi handle, waits in
  `curl_multi_poll` and is woken by `curl_multi_wakeup`; every callback is made
  there. A response gets `on_url` with libcurl's effective URL and `on_headers`
  once - for the answer a redirect ends at, never an interim answer or the
  redirect - then `on_data` for each piece of the body, then `on_complete`; a
  transfer that fails gets `on_error`, alone or after those, as does an address
  that is not an http or https URL with a host. A `data:` URL is answered on the
  worker without libcurl. `cancel` returns at once: no callback not started by
  then is made, and the worker drops the transfer and lets go of its callbacks.
  `stop` cancels every request and, called on any thread but the worker, returns
  once the worker has let them all go, so none of their callbacks is running or
  still to come - the Windows session's `stop` does not wait. The session takes
  requests again afterwards.
- **Images** are decoded in `sdl/image.cpp`: PNG and BMP by SDL3, JPEG - CMYK
  included - by libjpeg-turbo, into the surface WIC's decoding gives, top row
  first in B, G, R, A with straight alpha, under the same limits: 100,000 pixels
  a side for a bounded load, `max_pixels`, `max_decoded_bytes`, and cancellation
  and progress at the same points. A target size reduces a picture by a half or
  a quarter, and a thumbnail to fit, as on Windows; a JPEG is decoded at the
  nearest of libjpeg's scales above it and area-averaged the rest of the way.
  `apply_orientation` turns a JPEG upright by its EXIF orientation; a PNG's or
  a BMP's is 1, as WIC reads them. SDL decodes into one buffer under 2 GiB, so
  a larger PNG or BMP is `too_large`. A probe reads the header alone and answers
  as WIC does: a PNG may have alpha, a JPEG and a BMP are said not to. Corrupt
  data is `invalid_data`. A format none of them reads - GIF, TIFF, WebP and the
  rest - is answered as WIC answers one it has no codec for: `invalid_data` from
  memory, `io_error` from a file, as for a file that cannot be read;
  `unavailable` is kept for a PNG where SDL was built without its decoder, and
  for a JPEG where the system's libjpeg cannot be loaded.
  `installed_image_extensions` names WIC's extensions for the three. libjpeg is
  compiled against but loaded at run time, by the soname of the ABI its
  `jpeglib.h` describes (`libjpeg.so.8` for libjpeg-turbo's jpeg8 one), and
  kept to libdesktop, so a program that links a libjpeg of its own - libfiles'
  static libjpeg-turbo, in Diffractor and ImageWalker - keeps it for its own
  calls whatever its link order.
- **Drives, programs and the machine:** `scan_drives` lists the root, a
  separate home, media and what is mounted one level below `/mnt`, from the
  [mount table](#the-mount-table), and asks the size (`statvfs`) of local disk
  file systems only; a drive is `remote` exactly where `is_network_location` is
  true of its folder. `open` hands a URL or a `file://` URL to `xdg-open`, and
  `run` starts a program through `posix_spawn` - both detached, the command
  line split by POSIX quoting with no expansion and no shell, its first word the
  program's own name. `memory_usage` reads `/proc/self/status`;
  `display_frequency` is SDL's primary display rate, or 60; the crash guards are
  in the settings store, as on Windows; the startup scope is a lock.
- **The clipboard and dropped files** are SDL3's (`sdl/clipboard.cpp`, and the
  drop events in `sdl/window.cpp`), on the UI thread with a display open;
  without either, `clipboard()` offers nothing and `set_clipboard` answers
  false. Text goes to the clipboard with LF line breaks, the CRLF the ui
  library joins copied lines with made LF. `set_clipboard` offers what the
  desktop's file managers paste, in the formats the `sys::file_formats` seam
  names - on Linux what Nautilus, Nemo, Caja, Dolphin and Thunar read
  (`linux/clipboard_formats.cpp`): `x-special/gnome-copied-files` (and
  `x-special/mate-copied-files`, which Caja asks for) holding `copy` or `cut`
  and the `file://` URIs, `text/uri-list` with CRLF, Dolphin's
  `application/x-kde-cutselection`, the paths as `text/plain;charset=utf-8`,
  `text/plain` and `UTF8_STRING`, and `image/png`; folders come before files,
  as on Windows. `clipboard()` reads the copied-files text, else the URI list,
  and a picture offered as `image/png` or `image/bmp`, which `save_bitmap`
  always saves as a PNG (SDL has no JPEG encoder). Pasting a cut moves, then
  empties the clipboard as Nautilus does, only if it still holds what was
  pasted. A window made with `accepts_drops` gets `drag_over` while a drag moves
  over it - SDL names the files only at the drop, so the data offers none - and
  one `drag_drop` with every file at the last position, with the keys SDL last
  knew. SDL takes every drag as a copy and cannot be told what the window would
  do, so the effect answered goes unreported; it has no switch for one window,
  so drops are reported while any window accepts them.
- **Crash reports** are the signal handler [below](#crash-reports)
  (`posix/crash.cpp`, with what it reads of Linux in `linux/crash.cpp`).
- **X11's wake-ups.** A thread that posts UI work makes SDL wake the event loop
  with a message to its newest window - a menu's, a tooltip's or a dialog's -
  and the X server answers BadWindow if the loop has closed it first; Xlib's
  default handler ends the process on that, and SDL installs none for this
  message. Once SDL's video has started under the x11 driver, `platform::run`
  installs one (`sys::guard_display_wakeups`, in `linux/x11_guard.cpp`) that
  ignores BadWindow for X_SendEvent and passes every other error to the handler
  it found. libX11 is found by name, not linked; without its headers, which
  SDL's X11 driver is built with, the guard is empty. A wake-up lost this way
  costs the loop at most its next timer.

Not implemented on Linux, and answered as failures or absences:

- dragging files out of the application: SDL cannot start a drag, so
  `begin_file_drag` answers false and `perform_drag` none;
- compound-document previews: `load_compound_preview` answers `unavailable`;
- movie writing;
- the tray and the spell checker;
- the Windows shell: associations, shell properties and tags and Explorer
  thumbnails, none of which Linux has, taskbar progress, burning and
  installers;
- printing, the desktop background, the properties sheet, scanning, the share
  sheet and mail: `can_print`, `can_set_desktop_wallpaper`,
  `can_show_file_properties`, `can_scan`, `can_share_files` and
  `can_send_mail` answer false, so an application offers none of them;
- selecting an item in the file manager: `show_in_file_browser` opens its
  folder in the desktop's handler for folders, with nothing selected;
- eject: `scan_drives` lists removable drives, but `can_eject` answers false
  and `eject` fails, so an application offers no Eject.

The file pickers, the form dialog and the message boxes are the drawn ones ui
installs ([above](#the-shell-dialogs-and-the-web)). A stand-in never reports
success for what it did not do, and a capability query answers false, which
keeps the commands that need it out of an application's interface.

### The mount table

`linux/mount_table.cpp` reads `/proc/self/mountinfo` for the Trash,
`scan_drives` and `is_network_location`, so the three agree on every mount. A
network is a network file system, an `autofs`, a WSL drive mounted from a UNC
path, or a FUSE file system of a known remote client (sshfs, rclone, s3fs,
gcsfuse, davfs2 and the like); any other FUSE file system is local, as systemd
decides. Memory is `tmpfs`, `proc` and the kernel's own file systems. A path is
on the mount whose mount point is its longest prefix, and of two at one point
the later. The table is cached for two seconds; a delete and `scan_drives` read
it afresh.

### The Trash

`delete_items` with `recycle` or `recycle_where_possible` moves each item to the
freedesktop.org Trash ([specification 1.0](https://specifications.freedesktop.org/trash/latest/)),
in `linux/trash.cpp`: a folder whole, by one rename, never by copying.

- **Where.** The home trash, `$XDG_DATA_HOME/Trash` - in a Flatpak sandbox,
  where that variable is the application's own, the host's
  `$HOME/.local/share/Trash` - takes what is on its own mount. An item on
  another mount goes to that mount's top directory: `$topdir/.Trash/$uid` where
  an administrator made `$topdir/.Trash` sticky and no symbolic link, else
  `$topdir/.Trash-$uid`, made `0700` and used only if it is the user's. Where
  none can be made the item cannot be trashed.
- **None** on a network file system (NFS, SMB, SSHFS and their like), on a
  Windows drive under WSL (`drvfs`, or `9p` with `aname=drvfs`), where a
  `.Trash-$uid` would litter the root of the drive, or on a memory or kernel
  file system (`tmpfs`, `ramfs`, `proc` and the like), where nothing outlasts a
  boot and the desktop's Trash view lists nothing made there. A home on any of
  them trashes within itself. An item already in a Trash is deleted, not
  trashed again.
- **One item.** Its `info/<name>.trashinfo` is created exclusively, written and
  synced first, then the item is renamed into `files/`; if the rename fails the
  info file is removed and the item stays. A name taken gets a counter before
  its extension (`photo.2.jpg`) and nothing in `files/` is replaced. `Path` is
  percent-encoded - absolute in the home trash, relative to the top directory in
  another - and `DeletionDate` is local time. The `directorysizes` cache is not
  kept.
- **The questions.** `can_recycle` and `is_network_location` read the mount
  table and ask nothing of the item's own file system, which on a network mount
  may never answer. `can_recycle` is true only if every item can be trashed,
  and false where the table cannot be read.

## Crash reports

`platform::run` holds a `crash_reporter` (`platform/crash.h`; a host that does
not call `run` holds its own), which writes a report into the application's
data folder when the process crashes and then lets the crash end the process as
it would have. The next start finds it, reads it, and sends or drops it. Each
backend writes it its own way; `crash_reports.cpp` keeps what the application
adds for the handler, and finds, reads, tidies and removes what a run left.

A Linux process that dies of SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS or
SIGTRAP (how AArch64 delivers a `__builtin_trap`) is reported by a signal
handler (`posix/crash.cpp`). A fault returns and runs the instruction again
under the default disposition, so the exit status and any core dump are the
system's; a signal that was sent, or a trap, is sent again; a handler that was
there before is put back first and so still gets it. A reporter that cannot
write the folder installs nothing, and `crash_reporting()` says so.

- **The handler** writes every strictly async-signal-safe section first -
  reading static storage and using `open`, `read`, `write`, `close`, `rename`
  and `prctl` - and flushes them before calling `backtrace` and
  `backtrace_symbols_fd`. The installer calls both once first so libgcc is
  loaded and nothing binds late, raw frame addresses are flushed before
  `backtrace_symbols_fd`, and an alarm ends the process with the signal after
  ten seconds, so a crash never leaves a frozen window even if glibc's loader
  lock was held. One thread claims the report; a thread that faults meanwhile
  waits for it, and one that faults in the handler itself ends the process at
  once.
- **Stack overflows** are reported because the handler runs on a stack of its
  own: the main thread's from install, a thread's from its `thread_init`, and
  every thread libdesktop starts - the worker pool, serial executors, the folder
  watcher, instance listeners, child-process readers and the agent's reader -
  has one. An overflow on an application thread with no `thread_init`, or on a
  thread SDL started, ends the process unreported.

A Windows process (`win/crash.cpp`) is reported for an unhandled exception and
for what the C runtime ends it for - `abort`, and so `std::terminate`; an
invalid parameter; a pure virtual call - unless the application set its own
handler for those last two. Each is handed to a thread the reporter started for
it, with the exception and the context of the thread that crashed, so a
minidump is never written from a stack that has overflowed. The thread that
crashed waits for it, twenty seconds at most, and then the process ends as it
would have: the exception goes on to Windows Error Reporting, abort ends as the
C runtime's `_set_abort_behavior` says, and an invalid parameter fast-fails as
the C runtime's own handler does.

- **The reporter** writes the report and then the minidump, with no lock and no
  allocation until both are written: each file is created by its name alone,
  relative to the data folder opened at install, since turning a path into the
  kernel's form takes the heap's lock, which the thread that crashed may hold.
  The minidump (`dbghelp`'s, loaded from System32 at install) has every
  module's data, the handles, what the stacks point at, and the threads and
  modules, and is `.dmp.part` until it is whole. Only then is the application
  told, through `process_events::crash` with the thread that crashed and the
  minidump, and that may wait on what the thread that crashed holds. One crash
  is reported: a thread that crashes meanwhile waits for it, and one that
  crashes again in its own handler, or the reporter's own, goes on at once.
- **Stack overflows** are reported because a thread keeps 32 KiB of its stack
  for handing the crash on (`SetThreadStackGuarantee`): the main thread's from
  install, a thread's from its `thread_init`, and every thread libdesktop
  starts.
- **A Store package** writes no report: its crashes reach its publisher through
  Windows Error Reporting. It still tells the application, which keeps what it
  will of a crash; a reporter that cannot write the folder does the same, and
  `crash_reporting()` is false for both.

What both write:

- **The report** is text, `libdesktop crash report 1`: header lines
  (`application`, `executable`, `kernel` or `system`, `build-id`, on Windows
  `image-key`, then `load-base`, `started`, `process`, `time`, `uptime`,
  `signal`, `code`, `address`, `thread`, `thread-name`, `pc`, `sp`), then
  sections, each a line `-- name` - `text`, `work`, `log`, and on Linux
  `status`, `maps` and `backtrace` - and last `-- end`. The `build-id` names
  the binary whose symbols resolve the addresses - the executable's GNU build
  id on Linux, its PDB's GUID and age on Windows, with `image-key` the time
  stamp and size a symbol server keeps the executable under - and `load-base`
  and `pc` give the offset. On Windows `signal` is the exception's code in hex,
  with its name (`SIGABRT` for abort, `PURE_VIRTUAL_CALL` for a pure call), and
  for an access violation `code` is what the access was - 1 a read, 2 a write,
  3 an execute - at `address`. `text` and each `work` are as long as their
  heading says (`-- work <thread> <length>`), whatever they hold. `log` is the
  last 16 KiB the log was given, kept by its sink, so the lines the file's
  buffer lost with the process are there.
- **What the application adds:** `set_crash_report_text` - a version and build,
  at most 4 KiB, set early and again when something changes - and the work a
  thread has in flight, with `add_crash_work` and `remove_crash_work`: at most
  64 pieces of 1 KiB, each the calling thread's. Both are kept where the
  handler reads them without a lock, behind a sequence lock, so neither is torn
  into a report.
- **The next start.** A reporter, as it starts, makes a report of each `.part`
  file whose writer died more than a minute ago (it reads as not complete),
  removes the oldest beyond the sixteen newest, and keeps the minidumps of the
  four newest alone - one can be tens of megabytes, and an application that
  never deals with its reports would otherwise keep sixteen - removing too a
  minidump that has no report and one whose writer died. The
  application finds them with `pending_crash_reports`, reads one with
  `read_crash_report` - `crash_report::dump` is the minidump beside it - and
  removes it, with its minidump, with `remove_crash_report`.
  `crash_report::shareable` is what may be sent on: without the work, whose
  paths are the user's, with only programs and libraries named in the memory
  map, and with `core::scrub_user_identity` leaving the account name out of
  `\users\`, `/users/` and `/home/` paths, the log's among them. The minidump
  holds what the process had in memory, and is the application's to send or
  not.
- **Sending** (`platform/crash_send.h`, `crash_send.cpp`). An application
  starts its text with `crash_run_text` - its release and build, and whether
  the run sends reports at all - which `read_crashed_run` reads back.
  `read_pending_crash_reports` reads what earlier runs left, and
  `send_crash_reports` decides each (`decide_crash_report_fate`): a report of
  a run that sends none, or one the user does not want sent, is removed; a run
  that may not report, or is offline, keeps it; the rest are posted to the
  destination's `/crash` as a form - the run's text, then what the report
  knows of the crash and its work by type and stage alone - with a zip of the
  shareable report, the minidump and the crashed run's log, where that is
  still the previous log. Each file of the zip is stored, or deflated by the
  application's compressor (`crash_report_destination::deflate`), libdesktop
  linking none; a minidump that would take the zip past what the host takes
  is left out. The newest goes first. A report the host took or refused is
  removed; one it did not take - the transfer failed, or the host could not,
  timed the request out or asked for fewer (408, 429) - is kept for the next
  start, and so is every report still to go after it, which the host would
  answer no differently. One instance deals with the reports at a time
  (`try_lock_instance`): another started meanwhile leaves them to it, and does
  not send one that it has dealt with. `test_crash_post` stands in for the
  network.

## Tests

`libdesktop_platform_tests`, in `tests/platform/`, under the CTest label
`libdesktop-platform`, links platform alone and holds the resource lock
`libdesktop-clipboard`. On both systems it covers the services, among them the
names made from the application's and the stand-ins that answer unavailable;
atomic writers and what a commit is held to - nothing replaced, the file
expected, validation, an original kept under a free name and put back, a staged
copy, a read-only one given up and removed, a stage written anywhere - and a
file moved the same way; a child process's lines and exit code on the UI
thread; image decoding's limits and probe; a surface encoded as a PNG and
decoded again; web requests against a scripted server on 127.0.0.1
(`loopback_http`, over Winsock or POSIX sockets) - the synchronous client,
`fetch`, and where a response came from, redirected or not, by both clients,
with `data:` URLs read and answered by both; crash reports' run text read
back, and reports sent to a stand-in host - a zip read back for its files,
stored or deflated, a log outside the crash's minutes and a minidump over the
limit left out, each report kept, dropped or removed as the host and the policy
answer, the newest first and the rest left for the next start once the host has
not taken one, and left to the instance dealing with them; and, off Windows, the pickers and
the form dialog answering unavailable with no hook and handing the hook what
they were given, as the message boxes and choices do.

The backends' own tests are in folders named as theirs are:

- `tests/platform/sdl/` and `tests/platform/posix/` hold what the SDL and
  POSIX backends do wherever they are built. The SDL tests cover an audio
  endpoint played to SDL's dummy driver (`SDL_AUDIO_DRIVER` in the environment
  runs them against a real device); images decoded from bytes the tests hold -
  a PNG's straight alpha, a BMP's alpha mask, JPEG within its tolerance in every
  EXIF orientation and in CMYK, probes, reductions and limits, and what is
  corrupt, in a format nothing decodes, or missing; the display a rectangle of
  pixels is on; an offscreen application window over SDL's offscreen video
  driver, shown to the application and never to a display, with its menu and
  tooltip popups, which that driver makes as windows of their own, placed in
  screen coordinates, painted and given posted input; and the file and image
  clipboard and dropped files - the paths a clipboard lists, files, a cut and a
  picture put on SDL's clipboard and pasted back, and synthetic SDL drop events
  delivered to windows made with and without `accepts_drops`. They run on SDL's
  offscreen video driver, which keeps the clipboard inside the process and says
  so once a run; `SDL_VIDEODRIVER=x11` or `wayland`, with a display, runs them
  against the desktop's own clipboard, and a driver that will not start fails
  the run rather than skipping a test. The POSIX tests cover instance requests
  and signals, in one process and across processes, and the descriptors they
  leave; starting programs; the crash guards; a file's identity, moves and
  deletes held to the file a token pinned, commits that replace nothing where
  renames always replace, and commits refused where another file has been
  renamed over the destination they hold or a link put in its place, with a
  stage whose name another file took left to that file; and the connectivity
  check, connection reuse, the proxy, digest-held downloads and the
  asynchronous session against the same server - its callbacks and their order,
  an error status, a redirect, what cannot be reached, a large body and a
  compressed one, cancelling before a request starts and part way through, and
  stopping with requests in flight and a callback running.
- `tests/platform/linux/` holds what only Linux has: the mount table - where
  the drive list and `is_network_location` agree on every mount - the Trash,
  phones and cameras over a fake device, the runtime folder instance sockets
  and locks live in, what `/proc` shows of a program started, what `xdg-open`
  is handed and what a console `open_terminal` starts is given, the
  freedesktop clipboard formats as pure functions and as SDL's clipboard holds
  them, a download's folder from `$XDG_DOWNLOAD_DIR`,
  and crash reports: child processes of the test program that fault for real (a
  null write, an abort, an illegal instruction, a division, a sent signal, a
  fault on a worker, stack overflows on the main thread, a `thread_init`
  thread, a serial executor and a pool worker, several threads at once, a
  handler that was there before and one that never finishes), read for the
  signal, the exit status, the text, the work, the build id and the parts a
  person reads, with the reports' reading, tidying and removal.
- `tests/platform/win/` holds the Windows backend's, under a manifest like an
  application's (`tests/tests.manifest`) - among them a prompt of the system's
  class, put up cloaked and off the screen, read and answered as an agent
  session answers one, a commit's destination held against writers and
  renames as it validates, and crash reports: child processes of the test
  program that crash for real (an access violation on the main thread and on a
  worker, an abort, an invalid parameter, a pure virtual call, stack overflows
  on the main thread and a `thread_init` thread, and several threads at once),
  read for the exception, the exit code, the text, the work, the thread's name,
  the PDB and image the report names, the minidump beside it and what the
  application was told, on which thread; with the minidumps' tidying.

Under the same label:

- `libdesktop-platform-smoke`, on Windows, is a program declared with
  `libdesktop_add_app` that reads back its `EMBED` file;
  `libdesktop-platform-ui-pump` runs it through `platform::run`, where a
  console mode's worker queues UI work and runs it with `pump_ui_tasks` while
  the UI thread waits for it.
- `libdesktop-platform-agent` serves an agent session from it over real pipes:
  `server/discover`, a tool run on the UI thread and one answered from a
  worker, nothing but the protocol on stdout, no other program opened until the
  application allows it, and the end of input ending the process.
- `libdesktop-platform-ui-wait`, on both systems, runs it through
  `platform::run`; the UI thread waits on an event that a task queued for it
  sets, and on one that the application's idle work sets.
- On Linux, `libdesktop-platform-audio` holds an audio output past the end of
  `platform::run`, to check it is closed before SDL quits;
  `libdesktop-platform-crash` crashes inside `platform::run` and finds the
  application's text and the log's last line in the report; and
  `libdesktop-platform-x11-guard` has the X server answer BadWindow to a message
  for a window that has gone, as SDL's wake-up can, and the process lives - it
  is skipped where no X server answers.

## Known gaps

- Some desktop integration is missing on Linux (and `begin_file_drag`,
  `movie_writer`, `can_print`, `can_show_file_properties` and `can_send_mail`
  are unavailable on macOS too): the stand-ins
  [above](#the-unix-backends-linux-and-macos) answer as failures or absences.
- Linux decodes PNG, JPEG and BMP alone, where WIC also decodes GIF, TIFF and
  ICO among others.
- Menus and completion popups are untried on a desktop Wayland compositor,
  which places popups itself and may give a tooltip popup no input.
- Instance requests carry no activation token, so a Wayland compositor may
  refuse the focus a forwarded launch asks for.
- On Linux, audio latency beyond SDL's own buffer is not counted in an output's
  `time()`, and SDL reports nothing when the last device goes with no
  replacement.
- A Linux crash report has the faulting thread's backtrace alone.
- On Windows, what fast-fails - a `/GS` stack-cookie failure, a Control Flow
  Guard violation, heap corruption the heap itself detects - ends the process
  before any handler runs, so only Windows Error Reporting records it. A crash
  that holds a lock the minidump needs - the loader's, or the heap's - leaves
  its report without one once the twenty seconds pass.
- The system's libjpeg, which Linux JPEG decoding loads privately, still calls
  its own functions through the program's dynamic symbols: a program that
  exports a libjpeg of its own there - linked with `-rdynamic`, or with a shared
  library that calls libjpeg - takes those calls, and its JPEGs then decode
  unreliably. Diffractor and ImageWalker export none.
- On Linux a message box or a choice asked off the UI thread, or once the
  application has no window left to show it over, answers as unavailable -
  `none`, 0 - and is logged, where Windows shows its own; one asked before the
  first application window is made is SDL's.
- Windows' `is_screen_locked` says locked in a session with no input desktop of
  its own to open, such as a service's or a disconnected remote one's.
- A key `post_key` queues on Linux types no text, as SDL's text is an event of
  its own.
- The Windows backend's `#pragma comment(lib)` directives name several
  libraries it does not use.
