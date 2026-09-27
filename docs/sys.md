# sys

sys is the operating system without windows, with the prefix `sys_`: files and folders, mappings, threads, locks, the
pool and strands, time, processes and their streams, the environment, the CPU, settings, drives, locale, a single
instance, launching, the Trash, shell metadata and thumbnails, crash capture, encodings, resources and the log. It
stands on dd.h and base alone ([the layers](design.md#the-layers)), and every layer above it calls sys rather than the
operating system, so each system call lives in one place. Its target is `libdesktop-sys`, alias `libdesktop::sys`;
`include/libdesktop/sys.h` includes every header, and a program may include only the one it needs.

## What an application wires libraries with

sys makes the pieces of [dd.h](../../dd/docs/dd-h.md#what-it-holds) an application hands to every library:

| Provider | Gives |
| --- | --- |
| `const dd_allocator* sys_heap_allocator(void)` | The C runtime's heap, counted, for any thread: the allocator an application may pass as its own. `sys_heap_usage_now()` says what it still holds. |
| `dd_dispatch sys_pool_dispatch(sys_pool* pool)` | The pool as a dispatch: `run` is `sys_pool_run`, `width` the participants. |
| `dd_file_reader sys_file_reader(sys_file* file)`, `dd_file_writer sys_file_writer(sys_file* file)` | An open file as dd.h's reader and writer. |
| `dd_file_reader sys_mapping_reader(sys_mapping* mapping)` | A mapping's view as a reader. |
| `dd_progress sys_cancel_progress(sys_cancel* cancel)` | A progress that asks the work to stop once the token is cancelled. |
| `dd_status sys_file_read_all(dd_string path, dd_slice_u8 out, size_t* size, dd_error* error)` | A whole file in a buffer of its size. |

Each provider's context is the object it is made from, which must stay alive, and not move, while it is used.
`src/sys/heap.c` is the one file of sys that calls `malloc` and `free`: the application's door to the heap, which the
[`alloc-sites`](../../dd/docs/build.md#the-checks) check allows for that reason. In a build without `NDEBUG` it keeps
each block's size in 16 bytes before it, and a free that names another size is a broken invariant (`LD_CHECK`).

## Memory and results

sys keeps [design.md's table](design.md#memory), in [memory.md's shapes](../../dd/docs/memory.md#results):

- **Nothing allocates** for time, paths, file information, system information and locks.
- **Bounded**: the caller's buffer holds a file read whole, a thumbnail's pixels, a setting's text and bytes, an
  environment variable (`sys_env_get`, `DD_NOT_FOUND` for one not set), and a path or a name.
- **Streamed**: cursors fill the caller's arrays with a folder's entries (`sys_dir_open`, `sys_dir_next`) and the log's
  kept lines (`sys_log_read`, whose `sys_log_cursor` says how many lines a reader that fell behind missed).
- **Packed**, through a `dd_pack`: a folder listed at once (`sys_listing_list`), the environment,
  captured output (`sys_process_capture`), the drives (`sys_drives_scan`), shell metadata, a crash report
  (`sys_crash_read`) and a watch's changes (`sys_watch_take`), each with its `SYS_*_MAGIC` and `SYS_*_VERSION`.
- **Scratch** is the caller's arena wherever a call needs working memory - a listing walked, a path converted, a
  command line built, a move to the Trash - given back before the call returns. A setting's list and an environment
  with overrides are read into the caller's arena and stay there (`sys_settings_get_list`, `sys_environment_with`).
- **Instances** are [one block](../../dd/docs/memory.md#instances-one-block): the log (`sys_log_size`, `_init`,
  `_create`, `_destroy`) and the scheduler (`sys_tasks_size`, `_init`, `_create`, `_stop`, `_destroy`). A settings
  store opens in a block of `sys_settings_size` (`sys_settings_open_*`) and has no close; its config's allocator,
  which must outlive it, gives its scratch - an INI store needs one, and any other without one encodes 2 KiB at most.
- **Kept allocators**: a watch (`sys_watch_open`, given back by `sys_watch_close`) and an instance receiver
  (`sys_instance_receive`) keep the allocator they are opened with, which must outlive them.

## Contracts

- **Handles** are small structs held by value or in the caller's memory, and a zeroed handle is none.
  `sys_file.native` is the Windows HANDLE, or the POSIX descriptor plus one, so a descriptor of zero is still open.
- **Strings** are UTF-8 `dd_string`s, not NUL-terminated. Paths, names and variables written to the caller's storage
  end in a NUL after their text, so they pass on to the system (`sys_env_get`'s `needed` counts it); a file's bytes and
  a setting's text and bytes are copied as they are.
- **Errors**: a call that can fail for a reason the caller must see takes a `dd_error`, which carries the system's own
  words; a null error is allowed.
- **Time, pages and mappings.** An instant counts 100-nanosecond intervals since 1601-01-01 UTC, Windows' FILETIME
  unit, on every system, and the calendar runs to 30827; `SYS_TIME_UNSET` marks a time the file system keeps none of.
  A reservation is address space with no backing until committed, aligned to `sys_allocation_granularity`: 64 KiB on
  Windows, the page size elsewhere. A mapping is read-only: its `view` is the bytes asked for, and `base` and
  `base_len` the whole mapping - `base` a `uintptr_t` to release and align by, never a pointer to read through.
- **Child lines.** `sys_process_run_lines` (`program.h`) reads a child's two streams on the calling thread as they
  come, each through its own `sys_line_splitter` with half the storage, so neither waits on the other. Once the child
  ends, up to 1 MiB more is read, so a descendant that keeps writing is not waited for; a line longer than its half is
  dropped and counted, and a child still running at the timeout is killed (`DD_TIMEOUT`).
- **A child's environment.** `sys_environment_with` (`program.h`) is this process's environment with NAME=VALUE
  overrides applied, for `sys_process_options.environment`: an override replaces the variable of its name - on
  Windows whatever its ASCII case - the last override of a name wins, one naming no variable is added at the end, and
  one without a name or an equals sign is refused (`DD_INVALID_ARGUMENT`).
- **A child's input.** A capture that feeds its child's input (`sys_capture_run`) writes it from a thread of its own
  without blocking on a child that never reads: the timeout and the kill still end the child, and the writer with it.
  A child inherits its three streams alone: on Windows through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, and none at all
  where it is given none.
- **Settings.** An INI store writes a change at once, or at the `sys_settings_commit` that ends a
  `sys_settings_begin` batch, so a burst of sets is one write; batches nest and are counted per store. A write reads
  the file again and merges it under a lock on `<path>.lock`, so two instances over one file keep each other's values,
  this store's winning where both set one, then replaces the file atomically. A value whose write failed stays in
  memory and goes with the next; stages a crashed write left are deleted at open. The store's text is compacted when
  its room runs short, so a value set over and over, growing, never fails a set its capacity allows.
- **File locks.** `sys_file_lock` and `sys_file_unlock` (`file.h`) lock an open file against other processes, shared
  or exclusive, waiting up to a limit: `LockFileEx` on Windows, `flock` on POSIX. A file replaced whole is locked
  through a sibling that is never replaced, such as `<path>.lock`. `sys_instance_lock` is one per user and session;
  a file lock is the file's, whoever opens it.
- **Launching.** `sys_launch` gives each argument as it is. On Windows a batch file runs in cmd.exe, which reads its
  command line, so its arguments are escaped for cmd.exe too, and an argument with a line break, or a batch file whose
  name holds `"`, `^` or `%`, is refused (`DD_INVALID_ARGUMENT`). `sys_launch_command_line` starts a program with a
  command line's tail as a user wrote it for a tool: the program is named once and the tail passed as it is on Windows,
  and split by `sys_split_command_args` (`program.h`, the inverse of `sys_quote_command_arg`) elsewhere. On Windows it
  refuses a batch file (`DD_UNSUPPORTED`), whose arguments go to `sys_launch` instead.
- **A single instance.** `sys_instance_receive` waits up to a second for an instance that holds the lock but no longer
  serves - one shutting down - and takes over from it. On Windows the request pipe must be the first of its name, so
  another process that holds the name is `DD_EXISTS`, and it is the user's alone; `sys_instance_send` speaks only to a
  pipe the user owns.
- **A test seam.** `sys_test_set_atomic_file_failure` (`path.h`) makes an atomic publish's stage or commit fail, or its
  stage names collide, process-wide until set back to `SYS_ATOMIC_TEST_NONE`, so a test sets it around one publish.

## Threads

[threads.md](../../dd/docs/threads.md#where-work-runs) says where work runs and [design.md](design.md#threads) names
libdesktop's threads; sys makes them.

- **The pool** (`pool.h`): `sys_pool_start` starts its workers and `sys_pool_stop` joins them; `sys_pool_run` runs a
  dispatch's tasks, the calling thread taking part, until every one has run. Idle workers spin a moment - longer while
  dispatches come back to back, down to a few microseconds when they do not - then park. The workers serve one
  dispatch at a time: a dispatch that finds them busy, another thread's or a nested one from a task of the pool, runs
  its tasks on its own thread as participant 0 instead of waiting. A pool allocates nothing and must not move between
  start and stop.
- **Strands** (`tasks.h`): a scheduler serves its strands on a pool of its own - the ready strand of the highest
  priority first, and of those the least recently served - in batches of up to 32 tasks run outside its lock. A batch
  that has run for about 4 ms gives the tasks it has not begun back to the front of their queue, so higher-priority
  work waits no longer than that. A post that finds every serving thread busy makes no system call.
  `sys_queue_post`, `sys_queue_replace` and `sys_queue_replace_after` are for payloads that own nothing, which a
  replace, close or stop may drop; their `_owned` forms take a discard callback that must not be null, and an accepted
  owned post either runs or invokes its discard outside the lock. A refusal leaves ownership with the caller.
  Replacement, queue close and strand stop discard waiting tasks, never tasks already taken for a batch; a replace while
  another thread's discards of the queue run is accepted, and what it drops waits behind them. `sys_tasks_stop` also
  discards work in unserved queues and waits for batches and callbacks to finish. The caller keeps queue and ring
  storage alive even before a strand starts, and serializes terminal scheduler operations.
- **A loop** (`loop.h`, `sys_loop_start` and `sys_loop_stop`) is the one place a thread is started for the
  application's own work. Inside sys the instance receiver runs on a loop, and the crash reporter, a scheduler's
  dispatcher and a capture that feeds its child's input each start a thread of their own.
- **The log** takes lines from any thread, and its observer is called holding the log's lock, so it must be quick and
  must not log. A line of up to 1 KB is written to the file outside the lock, so a slow disk holds up only the thread
  that logs.
- **Locks**: a `sys_mutex` is a reader-writer lock, unlocked when zeroed and not recursive: an SRWLOCK on Windows, and
  on POSIX a writer-fair word over a shared table of condition variables. A wait over several events is one call; on
  Windows `sys_event.native` is the event's HANDLE, for a wait that also pumps messages.

## Crash capture

`crash.h` writes a report of a crash into the application's data folder; a later start finds it, reads it
(`sys_crash_read`) and sends it or drops it, the sending being [web's](web.md#crash-sending).

- **One reporter per process**, installed by `sys_crash_install`, which installs nothing where the folder cannot be
  written. Everything a report is written with - the application's text (`sys_crash_set_text`, `SYS_CRASH_MAX_TEXT`
  bytes), the work in flight (`sys_crash_add_work`, up to `SYS_CRASH_MAX_WORK` pieces of `SYS_CRASH_MAX_WORK_TEXT`
  bytes), the log's tail and the signal stack - is static storage reserved at install, so a crash allocates nothing.
- **A reporter thread**, started at install, builds the report's text without the C runtime's formatting, which may
  take locale state the crashed thread holds, writes the report - on Windows the minidump beside it after - and then
  calls the application's `notify`, while the thread that crashed waits for it, 20 seconds at most. Where no reporter
  thread could be started, the thread that crashed writes the report itself and `notify` is not called; a crash of the
  reporter's own leaves no report. A `notify_only` reporter writes no file - a Store package's crashes reach its
  publisher through Windows Error Reporting - and still calls `notify`.
- **A broken invariant** is named: while the reporter is installed it sets base's trap hook, so the report of the abort
  after an `LD_CHECK` carries a `check:` line.
- **The report** is text - a title, `key: value` lines, and the sections `-- text`, `-- work` and `-- log`, ended by
  `-- end` - and one read back is packed (`SYS_CRASH_MAGIC`, "SYCR"). Its `frame:` lines are the crashed thread's
  stack, up to `SYS_CRASH_FRAMES` (64) from the crash outward, each `module+0x<offset>` where the system says which
  module holds it, else the bare address. The first is where it crashed; the rest are return addresses, which a
  symbolizer looks up one byte back. The local report keeps the log tail; its shareable copy omits that section
  and the work paths, retaining the stack and any process status and filtered maps.
- **On Windows** an unhandled exception, abort, an invalid parameter and a pure virtual call are reported, and heap
  corruption, an overrun stack buffer and a raised fail-fast are caught at their first sight by a vectored handler,
  before a handler further down can end the process unreported. While the reporter is installed, a Debug abort shows no
  message box. A `__fastfail` itself, and an abort or invalid
  parameter in a DLL's own static C runtime, reach none of these and leave no report. Until both
  files are written the reporter takes no lock and allocates nothing: it opens them through the kernel's own calls, so
  a crash that holds the heap's lock is still reported, and the minidump is written by the system's dbghelp. The report
  names the program's `load-base:` and its `build-id:`, the configured one or else the PDB's GUID and age. The reporter
  unwinds a copy of the crash's context by the modules' unwind data (x64 and ARM64; x86 has the crash's own address
  only) and names each module by the file the system mapped it from. Each thread sys starts, and the thread that
  installs the reporter, keeps 32 KB of its stack for the handler (`SetThreadStackGuarantee`), so a stack overflow still
  leaves a report.
- **On Linux and macOS** a handler for SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT and SIGTRAP wakes the reporter, waits,
  and then gives the signal to the handler set before install, or with none ends the process with the signal's default
  disposition: a fault is passed on by putting that handler back and returning, so a handler that recovers (a guard
  page, a mapping's SIGBUS) still does. It runs on an alternate stack, which is per thread: the installing thread is
  given a static 64 KB one where it has none, and each thread sys starts has one of its own for its life, so a stack
  overflow on it is reported; a thread sys did not start has none unless its owner set one. The handler walks the
  stack with glibc's or Apple's `backtrace`, whose unwinder install loads first, and drops its own frames, those
  before the crash's. The crash signals are unblocked for the walk and a fault in it ends the walk, not the process:
  glibc's unwinder reads the code at a program counter it has no unwind data for, which faults where a bad pointer was
  called. Where the walk stops short of the crash, Linux walks again from the caller, as though the function that
  crashed were a leaf (x64 and ARM64); where it cannot, and on macOS, whose walk passes over the frame that crashed, the
  crash's address is put first and the handler's frames kept. Linux names each frame's module from `/proc/self/maps`,
  and macOS writes bare addresses. `build-id:` is the configured one or "none", with no load base or minidump; Linux
  adds `-- status` and `-- maps` from `/proc/self`, cut at 8 KB and 1 MB.

## Behaviour that differs by system

- **Files.** Windows enforces the share modes and POSIX does not, so `SYS_SHARE_ALL` - DOS's sharing without SHARE - is
  the mode POSIX matches. A folder does not open as a file on either system (`DD_IS_DIRECTORY`).
- **Attributes and times.** The four DOS bits are kept on Windows as Windows keeps them. On POSIX read-only is a missing
  write permission, and the other bits live in the `user.DOSATTRIB` extended attribute as text such as `0x22`, as Wine
  and Samba keep them. Linux (statx) and macOS read a creation time where the file system keeps one, and
  `sys_path_set_times` cannot set one on POSIX (`DD_UNSUPPORTED`).
- **Renames.** `sys_path_rename` never replaces: Windows uses `MoveFileExW` without a replace flag, macOS `renamex_np`
  with `RENAME_EXCL`, and Linux `renameat2` with `RENAME_NOREPLACE`, or, on a file system without it, a check that the
  target is free and then a rename.
- **Folder chains.** `sys_dir_create_chain` accepts a link to a folder as an existing prefix, but refuses a link to
  a file or a missing target.
- **Long paths.** A Windows path may run to 4,095 UTF-16 units once resolved (`SYS_WIN_MAX_PATH`), not 32,767, so
  one held in a frame keeps the frame within the 16 KB [c.md](../../dd/docs/c.md#the-language) allows.
  `sys_win_path_make` resolves a path with `GetFullPathNameW` and prefixes one of 240 units or more with `\\?\`
  (`\\?\UNC\` on a share); a longer path, invalid UTF-8 or a name it cannot resolve is refused, never cut short.
- **Identity.** `sys_path_key` gives the spelling that two paths share when they name one file: Windows turns '/' into
  '\' and folds case with `LCMapStringEx` in the invariant locale, macOS folds ASCII case only, and Linux keeps the
  spelling. `sys_path_contains` compares whole names, so "C:\photo" does not contain "C:\photos".
- **Standard streams.** `sys_stream_write` writes bytes as they are; on a Windows console `sys_console_write_text`
  writes UTF-8 as UTF-16, so the text shows whatever the console's code page, which is left as it is.
- **Child processes.** POSIX starts a child with `posix_spawnp`, which leaves it no descriptor but its three streams
  where the system can close the rest (glibc 2.34 and later, macOS); a pipe write holds SIGPIPE back, so a reader that
  has gone reports `EPIPE`; and a child killed by a signal reports 128 plus the signal. A `kill_tree` child is ended
  whole: a job object on Windows, a process group on POSIX.
- **The watch.** When a take fails - its scratch or its block refused - Windows and Linux report the roots whose
  changes were lost as changed in the next take; macOS reports every root. A macOS FSEvents gap or recursive rescan
  notice also reports every root. macOS ignores a delayed, creation-only event for a root that still has the same
  file identity it had at open. It still reports creation of a new folder and changes to an existing root.
- **The Trash** (`sys_trash_name` names it) is the Recycle Bin on Windows, and on macOS `NSFileManager`'s, which an item
  on a network volume cannot go to. On Linux it is the freedesktop Trash 1.0: the home Trash under `$XDG_DATA_HOME` (a
  relative value ignored; in a Flatpak, the host's `$HOME/.local/share/Trash`) or a volume's own, the `.trashinfo`
  written before the item moves. Network, Windows and memory mounts are refused, as is a move where an atomic rename
  cannot protect an existing entry from replacement.
- **INI settings.** A file that exceeds the store's entry or byte capacity is refused rather than opened partially.
  Floating-point values are written and read with '.' whatever the locale.
- **The application's settings on Windows** are the registry key where it exists, else `<stem>.ini` as an INI store
  of UTF-8 lines, or through the profile API where an earlier version wrote that file in UTF-16 or the config has no
  allocator.
- **Names on Windows.** NTFS allows a name with an unpaired surrogate, which is no UTF-8; sys gives such a name as
  WTF-8 - the surrogate encoded as its own three bytes - and takes it back, so the file lists, opens and deletes by
  that name. Every other name is plain UTF-8.
- **A path's state on Windows** (`sys_path_state_get`) is one call, `GetFileInformationByName`, where Windows has it,
  identity included; elsewhere the attributes, then an open for the identity.
- **Moves.** `sys_move_item` renames within a volume, and copies then deletes only where the target is on another one;
  a rename refused for any other reason is that error.
- **Thumbnails.** Windows decodes pictures with WIC, draws compound documents' own with GDI and asks the shell for
  others when allowed; macOS decodes with ImageIO and asks QuickLook for the rest; Linux answers `DD_UNSUPPORTED`.

## Tests

Three C programs on `tests/dd_test.h`, each linking `libdesktop::sys` alone, which proves that sys stands on base and
dd.h by itself. Each CTest carries the labels `libdesktop-sys` and `headless`; suites have no prefix.

| Program (CTest) | Suites |
| --- | --- |
| `libdesktop_sys_tests` (`libdesktop-sys`) | `alone`, `file`, `memory`, `thread`, `process`, `system`, `result`, and `platform`: the process cases only Windows or only POSIX has |
| `libdesktop_sys_files_tests` (`libdesktop-sys-files`) | `listing`, `transfer`, `system`, `watch_trash`, and on Linux `mount`: the mount table, and where a Trash is made (macOS' `platform` suite is empty) |
| `libdesktop_sys_app_tests` (`libdesktop-sys-app`) | `console`, `crash`, `identity`, `info`, `instance`, `launch`, `log`, `path`, `process`, `settings`, `tasks`, `text`, and `platform`: what each system answers its own way, with Windows' registry and profile stores |

- **Children.** A test that needs a child starts its own program: `--sys-child <mode>` for the process tests,
  `--files-child` for a transfer whose relative name must resolve, and the app tests' probes (`--write-probe`,
  `--lines-probe` and the rest, read in `app_tests_main.c`).
- **Allocation.** `dd_test_refuse_each` ([testing.md](../../dd/docs/testing.md#allocation)) refuses each allocation
  in turn in the result, listing, watch and Trash, crash, log, settings, tasks and text cases.
- **Files.** Each program runs through `sys_test_temp_main` (`tests/sys/sys_test_temp.h`, which web's and platform's
  tests use too): a folder of the run's own, `<prefix>-test-<time>-<n>` in the system's temporary folder, removed
  after the last test - one that cannot be removed fails the run - or, left by a killed run, by a run a day later.
- **Nothing of the user's.** The Trash tests move a file of the run's own and take it back, on Linux into a Trash
  under `$XDG_DATA_HOME`, set to the run's folder; the registry test makes and deletes
  `HKCU\Software\libdesktop-sys-app-test-<pid>`.

Run one suite with `.\build\debug\libdesktop_sys_tests.exe "file.*"`, and the three programs with
`ctest --preset debug -L libdesktop-sys`.

## Where this lives

- `include/libdesktop/sys.h` and `include/libdesktop/sys/`: a header per service, each compiling alone as C and as C++.
- `src/sys/`: the portable sources, with `sys_internal.h`, which only sys's own sources include, and the backends in
  `win/` and `posix/`. `src/sys/files/` holds the file services, with their natives in `src/sys/win/`, `posix/`,
  `linux/` and `macos/` (`cmake/sys_files.cmake`); `src/sys/app/` the application services, with their own `win/`,
  `posix/`, `linux/` and `macos/` (`cmake/sys_app.cmake`).
- Where Linux and macOS answer differently, the POSIX backends call seams (`src/sys/posix/seams.h`,
  `src/sys/app/posix/app_posix.h`) that each system's `seams_linux.c` or `seams_macos.c` answers; each platform's
  choice is made in a [fenced file](../../dd/docs/c.md#the-operating-system-and-fenced-files) alone.
- `cmake/sys.cmake` makes the target, and `cmake/sys_tests.cmake`, `sys_files_tests.cmake` and `sys_app_tests.cmake`
  the tests, from `tests/sys/`, `tests/sys/files/` and `tests/sys/app/`.
