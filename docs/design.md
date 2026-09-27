# libdesktop design

libdesktop is the desktop platform the workspace's applications are built on: seven layers, each a static library in
C17 (DirectWrite's adapter alone is C++), and no application of its own. Windows is native; Linux and macOS run over
SDL3. This document is how the layers
fit together. The rules they follow are dd's - [c.md](../../dd/docs/c.md), [memory.md](../../dd/docs/memory.md) and
[threads.md](../../dd/docs/threads.md) - and what an application builds with them is
[apps.md](../../dd/docs/apps.md). Each layer has a document of its own: [base](base.md), [text](text.md),
[sys](sys.md), [web](web.md), [draw](draw.md), [ui](ui.md) and [platform](platform.md), with agent mode in
[mcp.md](mcp.md).

## The layers

```text
                 application
                      |
                  platform ................ the run, windows, input, presentation, the system's services
                 /    |    \
               ui     |     \
              /  \    |      \
           text  draw |      sys .......... the operating system without windows
              \   |   |     /  \
               \  |   |    /   web ........ the web client
                \ |   |   /    /
                   base ------+ ........... LD_CHECK, checked views, geometry
                    |
                   dd.h ................... the definitions every library shares
```

| Layer | Prefix | Target | Stands on | Holds |
| --- | --- | --- | --- | --- |
| base | `ld_` | `libdesktop::base` | dd.h | the trap and `LD_CHECK`, the checked accessors of dd.h's views, a bounded text buffer, points, sizes and rectangles |
| text | `txt_` | `libdesktop::text` | base | UTF-8 and UTF-16, case, natural order, wildcards, fuzzy matching, dates, numbers, base64, JSON; the text buffer, a source code lexer and highlighter, Markdown, table layout |
| sys | `sys_` | `libdesktop::sys` | base | files, folders and listings, mapping, threads, locks, the pool and strands, time, processes, the environment, the CPU, settings, the log, crash capture, drives, the Trash, folder watches, shell metadata and thumbnails, encodings, locale, single instance, launching, and the system heap |
| web | `web_` | `libdesktop::web` | base, sys | HTTP over WinHTTP or libcurl, synchronous and asynchronous; verified downloads; crash sending |
| draw | `draw_` | `libdesktop::draw` | base | colours and paints, surfaces, the draw list, the CPU rasteriser and its kernels, the glyph atlas, text over the text seam, textures, colour grading, panoramas |
| ui | `ui_` | `libdesktop::ui` | base, text, draw | windows' slots, views and their definitions, the kinds, input and events, bindings and templates, commands and menus, popups, transitions, the snapshot, the agent's tools |
| platform | `pf_` | `libdesktop::platform` | ui, draw, sys, base | the run and its loop, windows and popups, input and the IME, the clipboard, drags, dialogs, cursors, the tray, audio, presentation, the mailbox, accessibility providers, the agent's transport |

- **A layer includes and calls only the layers it stands on.** `text`, `draw` and `ui` make no system call and are
  tested on any system: what they need of it comes through [the host tables](#the-host-tables) `platform` fills.
- **`sys` links only the operating system's own libraries**, so a command-line tool takes `sys` and nothing above it,
  as libdos's `demu` and `dimg` do. `web` adds the system's libcurl off Windows; `platform` adds SDL3 off Windows; and
  the system text engines are a target of their own, `libdesktop::draw_native`, which `platform` links privately so
  that `draw` stays free of system calls.
- **System code is in fenced files** ([c.md](../../dd/docs/c.md#the-operating-system-and-fenced-files)), which CMake
  selects by system: `src/sys/{win,posix,linux,macos}` and the same under `src/sys/app`; `web`'s WinHTTP and libcurl
  clients and its files ending `_win`, `_posix`, `_linux` and `_macos`; `draw_native`'s engines - DirectWrite in the
  one C++ adapter, Pango, CoreText; `draw`'s SIMD kernels in `src/draw/kernels`, each held bit for bit to its plain-C
  twin; and `src/platform/{win,sdl,linux,macos}`, macOS's in Objective-C where only AppKit answers.

## Memory

The application provides the allocator ([memory.md](../../dd/docs/memory.md#the-allocator)): `pf_config.alloc` takes
it, every block the platform makes comes from it and goes back to it, and each other layer takes it - or an arena, or
the caller's buffer - in the call. The platform calls it on the loop's thread, on the pool while a frame is rasterised
and on any worker that makes a block to post, so it must be safe from any thread, as `sys_heap_allocator()` is.
`src/sys/heap.c` is the one file that calls the C runtime's allocator.

| Layer | Into the caller's memory | One block |
| --- | --- | --- |
| base | everything it writes | - |
| text | conversions, base64, numbers, the JSON writer, a Markdown line's spans, text taken out of a buffer; the JSON reader is a cursor and allocates nothing | a text buffer, an instance whose text and undo grow in a few large pieces; a parsed JSON or Markdown document, packed |
| draw | surfaces, sized by `draw_surface_layout`; text layouts, copied into the caller's arena; a texture may borrow the caller's pixels | a draw list, in the arena it was recorded into; the glyph atlas, the text cache, the texture table and a panorama's source, instances |
| sys | a path's state, by value; thumbnails' pixels; walks and transfers in the caller's scratch; the pool, a process and a queue's ring | the log and the task scheduler, instances; a listing or a process's captures kept whole, packed |
| web | a body, streamed in pieces | a host, an instance; a response kept whole, packed |
| platform | the scratch a picture is decoded in | each window and each audio handle; the clipboard's, a drop's and a dialog's results and a decoded picture, packed through the caller's `dd_pack` |

- **`ui` uses the application's storage**: view blocks and bindings, and the window's block. Justified tiles can
  allocate cached rows, `ui_agent_create` allocates a session, and a pack may allocate a result, all from allocators
  the caller supplies. A view's block lives from the call that shows it until the view's closed event; what is bound to
  a control - records, order, sections, templates - is held until it is bound again or unbound.
- **A frame is recorded, not built**: each view's commands go into the window's frame arena, which is reset, not freed,
  each frame. The atlas and the text cache keep two generations within a budget fixed when they are made, and the
  texture table a fixed number of slots, each named by a slot and a generation.

## Threads

The rules are [threads.md](../../dd/docs/threads.md)'s. libdesktop's threads are these:

| Thread | Runs | Hands its work over by |
| --- | --- | --- |
| the loop's | every window, its ui, the views' callbacks and blocks, the bound records, the agent's tools; the one thread that began the run (`pf_is_ui_thread`) | - |
| `sys`'s pool | data-parallel work through `dd_dispatch`, which returns once every task has run; the rasteriser's bands | returning: nothing it borrowed is in use after |
| `sys`'s strands | an application's background work, in queues served by priority on the pool's threads; a strand of concurrency 1 serialises its queues | `pf_post` or `pf_post_block` to the view that asked |
| the agent's reader | the client's lines, read from standard input | swapping one of two line buffers and waking the loop |
| a file dialog's (Windows) | `IFileDialog`, over its owner window, so the loop never nests | storing the answer in its job and waking the loop, whose next pass posts it to the view |
| `web`'s session | asynchronous requests, whose callbacks run there - and on WinHTTP's threads - never on the caller's | the application posts what they carry |
| audio's | the mix, on a thread the platform keeps | the handle's own calls, from the thread each names |
| the crash reporter | a report, from a thread of its own that the thread which crashed wakes and waits for; where it could not be started, the thread that crashed writes the report | the next start, which finds the report |

- **The mailbox is the one way in.** `pf_post` copies a token, the view's generation and at most `PF_POST_PAYLOAD`
  bytes; `pf_post_block` hands over a block from the run's allocator (`pf_allocator`), which the platform owns from
  then and frees on the loop's thread once the view has heard it, or if it never does; `pf_post_owned` copies a payload
  that owns something and calls the poster's discard on the loop's thread if no view hears it. The loop takes
  everything posted after events, backend work and agent delivery, before application steps. It delivers each item
  only to a view a window is showing, so mail for a view since closed is dropped. The view compares generations to
  drop work from an earlier showing.
- **The platform checks the thread**: `pf_window_open`, `pf_pump`, `pf_step_rate`, `pf_system_listen` and `pf_end`
  stop the program (`LD_CHECK`) when called off the loop's thread during a run.
  `pf_post`, `pf_quit`, the log and the settings may be called from any thread.
- **A library spreads its work through `dd_dispatch`**, which `sys_pool_dispatch` makes; it starts no thread of its own.

## The host tables

What a layer cannot call directly it calls through a table of functions another fills. A member added to a table
reaches every implementation:

| Table | Declared in | Filled by |
| --- | --- | --- |
| `ui_host` | `ui/host.h`: text, time and frames, popups, the clipboard, cursors, the IME, drags, accessibility, time formatting, textures, spelling, the caption's buttons | `platform` (`src/platform/pf_ui.c`), and ui's tests (`tests/ui/ui_test_support.c`) |
| `draw_text_host` | `draw/text_host.h`: faces, layout into lines and glyphs, line breaks, glyph rasters, font families | `draw_native`'s engines (`src/draw/win/text_dwrite.cpp`, `src/draw/pango`, `src/draw/coretext`), and the fixed test engine (`draw/test_host.h`, `src/draw/text_test_host.c`) |
| `txt_measure` | `text/measure.h`: the widths text layouts wrap by | the caller's text engine and font |
| `ui_kind_ops` | `src/ui/ui_internal.h`: a kind's layout, paint, input and snapshot | each kind, in `src/ui/controls` and `src/ui/core/layout.c` ([ui.md](ui.md#writing-a-kind)) |
| `ui_agent_host`, `ui_agent_transport` | `ui/agent.h`: windows, input, screenshots, the log, files, the protocol's lines | `platform` (`src/platform/pf_session.c`, over `pf_agent.c`'s transport) |
| `ui_agent_app`, `pf_app` | `ui/agent.h`, `platform/app.h`: an application's own tools, and its start, step and stop | every application |
| `dd_dispatch` | dd.h: work spread over threads | `sys_pool_dispatch` |

The platform's backends are not a table but a seam of named functions (`platform/backend.h`): the loop
(`src/platform/pf_*.c`) is written once and calls them, and CMake links one backend.

## Drawing

- **The draw list is the one seam** between what is drawn and what draws it: fixed-size tagged commands, with textures
  and text layouts by handle, held in the arena they were recorded into.
- **Each view is a layer**, kept between frames. Each command carries the id of the node it belongs to, so the damage
  is found by comparing a node's commands with the last frame's, and only the damage is drawn again.
- **The CPU rasteriser draws every list** but those Direct3D 11 draws on Windows, and every headless frame and
  screenshot. It makes the damage's glyphs resident, renders the layers, then replays the commands in bands of rows
  over `dd_dispatch`; its kernels - AVX2, SSE2, NEON, the best the processor runs, chosen once a frame - are held bit
  for bit to a plain-C twin, so a frame is the same pixels on any number of threads.
- **Text crosses one seam**, shaped by DirectWrite, Pango or CoreText so that it looks as each system draws it; its
  glyphs go to an atlas the rasteriser blends from and Direct3D samples.
- **Motion is data**: a definition's row and a slot name what animates, by which curve and for how long, when a control
  or a view is shown, hidden or swapped in, or a control's bounds change ([ui.md](ui.md)).

## Accessibility and the agent

- **Everything is derived from the definitions**: a control's kind gives its role, its label its name - a box with none
  takes the caption's before it - and its state its value; a collection's rows are read through its field table, and
  commands through the command table. The result is the window's snapshot.
- **On Windows**, `platform` answers UI Automation from the snapshot (`src/platform/win/access_win.c`,
  `uia_provider_win.c`): once a client asks, the tree takes a generation of it after each frame and each change, and an
  element that has gone answers `UIA_E_ELEMENTNOTAVAILABLE`. On Linux and macOS the snapshot is handed to
  `src/platform/sdl/access_sdl.c`, which has no provider yet.
- **The agent** ([mcp.md](mcp.md)) reads the same snapshot: views by name, controls by id and name. It presses, sets,
  selects and scrolls through the same events as input, and composes its screenshots from the window's layers on the
  CPU, so every application serves it and every application tests it, headless.

## The platforms

| | Windows | Linux | macOS |
| --- | --- | --- | --- |
| Windows and input | its own window procedure: a drawn caption (`WM_NCCALCSIZE`), DWM's dark caption, per-monitor DPI, the loop kept running through the move, size and menu loops; IMM32 placed at the focused edit; the pointer, the wheel and gestures | SDL3: windows and popup windows, input, the IME's area, the hit test of a drawn caption | as Linux, with AppKit for the caption's appearance, accent colour, contrast and title-bar insets, and the global menu bar |
| Services | the clipboard with text, files, PNG, DIB and HTML; OLE drags both ways; `IFileDialog` on its own thread; the taskbar's progress and the tray; power, setting and device notifications; WASAPI | SDL3: the clipboard by MIME type, file dialogs through the desktop's portal or zenity, drops in, the tray, the taskbar's progress, audio streams | SDL3 with macOS file dialogs, AppKit for dragging out and the system's spell checker |
| Presentation | Direct3D 11: one hardware device, made with video support; a flip-model swap chain per window, presented by its damage; each layer a texture updated in place; a list it cannot draw goes to the rasteriser, as does every window where there is no device, through GDI | `SDL_GPU` over Vulkan, uploading what the rasteriser changed; the window's surface otherwise | `SDL_GPU` over Metal, likewise |
| Text | DirectWrite | Pango, with FreeType and fontconfig | CoreText |
| Headless | cloaked windows | SDL's offscreen driver | SDL's dummy driver |

- **Each backend implements every function the seam names.** Where a system has no such thing, the call answers
  `DD_UNSUPPORTED` and `pf_capabilities` says so; it never reports a success it did not have.
- **SDL3 is pinned** in `cmake/dd-dependencies.json` and built from source, static.

## Where this lives

- **The layers' headers**: `include/libdesktop/<layer>.h` and `include/libdesktop/<layer>/`; `dd.h` is
  `include/dd.h`, a synced copy.
- **The sources**: `src/<layer>/`, with `src/sys/app` and `src/sys/files` (the application's and the file services),
  `src/ui/core` and `src/ui/controls`, `src/draw/kernels`, `src/draw/{win,pango,coretext}` and
  `src/platform/{win,sdl,linux,macos}`.
- **The targets**: `cmake/<layer>.cmake`, with `sys_app.cmake` and `sys_files.cmake` adding to `libdesktop-sys`, and
  `sdl3.cmake`; an application's executable is made by `libdesktop_add_app()` in `cmake/libdesktop_add_app.cmake`
  ([platform.md](platform.md)).
- **The tables**: `ui/host.h`, `draw/text_host.h`, `text/measure.h`, `ui/agent.h`, `platform/app.h`,
  `src/ui/ui_internal.h`; the backend seam is `platform/backend.h`.
- **The threads**: the mailbox is `platform/post.h` and `src/platform/pf_mail.c`; the pool `sys/pool.h`; strands
  `sys/tasks.h`; the agent's reader `src/platform/pf_agent.c`.
