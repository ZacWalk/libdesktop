// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: handing things to the system: opening a file, folder or URL with the program the system has for it, revealing
// an item in the file manager, starting a program detached, and opening a console. Each starts what it names and does not
// wait for it; a program started that fails later is logged where the system logs it, not reported here.

#ifndef LIBDESKTOP_SYS_LAUNCH_H
#define LIBDESKTOP_SYS_LAUNCH_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The system's handler for a file or folder opens it (ShellExecute on Windows; xdg-open on Linux; open on macOS).
dd_status sys_open_path(dd_string path, dd_error* error);
// The system's handler for an address opens it. The address must begin with a scheme of two letters or more.
dd_status sys_open_url(dd_string url, dd_error* error);
// Shows an item in the file manager: Explorer selects it. Linux and macOS have no such selection, so they open the folder
// that holds it, or the folder itself.
dd_status sys_reveal_path(dd_string path, dd_error* error);
// Starts a program detached, with args after its own name, each given as it is: no shell reads them. On Windows a batch
// file (.bat or .cmd) runs in cmd.exe, which reads its command line, so its arguments are escaped for cmd.exe as well,
// and an argument with a line break, or a batch file whose name holds ", ^ or %, is refused with DD_INVALID_ARGUMENT. It
// starts in working_dir, or the caller's folder when empty. Its command line is made in scratch, which is given back
// before the call returns.
dd_status sys_launch(dd_string program, dd_view_string args, dd_string working_dir, dd_arena* scratch, dd_error* error);
// Starts a program detached with a command line's tail after its own name, as a user wrote it for a tool: the program is
// named once, quoted, and the tail is passed as it is on Windows, so arguments the user quoted are not quoted again. On
// Linux and macOS the tail is split as sys_split_command_args splits it. A batch file is refused with DD_UNSUPPORTED on
// Windows, where cmd.exe would read the tail; give its arguments to sys_launch. Otherwise as sys_launch.
dd_status sys_launch_command_line(dd_string program, dd_string tail, dd_string working_dir, dd_arena* scratch,
                                  dd_error* error);

// The systems a console is planned for.
typedef enum sys_host
{
	SYS_HOST_WINDOWS,
	SYS_HOST_MACOS,
	SYS_HOST_LINUX,
} sys_host;

// The program that finds a console program by name, writing its path into storage; DD_NOT_FOUND when it has none.
typedef dd_status (*sys_find_fn)(void* ctx, dd_string name, dd_slice_u8 storage, dd_string* path);

// A console to start: the program, its arguments after its own name, and the folder it starts in.
typedef struct sys_terminal_plan
{
	dd_string program;
	dd_view_string arguments;
	dd_string working_dir;
} sys_terminal_plan;

// Plans the console for host: the first of its programs that find finds (Windows Terminal, PowerShell 7, Windows PowerShell;
// Terminal on macOS; on Linux $TERMINAL, which is preferred when given, then x-terminal-emulator, gnome-terminal, konsole,
// xfce4-terminal, kitty, alacritty, wezterm, foot and xterm). With a command it runs in the console's shell, and the console
// stays open after it ends. The arguments are copies in arena. *found is false when no console is found.
dd_status sys_plan_terminal(sys_host host, dd_string folder, dd_string command, dd_string title, sys_find_fn find,
                            void* find_ctx, dd_string preferred, dd_arena* arena, sys_terminal_plan* plan, bool* found);
// Opens a console in folder, planned for this system in scratch, which is given back before the call returns, and
// started detached.
dd_status sys_open_terminal(dd_string folder, dd_string command, dd_string title, dd_arena* scratch, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
