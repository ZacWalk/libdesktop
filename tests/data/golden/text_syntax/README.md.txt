# libdesktop

[![Build](https://github.com/ZacWalk/libdesktop/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/libdesktop/actions/workflows/build.yml)

A general-purpose C++23 platform layer for desktop applications on Windows,
Linux and macOS: six static libraries, each built on the one before, so an
application links the highest it uses and gets those beneath it.

| CMake target | Namespace, header | What it holds | Platforms |
|---|---|---|---|
| `libdesktop::base` | `ld_`, `libdesktop/base.h` (C17) | The vocabulary every C layer shares: views, slices, strings, refs, the arena, the packed-result block, checked arithmetic, the status and error, `LD_CHECK`, `LD_STR`, and the points, sizes and rectangles the layers pass | Wherever a C17 compiler builds |
| `libdesktop::text` | `txt_`, `libdesktop/text.h` (C17) | The text and data no window needs: UTF-8 and UTF-16, case, natural order, wildcards, fuzzy matching, dates, base64, JSON read and written, and the helpers for strings and numbers | Wherever a C17 compiler builds |
| `libdesktop::sys` | `sys_`, `libdesktop/sys.h` (C17) | The system in C: memory pages and mapped files, files and folders as handles, the clocks and time zone, threads, locks and events, atomics, a worker pool, child processes, the environment, the processor's features, random bytes and the console | Windows (Win32), Linux and macOS (POSIX) |
| `libdesktop::web` | `web_`, `libdesktop/web.h` (C17) | The web client in C: requests and responses as data, a synchronous client and an asynchronous session, and the sending of crash reports, over WinHTTP on Windows and libcurl elsewhere | Windows (WinHTTP), Linux and macOS (libcurl) |
| `libdesktop::draw` | `draw_`, `libdesktop/draw.h` (C17) | Colours, pixel surfaces and their transforms, the draw list, the CPU rasteriser over the host's threads, colour grading, and the text seam with its glyph atlas | Wherever a C17 compiler builds; the text engines are DirectWrite (Windows), Pango (Linux) and CoreText (macOS) |
| `libdesktop::core` | `core::`, `libdesktop/core.h` | Strings and UTF-8, fuzzy matching, paths, dates, geometry, colours and pixel surfaces, containers and small utilities | Standard C++, everywhere |
| `libdesktop::platform` | `platform::`, `libdesktop/platform.h` | The application's lifecycle and event loop, native windows and input, files and settings, the clipboard, dialogs, the shell, terminal launching, child processes, tasks, the web client, crash reports, audio, images and embedded resources | Windows (Win32), Linux (SDL3), macOS (SDL3, AppKit/CoreServices) |
| `libdesktop::render` | `render::`, `libdesktop/render.h` | Draw and measure contexts on a window's surface - polygons with borders and gradients, text, textures - re-presenting only the region that changed; the software renderer and fonts | Windows (Direct3D 11 and software, DirectWrite), Linux (software over SDL/`SDL_GPU` Vulkan, Pango), macOS (software over SDL/`SDL_GPU` Metal, CoreText) |
| `libdesktop::ui` | `ui::`, `libdesktop/ui.h` | The element tree and flex layout, the frame every window, dialog, pane, menu and bubble is, drawn controls, the menu bar, the title and status bars, boxes with completions and breadcrumbs, search dialogs, 3D pie and activity calendar charts, commands, the text model, syntax highlighters (C/C++, C#, TypeScript/JS, Rust, Python, Markdown, PowerShell) and text views | Wherever the layers below build |

## Using it

Fetch libdesktop at a pinned commit, or build against a sibling checkout, and
declare the application with `libdesktop_add_app()`: it generates the manifest,
icon and version resources, registers the `EMBED` files and links
`libdesktop::platform`. The application links `render` or `ui` itself:

```cmake
# A sibling checkout wins, so a local libdesktop edit reaches the app with no commit.
if(NOT DEFINED FETCHCONTENT_SOURCE_DIR_LIBDESKTOP
   AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../libdesktop/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_LIBDESKTOP "${CMAKE_CURRENT_SOURCE_DIR}/../libdesktop" CACHE PATH "")
endif()
include(FetchContent)
FetchContent_Declare(libdesktop
    GIT_REPOSITORY https://github.com/ZacWalk/libdesktop.git
    GIT_TAG        <full commit SHA>)  # the pin records what the app was verified against
FetchContent_MakeAvailable(libdesktop)
libdesktop_add_app(myapp SOURCES src/main.cpp ICON src/res/myapp.ico DESCRIPTION "My application")
target_link_libraries(myapp PRIVATE libdesktop::ui)
```

The simplest application is a [shell](docs/ui.md#the-shell): one window, a menu
bar over content [composed](docs/ui.md#composing-an-interface) of columns, rows
and controls, with no drawing code ([examples/hello](examples/hello/main.cpp) is
a whole one):

```cpp
#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/shell.h"

struct hello final : ui::shell
{
	bool _hidden = false;

	hello() : shell({.title = "Hello", .client_size = {480, 320}}) {}

	ui::element_ptr make_content() override
	{
		return ui::column({.gap = 8, .padding = 16},
		                  ui::heading("Settings"),
		                  ui::checkbox("Show hidden files", _hidden, [this](const bool on) { _hidden = on; }),
		                  ui::row({.gap = 8}, ui::label("Name"), ui::grow(ui::text_input("World"))),
		                  ui::grow(ui::tabs({{"General", ui::text("A page.")}, {"Advanced", ui::progress(0.4)}})),
		                  ui::row({.justify = ui::flex_justify::end, .gap = 8},
		                          ui::push_button("Cancel", [this] { quit(1); }),
		                          ui::push_button("OK", [this] { quit(0); }, ui::button_role::primary)));
	}
};

int main(int argc, char** argv)
{
	return ui::run<hello>("Hello", argc, argv); // names the app - its log, settings and folders - then runs it
}
```

- The application owns `main`, and [platform::run](docs/platform.md#the-application)
  the lifecycle around it. A game or an emulator gives the shell a fixed-step
  loop; an application that needs more - several windows, a drawn caption -
  implements `ui::app` and a `ui::frame_host` itself
  ([docs/ui.md](docs/ui.md#the-application)).
- Every application has an [MCP server](docs/mcp.md): `-mcp` serves its window
  to an agent over the Model Context Protocol, and `-tool:` calls one tool from
  the command line. A shell turns it on with `return serve_agent(command_line);`
  in `parse_command_line`.
- Include a library's umbrella header, or make it the precompiled header; every
  public header also compiles alone, including what it uses.
  `libdesktop/version.h` gives the version built, as numbers the preprocessor
  compares (`LIBDESKTOP_VERSION_MAJOR`, `_MINOR`, `_PATCH`) and as text.
- The CRT is the application's choice: set `CMAKE_MSVC_RUNTIME_LIBRARY` before
  `FetchContent_MakeAvailable`, so libdesktop is built against the same one.
  Only the libdesktop targets the application links are built.

## Building and testing

On Windows (`.\dd.ps1`, works in Windows PowerShell 5.1 and PowerShell 7+),
Linux (`./dd`) and macOS (`./dd`), the local `dd` wrapper finds Visual Studio on
Windows and drives CMake and CTest through `CMakePresets.json`:

```powershell
.\dd.ps1 build                                   # Debug and Release (./dd build on Linux/macOS)
.\dd.ps1 test                                    # every suite, in both configurations
.\dd.ps1 asan                                    # isolated Debug build with AddressSanitizer (./dd asan on Unix)
.\dd.ps1 test -L headless                        # the same suites with no visible UI, offscreen frame checks included
.\dd.ps1 test -L libdesktop-ui                   # one suite: libdesktop-base, -text, -sys, -draw, -core, -platform, -render or -ui
.\build\debug\libdesktop_ui_tests.exe "*menu*"   # the tests whose names match
ctest --preset debug -L headless -V --no-tests=error   # rerun without rebuilding; release for Release
```

`libdesktop-headers`, labelled `headless`, compiles each public header alone in
a translation unit of its own. `libdesktop_render_bench` times the software
renderer's scenes with no window ([render](docs/render.md#tests)). Each suite
prints its own case and check counts, even on success; CTest counts entries,
not assertions.
On Windows, ASan intercepts access violations and stack overflows before the
application's crash reporter can reliably write a minidump; the four tests of
those reports remain in the ordinary Debug and Release gates, not the ASan run.
On Linux the same `./dd asan` command also enables fatal UBSan checks.

Linux builds all six libraries and suites, less the tests that need Windows:
the SDL and POSIX backends over its own services. CMake stops on a system with
no backend. It needs GCC 13 or later, Ninja, Pango, libcurl, libjpeg-turbo,
and the X11, Wayland and audio development packages SDL3 builds
against, which the [CI workflow](.github/workflows/build.yml) lists:

```bash
./dd test-release                                # or ./dd test for both Debug and Release
```

macOS builds all six libraries and suites over SDL3, POSIX, AppKit/CoreServices
and CoreText (requiring Xcode Command Line Tools and Ninja):

```bash
./dd test-release                                # or ./dd test for both Debug and Release
```

## Documentation

- [base](docs/base.md), [text](docs/text.md), [sys](docs/sys.md), [web](docs/web.md), [draw](docs/draw.md), [core](docs/core.md),
  [platform](docs/platform.md), [render](docs/render.md) and [ui](docs/ui.md): each library's headers,
  contracts, backends, tests and known gaps.
- [next_ui](docs/next_ui.md): the C17 ui's core, headless - the build, layout, the window's state, input and
  actions, the semantic snapshot and the paint pass, and how editing, controls, roots, views and the agent build on it -
  which grows beside `ui` until it replaces it.
- [next_platform](docs/next_platform.md): the C17 platform - the application and its one loop, windows keyed by the
  application's numbers, the Windows backend (its own window procedure, the drawn caption, DWM, per-monitor DPI, input
  and IME, popups, Direct3D 11 with the rasteriser behind it) and the seams the services fill - beside `platform` until
  it replaces it.
- [mcp](docs/mcp.md): the MCP server every application shares - a session's
  switches, tiers and tools, the hooks an application answers, and the Python
  client that drives any application and saves its screenshots.
- [AGENTS.md](AGENTS.md): rules for contributors and coding agents.

## Licence

MPL-2.0; see [LICENSE](LICENSE). A program that links libdesktop statically, as
every consumer does, may be under any licence. Changes to libdesktop's own files
stay under the MPL-2.0, and anyone distributing a program that includes
libdesktop must tell its recipients where to get libdesktop's source code.
