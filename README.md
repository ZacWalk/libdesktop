# libdesktop

[![Build](https://github.com/ZacWalk/libdesktop/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/libdesktop/actions/workflows/build.yml)

A desktop platform in C17 for Windows, Linux and macOS: seven static libraries, each built on those beneath it, so an
application links the highest it uses. Windows is native - Win32, Direct3D 11, DirectWrite, UI Automation; Linux and
macOS run over SDL3, with Pango, CoreText and AppKit where the system's own does better. `text`, `draw` and `ui` make no
system call and are tested anywhere; `sys` is the operating system without windows; `platform`, at the top, is the
window system and wires the rest. Every layer allocates through the allocator the application gives it.

| CMake target | Prefix, header | What it holds |
| --- | --- | --- |
| `libdesktop::base` | `ld_`, `libdesktop/base.h` | The helpers every layer uses over `dd.h`'s types: checked views and their accessors, the bounded text buffer, points, sizes and rectangles, `LD_CHECK` |
| `libdesktop::text` | `txt_`, `libdesktop/text.h` | UTF-8 and UTF-16, case, natural order, wildcards, fuzzy matching, dates, numbers, base64, JSON read and written; the text buffer, syntax highlighters, Markdown and table layout |
| `libdesktop::sys` | `sys_`, `libdesktop/sys.h` | Files and folders, mapping, threads, locks, the pool and strands, time, processes, the environment, the CPU, settings, the log, crash capture, launching, the Trash, thumbnails, and the system heap as an allocator |
| `libdesktop::web` | `web_`, `libdesktop/web.h` | HTTP over WinHTTP or libcurl, verified downloads, crash sending |
| `libdesktop::draw` | `draw_`, `libdesktop/draw.h` | Colours, surfaces and transforms, the draw list, the CPU rasteriser, the glyph atlas and the text engine's seam, colour grading, panoramas |
| `libdesktop::ui` | `ui_`, `libdesktop/ui.h` | Windows' slots and the views in them, the built-in controls, events, bindings and templates, commands and menus, popups and dialogs, transitions, the semantic snapshot and agent mode |
| `libdesktop::platform` | `pf_`, `libdesktop/platform.h` | The loop, windows and popups, input and the IME, the clipboard, drags, system dialogs, audio, presentation, textures, accessibility, and the agent's transport |

## Using it

Fetch libdesktop at a pinned commit, or build against a sibling checkout, and declare the application with
`libdesktop_add_app()`, which generates its manifest, icon and version resources, embeds its `EMBED` files and links
`libdesktop::platform`:

```cmake
if(NOT DEFINED FETCHCONTENT_SOURCE_DIR_LIBDESKTOP AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../libdesktop/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_LIBDESKTOP "${CMAKE_CURRENT_SOURCE_DIR}/../libdesktop" CACHE PATH "")
endif()
include(FetchContent)
FetchContent_Declare(libdesktop
    GIT_REPOSITORY https://github.com/ZacWalk/libdesktop.git
    GIT_TAG        <full commit SHA>)
FetchContent_MakeAvailable(libdesktop)
libdesktop_add_app(myapp SOURCES src/main.c ICON src/res/myapp.ico DESCRIPTION "My application")
libdesktop_add_agent_test(myapp)
```

A window holds views. A view is a constant definition and one block the application owns; it hears what its
controls mean through one callback, and the application writes its block and calls `ui_update`
([examples/hello](examples/hello/hello.c) is a whole application):

```c
#include "libdesktop/platform.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/ui.h"

#include <stdio.h>

enum { WINDOW_MAIN = 1, SLOT_MAIN = 1, ID_COUNT = 1, ID_PRESS };

typedef struct hello_view
{
	ui_view view; /* the header: its definition, its size, its name */
	ui_box_state column;
	ui_label_state count;
	char count_text[64];
	ui_button_state press;
} hello_view;

static const ui_def hello_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 16, .gap = 12, .state = offsetof(hello_view, column)},
	{.kind = UI_LABEL, .id = ID_COUNT, .state = offsetof(hello_view, count),
	 .buffer = offsetof(hello_view, count_text), .capacity = sizeof(((hello_view*)0)->count_text)},
	{.kind = UI_BUTTON, .id = ID_PRESS, .state = offsetof(hello_view, press), .text = DD_STR("&Press me"),
	 .flags = UI_PRIMARY},
};

static const ui_slot slots[] = {{.slot = SLOT_MAIN, .dock = UI_FILL}};
static hello_view hello = {.view = {.def = hello_def, .count = 3, .size = sizeof hello, .name = DD_STR("hello")}};
static int presses;

static uint32_t hello_heard(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	if (e->type == UI_EV_PRESS && e->id == ID_PRESS)
	{
		presses += 1;
		(void)snprintf(hello.count_text, sizeof hello.count_text, "Pressed %d times.", presses);
		ui_update(view, ID_COUNT);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

static dd_status hello_start(void* ctx, const pf_start* start)
{
	const pf_window_desc desc = {.title = DD_STR("Hello"), .size = {480, 320}};
	ui_window* w;
	dd_status status = pf_window_open(WINDOW_MAIN, &desc);
	(void)ctx;
	(void)start;
	if (status != DD_OK)
	{
		return status;
	}
	w = pf_window_ui(WINDOW_MAIN);
	ui_window_set_slots(w, (ui_slot_list){slots, 1});
	return ui_window_set_view(w, SLOT_MAIN, &hello.view, hello_heard, NULL);
}

int main(void)
{
	const pf_config config = {.name = DD_STR("Hello"), .alloc = sys_heap_allocator()};
	const pf_app app = {.start = hello_start};
	return pf_run(&config, &app); /* names the application - its log, settings and folders - and runs its loop */
}
```

- `pf_run` owns the loop; an application is `start`, a game's fixed `step` and `stop`
  ([platform.md](docs/platform.md#an-application)).
- Every application serves agent mode: `-mcp` serves its windows to an agent over the Model Context Protocol, and
  `-tool:` calls one tool from the command line ([mcp.md](docs/mcp.md)).
- Every public header compiles alone, as C and as C++; include a layer's umbrella or the headers it names.

## Building and testing

The local `dd` wrapper - `.\dd.ps1` on Windows (PowerShell 5.1 and 7+), `./dd` on Linux and macOS - finds Visual
Studio on Windows and drives CMake and CTest through `CMakePresets.json`:

```powershell
.\dd.ps1 build                                    # Debug and Release
.\dd.ps1 test                                     # every suite, in both configurations
.\dd.ps1 asan                                     # Debug with AddressSanitizer (and UBSan on Linux)
.\dd.ps1 test -L headless                         # the suites that need no one at the desktop
.\dd.ps1 test -L libdesktop-ui                    # one layer: libdesktop-base, -text, -sys, -web, -draw, -ui, -platform
.\build\debug\libdesktop_ui_tests.exe "core_input.*"   # the cases whose names match
ctest --preset debug -L headless --no-tests=error # again, without building
```

Each layer's tests are programs in C on `tests/dd_test.h`, which print their case and check counts. `libdesktop-headers`
compiles every public header alone, as C and as C++; `dd-h` holds the vendored `dd.h` to its master; `alloc-sites`
finds no allocation outside the system heap `sys` provides. Linux needs GCC 13 or later, Ninja, Pango, libcurl,
libjpeg-turbo and the X11, Wayland and audio packages SDL3 builds against, which the
[CI workflow](.github/workflows/build.yml) lists; macOS needs the Xcode Command Line Tools and Ninja.

## Documentation

- [base](docs/base.md), [text](docs/text.md), [sys](docs/sys.md), [web](docs/web.md), [draw](docs/draw.md),
  [ui](docs/ui.md) and [platform](docs/platform.md): each layer's headers, contracts, backends and tests.
- [mcp](docs/mcp.md): agent mode - a session's switches, tiers and tools, the hooks an application answers, and the
  Python client that drives any application.
- [AGENTS.md](AGENTS.md): the rules for contributors and coding agents.

## Licence

MPL-2.0; see [LICENSE](LICENSE). A program that links libdesktop statically, as every consumer does, may be under any
licence. Changes to libdesktop's own files stay under the MPL-2.0, and anyone distributing a program that includes
libdesktop must tell its recipients where to get libdesktop's source code.