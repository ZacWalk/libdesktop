# libdesktop

libdesktop (`pf_` at the platform layer) is seven [C17 static libraries](docs/design.md#the-layers), not an app:
native on Windows and over SDL3 on Linux and macOS. [dd's docs](../dd/README.md) hold the workspace's shared rules.

## Commands

Run from the repository root: `.\dd.ps1 <command>` in PowerShell on Windows, `./dd <command>` on Linux and macOS.

| Task | Command |
| --- | --- |
| Build Debug and Release | `.\dd.ps1 build` |
| Test, headless | `.\dd.ps1 test-debug` (`test-release`; `test` for both) |
| One layer's suites | `.\dd.ps1 test-debug -L libdesktop-ui` (`-base`, `-text`, `-sys`, `-web`, `-draw`, `-platform`) |
| One suite | `.\build\debug\libdesktop_ui_tests.exe "core_input.*"` |
| One case | `.\build\debug\libdesktop_ui_tests.exe "core_input.tab_order"` (`--list` names cases) |
| Sanitizers | `.\dd.ps1 asan` |
| Format | `.\dd.ps1 fmt` |

## Layout

- [Source and target map](docs/design.md#where-this-lives); UI kinds reach the core only through `src/ui/ui_internal.h`.
- `src/platform/pf_*.c` is shared; native backends implement `include/libdesktop/platform/backend.h`.
- `cmake/libdesktop_add_app.cmake` provides `libdesktop_add_app()` and `libdesktop_add_agent_test()`.
- `tests/ui/ui_test_support.h` supplies UI without a window; `tests/sys/sys_test_temp.h` supplies isolated folders.
- `examples/hello/hello.c` is the minimal app and agent smoke fixture; [the Python client](docs/mcp.md#the-python-client)
  scripts agent sessions and screenshots.

## Rules

- **Layers point one way:** `text`, `draw` and `ui` make no system calls; a
  [host table](docs/design.md#the-host-tables) change reaches all implementations, including test hosts.
- **Fence system code** in CMake-selected files; public headers include no OS headers
  ([c.md](../dd/docs/c.md#the-operating-system-and-fenced-files)).
- **Implement the entire backend seam** in Debug and Release; use `DD_UNSUPPORTED` and `pf_capabilities` for missing
  features, never a success result.
- **Use caller storage and allocators** ([design](docs/design.md#memory)); `pf_config.alloc` must be safe from any thread.
- **The loop owns** windows, UI, view blocks and bound records; workers reach them only through `pf_post` or `pf_post_block`.
  `pf_window_open`, `pf_pump`, `pf_step_rate` and `pf_system_listen` enforce [loop affinity](docs/design.md#threads).
- **Use the existing threads** ([design](docs/design.md#threads)): `dd_dispatch` for data-parallel work, `sys` strands
  for application background work.
- **A kind's state struct only grows** by appending fields to `include/libdesktop/ui/controls.h`
  ([ui.md](docs/ui.md#writing-a-kind)).
- **It names no application:** derive file, folder, settings and lock names from `pf_config.name`, keep platform messages
  in English, and leave domain services to the app.
- **The CRT and character set are the consumer's:** do not set `CMAKE_MSVC_RUNTIME_LIBRARY` or export `UNICODE`.
- **Errors are a `dd_status`**; `LD_CHECK` stops the program on a broken invariant, never on bad input
  ([c.md](../dd/docs/c.md#errors-and-checks)).
- **Test each capability headless** in its layer: Windows cloaking or SDL offscreen/dummy; clipboard suites share the
  `libdesktop-clipboard` lock, and intrusive cases need explicit [platform opt-ins](docs/platform.md#tests).
- **Every source file starts with the MPL-2.0 notice** the others carry, and keeps its CRLF line endings.

## Boundaries

- **Always:** build and test every consumer a change reaches: each builds this checkout, not its pin
  ([workspace.md](../dd/docs/workspace.md#what-depends-on-what)).
- **Ask first:** before changing a host table, the backend seam, `pf_config`, `pf_app`, the mailbox, a public header's
  contract, or the SDL3 pin.
- **Never:** edit `include/dd.h`, `tests/dd_test.h`, `cmake/dd-c.cmake` or `cmake/dd-h.cmake`; change dd's master and
  sync it ([dd-h.md](../dd/docs/dd-h.md#changing-it)).
- **Never:** add a compatibility alias, forwarding header or wrapper; change every consumer in the same step.
- **Never:** call `malloc` or `free` outside `src/sys/heap.c`; take the caller's allocator, arena or buffer.
- **Never:** make a golden from the new code's output; record it from an independent reference
  ([testing.md](../dd/docs/testing.md#a-test-that-can-fail)), and never touch `tests/data/golden` otherwise.
- **Never:** touch the user's clipboard, settings or files in a test; use `tests/sys/sys_test_temp.h` and the
  `LD_TEST_*` switches.

## Before finishing

1. Build: `.\dd.ps1 build`. Warnings are errors.
2. Test what the change touches - `.\dd.ps1 test-debug -L libdesktop-<layer>` - then `.\dd.ps1 test`, which includes
   `libdesktop-headers` (each public header alone, as C and as C++), `dd-h` and `alloc-sites`.
3. Sanitizers, which CI does not run: `.\dd.ps1 asan`. Then format: `.\dd.ps1 fmt`.
4. Build and test each consumer the change reaches: `.\dd.ps1 build` and `.\dd.ps1 test-debug` there.
5. After changing a layer, `./dd test` and `./dd asan` on Linux or in WSL, with the packages
   `.github/workflows/build.yml` installs.
6. Report the commands you ran, what failed, and the platforms you did not check.

## Documents

| Read | When |
| --- | --- |
| [docs/design.md](docs/design.md) | before changing how the layers fit, what they allocate, or which thread runs what |
| [docs/base.md](docs/base.md) | before changing `LD_CHECK`, the checked views or the geometry |
| [docs/text.md](docs/text.md) | before changing text: conversions, JSON, Markdown, the text buffer, syntax |
| [docs/sys.md](docs/sys.md) | before changing files, listings, threads, the pool, strands, processes, settings or the log |
| [docs/web.md](docs/web.md) | before changing the HTTP clients, downloads or crash sending |
| [docs/draw.md](docs/draw.md) | before changing the draw list, the rasteriser, its kernels, text, the atlas or textures |
| [docs/ui.md](docs/ui.md) | before writing a kind, or changing views, events, bindings, layout or commands |
| [docs/platform.md](docs/platform.md) | before changing the loop, a backend, presentation, or how an application starts |
| [docs/mcp.md](docs/mcp.md) | before changing agent mode, its tools or its session |
| [../dd/docs/apps.md](../dd/docs/apps.md) | to see what an application builds with libdesktop |
| [../dd/docs/memory.md](../dd/docs/memory.md) | before allocating, returning a result, caching, or handing data to another thread |
| [../dd/docs/threads.md](../dd/docs/threads.md) | before posting work, or applying a result on the loop's thread |
| [../dd/docs/testing.md](../dd/docs/testing.md) | before writing or changing a test or a golden |