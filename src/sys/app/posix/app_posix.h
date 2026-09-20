// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the POSIX files of the application services share, and the seams Linux and macOS answer their own way
// (seams_linux.c, seams_macos.c): the errno mapping, the paths and folders the system names, the launch of a program, and
// the kernel's own files about the process. Fenced: only POSIX code includes it, and it includes the POSIX backend's header
// first, so the feature macros are set before any system header.

#ifndef SYS_APP_POSIX_H
#define SYS_APP_POSIX_H

#include "../../posix/sys_posix.h"

#include "../app_internal.h"
#include "libdesktop/sys/info.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The longest path the POSIX files build, NUL included.
enum
{
	SYS_APP_POSIX_PATH_MAX = 4096
};

// The status of an errno, with its words written to error (which may be null).
static inline dd_status app_posix_fail(int code, dd_error* error)
{
	return sys_posix_fail(error, code);
}

// A NUL-terminated copy of text in storage. DD_INVALID_ARGUMENT when text holds a NUL; DD_TOO_SMALL when it does not fit.
dd_status app_posix_cstring(dd_string text, dd_slice_u8 storage, const char** out);

// The path made absolute: as it is when it begins with a slash, else with the current folder before it, written into
// storage. An empty path is the current folder.
dd_status app_posix_absolute(dd_string path, dd_slice_u8 storage, dd_string* out, dd_error* error);

// The user's home folder, joined with a relative path (such as ".local/share"), written into storage. The home folder is
// $HOME, else the account database's.
dd_status app_posix_home_join(dd_slice_u8 storage, dd_string suffix, dd_string* out, dd_error* error);

// Whether path names a folder that only the effective user may use: owned by that user, and closed to every other.
bool app_posix_owned_private(const char* path);

// Opens a file or folder with the desktop's handler by its file URL: xdg-open on Linux, open on macOS.
dd_status app_posix_open_file(dd_string path, dd_error* error);

// A pipe whose ends are both closed on exec, as pipe2 makes them on Linux; -1 with errno set when it cannot be made.
int app_posix_pipe(int fds[2]);

// Starts a program detached (launch_posix.c): its arguments after its own name, given as they are, with its streams on the
// null device, in working_dir when it is not empty and in a session of its own. Its argument vector is made in scratch,
// which is given back before the call returns. The start's failure is reported; its exit is not waited for.
dd_status app_posix_start(dd_string program, dd_view_string args, dd_string working_dir, dd_arena* scratch,
                          dd_error* error);

// ---- Seams: what Linux and macOS answer their own way (seams_linux.c, seams_macos.c) ------------------------------

// The folder under which an application keeps its data, written into storage: $XDG_DATA_HOME when it is absolute, else
// ~/.local/share, on Linux; ~/Library/Application Support on macOS.
dd_status app_posix_data_root(dd_slice_u8 storage, dd_string* root, dd_error* error);

// The session's private folder, written into storage, where the system has one (Linux: $XDG_RUNTIME_DIR; macOS: the
// per-user temporary folder). False where it has none, or it is not private to the user.
bool app_posix_session_folder(dd_slice_u8 storage, dd_string* folder);

// The native processor's architecture. On macOS a translated process reports the Apple silicon processor it runs on.
sys_machine_arch app_posix_machine_arch(void);

// Shows path in the file manager. macOS selects the item in Finder; Linux has no selection, so it opens the item's folder,
// or the folder itself when the item is one.
dd_status app_posix_reveal(dd_string path, dd_error* error);

// The kernel's files about the process, as paths: /proc/self/status and /proc/self/maps on Linux, NULL on macOS.
const char* app_posix_status_file(void);
const char* app_posix_maps_file(void);

// The name the thread with this id has, written into name, when the system keeps one (Linux's /proc name); false otherwise.
bool app_posix_thread_name(uint64_t thread, dd_slice_u8 name, size_t* length);

// The program counter and stack pointer of a fault, from the signal's context; false where the context does not give them.
bool app_posix_fault_registers(const void* context, uint64_t* pc, uint64_t* sp);

// The program counter and stack pointer of the fault's caller, taking the function that faulted for a leaf that has not
// touched the stack, as a call through a bad pointer leaves it: on x86-64 the return address the call pushed, read from
// the stack (the read faults where the stack pointer is bad), on AArch64 the link register. False where the system's walk
// of the stack does not read the context, so that rewinding it would change nothing (macOS: Apple's follows the frame
// pointers).
bool app_posix_fault_caller(const void* context, uint64_t* pc, uint64_t* sp);

// Sets the program counter and stack pointer the signal's context holds, which the walk of the stack reads; false where
// the context does not hold them.
bool app_posix_fault_set_registers(void* context, uint64_t pc, uint64_t sp);

#endif
