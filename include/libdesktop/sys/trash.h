// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Trash, where deleted files and folders wait until it is emptied - the Recycle Bin on Windows, the
// freedesktop Trash on Linux, the Trash on macOS. Items are moved there, never copied; nothing here lists, restores or
// empties it.

#ifndef LIBDESKTOP_SYS_TRASH_H
#define LIBDESKTOP_SYS_TRASH_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The name the system gives the Trash: "Recycle Bin" on Windows, "Trash" elsewhere. Static text.
dd_string sys_trash_name(void);

// Whether every path can go to the Trash: each names an item on a volume that has a Trash the item may use. A network
// location has none here, and nor does a Windows drive in WSL. An empty list answers false. The system's mounts are
// read into scratch, which is given back before the call returns.
bool sys_trash_can(dd_view_string paths, dd_arena* scratch);

// Moves each item (a file or a folder) in paths to the Trash, in order. The first item that cannot go stops the list: its
// status is returned with the system's words, and the items after it stay where they were. An item whose name is taken
// in the Trash is given a name that is free there. Reads paths for the duration of the call, and works in scratch, as
// sys_trash_can does.
dd_status sys_trash_move(dd_view_string paths, dd_arena* scratch, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
