# AGENTS.md

libdesktop is the platform layer the workspace's applications share: four
static libraries and no application of its own. The [README](README.md) maps the
libraries and has the build and test commands; `docs/` has a document for each
library and [one for the MCP server](docs/mcp.md) every application shares;
the workspace's root AGENTS.md says who consumes what, at which pin. Read them;
nothing here copies them.

## Non-negotiables

1. **The layers point one way: core ← platform ← render ← ui.** A library
   includes and calls only those beneath it. What a lower layer needs from
   above is a hook the application sets, never an include.
2. **OS code lives only in the backend folders, `src/<library>/<backend>`.**
   Windows builds `win`. Unix desktops share `sdl` (any SDL desktop) and `posix`
   (any POSIX system) over a per-OS folder: `linux` and render's `pango` on
   Linux, `macos` and render's `coretext` on macOS; core's `posix` sits over
   `linux` and `macos` the same way. Where each Unix answers its own way, the
   shared folders call a small seam declared in `src/core/posix/system.h` or
   `src/platform/posix/system.h` and implemented in `linux` and `macos`. `sdl`
   and `posix` make no call only Linux has. CMake picks the folders by system
   and stops where there are none. No public header includes an OS header but
   the semi-public `platform/win32.h` and `render/win32.h`, for an
   application's own Windows code; `platform/posix.h`, their shared SDL/POSIX
   counterpart, includes none and holds the test seams of the SDL and POSIX
   backends. `src/ui` has no OS folder: ui is written over `platform::window`
   and render's devices.
3. **The API is expressible on another OS.** Nothing Win32-shaped leaks into a
   portable signature: no `HWND`, no `HRESULT`, no resource ID, no hundredths
   of a decibel. Prefer neutral units - linear gain, normalised pan, Hz,
   physical pixels, UTF-8 `string_view` - and carry a native handle as
   `platform::native_window_handle`. A concept that makes sense on one platform
   alone belongs in the application.
4. **It names no application.** The name comes from `core::set_app_name`, and
   every file, folder, key and lock is named from it; the platform's messages
   are English and name nothing. Where libdesktop carries an application's
   values - `icon_index`, a command's `id` - the type is libdesktop's and the
   values the application's; library code names no value.
5. **Every backend, both configurations.** The backends each system builds
   implement what a portable header declares. A stand-in answers "not
   available", and a capability query false, never a success it did not have.
   Build Debug as well as Release - assertions compile only in Debug, which
   also checks the standard library's preconditions (MSVC's library,
   libstdc++'s assertions) - across Windows, Linux and macOS.
6. **No compatibility aliases or forwarding headers.** A rename moves every
   consumer in the same step: no `using old = new`, no header that only
   includes another, no wrapper kept for an old spelling.
7. **The CRT and the character set are the consumer's.** Nothing sets
   `CMAKE_MSVC_RUNTIME_LIBRARY`; every workspace consumer links the static CRT.
   `UNICODE` stays private to the Windows backends, so a consumer keeps its own
   character set - ImageWalker's historical `_MBCS` releases among them.
8. **A capability comes with a test,** in the suite of the library whose code it
   is: a core test links core alone, a render test render alone.
9. **Every source file starts with the MPL-2.0 notice** the others carry:
   libdesktop is MPL-2.0, and its consumers link it statically.

## Where code goes

- **By what it needs.** Nothing of the OS: core. Asks the OS or owns a native
  window: platform. Draws: render. Lays out, takes input through the element
  tree, or is a control or a view: ui.
- **In the backend folder of every system that shares it.** Over SDL - windows,
  the event loop, audio, the clipboard, message boxes, image decoding - in
  `sdl`; over POSIX - files, settings, processes, instances, launching, the web
  client, crash reports - in `posix`; Linux's alone - the mount table, the
  Trash, the freedesktop clipboard formats, X11 - in `linux`, and macOS's alone
  - AppKit/CoreServices desktop integration, Finder Trash, `NSMenu`, `ImageIO`,
  `FSEvents` - in `macos`, each implementing its half of the shared seams.
- **At the level that needs a capability, not the level that found it,** which
  is usually too specific. The clipboard shortcuts belong to `doc_view`, since
  a read-only transcript has no menu behind it either; a blockquote has a style
  of its own, `text_style::md_quote`, so a chat panel can mark whose turn it is
  without the Markdown model knowing what a turn is.
- **One consumer does not validate a shared component;** the second tests its
  design. When a second application needs what the first had, ask whether the
  first put it in the right place before copying its shape, and read the
  adopter's tests before replacing its code.
- **Keep libdesktop general-purpose.** Application-specific domain services
  (portable device/MTP/WIA import, disc burning, desktop wallpaper, or
  photo-manager shell verbs) belong in the application, not in libdesktop.
- **One tree, owned from the top down.** An application owns its window's frame
  and host, a host its elements, an element what it holds - by
  `std::unique_ptr` (`ui::element_ptr`, `ui::control_ptr`, `ui::controller_ptr`,
  `ui::frame_ptr`) or as members; nothing in the UI is shared, and no UI class
  uses `enable_shared_from_this`. A child refers up to its owner by reference;
  what refers sideways or may outlast its target keeps an id
  (`element::id()`, `frame::id()` with `ui::find_frame`) and finds it again at
  use, or borrows it (`platform::borrowed`), which answers null once it has
  gone; what is queued for later goes through a guard - an element's,
  controller's, frame's or host's own `guard()`, or a `platform::ui_scope` its
  object owns. A region of a window with a host of its own is a `ui::pane_of<Host>`, an
  element of its parent's tree that owns its host. Deleting an element,
  controller, frame or host during an event is safe:
  `platform::deferred_deletion` holds it until the event returns.
  `shared_ptr` is for immutable shared data, cross-thread blocks and
  `ui::command`. An element names everything it holds in `visit_children`, and
  one that draws anything of its own draws what it holds with
  `render_children`: a control left out is neither drawn nor reached. Controls
  belong to no frame (`ui::make_*`) and measure with the context their layout
  is given, never through a frame, because they are laid out before one finds
  them ([docs/ui.md](docs/ui.md#the-element-tree)).
- **Threads and async I/O.** Serve `platform::work_queue`s on the shared
  priority-aware, idle-shrinking thread pool via `platform::start_strand`
  (`max_concurrency = 1` preserves serialisation for spinning-disk scans or
  single-owner state without reserving an OS thread per queue); use
  `platform::start_thread` only for real-time loops or OS thread affinity.
  Batch concurrent file reads with `platform::read_files_async`, and keep
  `platform::spawn_child_process` pipe reading multiplexed asynchronously
  rather than one thread per pipe ([docs/platform.md](docs/platform.md#tasks)).
- **Accessibility.** Drawn controls and text elements expose semantic roles,
  names, states and bounds through `ui::accessibility_tree` and
  `platform::accessibility_provider` (UI Automation on Windows). Keep new
  controls represented there ([docs/ui.md](docs/ui.md#known-gaps)).
- **The Windows service layer asks nothing of an application.**
  `src/platform/win/os.h` names no application, writes no log and needs nothing
  of startup: a service takes what it needs - an owner window, a user agent, a
  path - and returns failure as a value; the `platform::` wrapper adds the
  policy, the application's name and the log.
- **Shapes shared with the sibling libraries match by convention, never by
  include.** `core::surface_view` shares the layout fields of libfiles' and
  libmug's `image_view`, with formats and orientations numbered alike;
  `core::view_as` and `view_of` cross by copying fields, and only the desktop
  view carries the full planar colour description. `platform::file_stream`
  answers libfiles' `stream` by its shape. Update the shared fields in all three
  libraries together.

## Changing an interface

A change here reaches every consumer. Each workspace consumer builds against a
sibling `../libdesktop` checkout, whatever its HEAD, so a local edit reaches it
with no publish step - which does not validate its published pin. Build them all
before calling a change done (the workspace's root AGENTS.md has the gate), and
publish libdesktop before a consumer's pin moves. A pure virtual added to an
interface breaks everything that implements it:

| Interface | Implemented by |
|---|---|
| `platform::window` | `win_window` (`src/platform/win/window.cpp`), `sdl_window` (`src/platform/sdl/window_internal.h`) |
| `platform::clipboard_bitmap` | `clipboard_bitmap_medium` and `clipboard_png` (`src/platform/win/files.cpp`), `pasted_picture` (`src/platform/sdl/clipboard.cpp`) |
| `render::draw_context`, `render::measure_context`, `render::draw_context_device` | Non-virtual concrete handles backed by a flat `render::draw_list` and compile-time `ops` tables (Direct3D, software, future Metal/SDL_GPU, and headless test fakes in `ui/test_support.h`); `ui::offset_draw_context` is a zero-vtable RAII origin shift |
| `ui::frame`, `ui::window_frame`, `ui::dialog_frame` | `frame_impl` (`src/ui/frame.cpp`), `ui::null_frame` - which every fake frame, the consumers' included, derives from |
| `platform::app`, `ui::app` | Every application |

## Build and test

`.\dd.ps1 test` is the gate: every suite, Debug and Release. The
[README](README.md#building-and-testing) has the commands for one suite, for
tests by name and for Linux. After changing any library, build and test on
Linux too, with the packages the CI workflow installs.

- Each library's suite is in `tests/<library>/`, under the CTest label
  `libdesktop-<library>`; its Windows-only files go in its `win/` folder, built
  on Windows alone. Platform's tests of the backends Linux builds go, like their
  code, in `sdl/` and `posix/` - what those backends do wherever they are built
  - and `linux/`, what Linux alone has.
- `libdesktop-headers` compiles each public header alone, in a translation unit
  of its own, at an application's warning level - MSVC's `/W4`, GCC's
  `-Wall -Wextra` - since what a header holds inline is compiled into the
  application. A header includes what it uses: the umbrella of the layer
  beneath, the headers of its own layer it names, and the standard library.
- Every suite uses one harness, `tests/test.h`: Diffractor's assertions, so a
  test moves between its suites and these unchanged. A test that asserts
  nothing fails. The headless fakes ui tests use are public, in
  `ui/test_support.h`, the headless window among them, so an application tests
  its panes through the frame layer as these suites do.
- A test makes files only through `platform::test::temp_files`
  (`platform/test_support.h`), whose folder the run removes, never with
  `temp_file` alone: a file a test leaves in the shared temp folder stays there.
  Applications' suites use the same owner.
- The platform and ui suites share the CTest resource lock
  `libdesktop-clipboard`, because both change the real clipboard; keep it on
  any suite that does. Their fixtures bound retries for a briefly busy
  clipboard, but never skip a failed round trip or change what the API does on
  failure, so where a session cannot open the clipboard those tests fail with
  access denied.
- `dd` (POSIX `/bin/sh` on Linux/macOS) and `dd.ps1` (Windows PowerShell 5.1 /
  PowerShell 7+) are small repository-owned wrappers over `CMakePresets.json`,
  `cmake` and `ctest`; pinned dependency fetching (RapidJSON and SDL3) lives in
  pure CMake in `cmake/dependencies.cmake` and `cmake/dd-dependencies.json`.

## Conventions

- C++23 in `snake_case`, indented with tabs; each library's names in its own
  namespace: `core`, `platform`, `render` or `ui`. A test seam is named
  `test_*`.
- `.clang-format` is the layout (tabs, Allman braces, 120 columns):
  `.\dd.ps1 fmt` applies it, given clang-format on PATH (Visual Studio installs
  one in `VC\Tools\Llvm\x64\bin`). Every target builds at `/W4` with no
  warnings, and the code is kept clean against the bug-finding and performance
  checks `.clang-tidy` names; a deliberate exception is a
  `// NOLINT(check): reason` on its line.
- Comments explain *why*, in a line; they do not narrate the next line.
- Diagnose a failure with its real error, through `core::log`, rather than
  failing silently.
- Documentation describes what is, in British spelling: no change log, no plan,
  and no history of what something used to be called. The README stays short;
  depth goes in `docs/`.
