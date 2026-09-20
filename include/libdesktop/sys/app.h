// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's identity, and the folders named from it: the folder its settings, log and crash reports
// are kept in, and the folder the running program is in. A name is what the application calls itself; its stem is the
// name in lower-case ASCII, which names its files and its locks. Nothing here allocates: paths go into the caller's
// storage.

#ifndef LIBDESKTOP_SYS_APP_H
#define LIBDESKTOP_SYS_APP_H

#include "libdesktop/base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct sys_app
{
	dd_string name; // as the application's windows and folders name it
	dd_string stem; // the name in lower-case ASCII: names its files and its locks
} sys_app;

// Writes the stem of name into storage: its ASCII capitals in lower case, everything else as it is. DD_TOO_SMALL, and
// nothing written, when storage cannot hold it and its terminator.
dd_status sys_app_stem(dd_string name, dd_slice_u8 storage, dd_string* stem);

// The application's data folder, made if it is missing, written into storage. On Windows it is %LOCALAPPDATA%\<name>; on
// Linux $XDG_DATA_HOME or ~/.local/share, then <stem>; on macOS ~/Library/Application Support/<stem>.
dd_status sys_app_data_folder(const sys_app* app, dd_slice_u8 storage, dd_string* folder, dd_error* error);

// The folder the running program's executable is in, written into storage.
dd_status sys_app_running_folder(dd_slice_u8 storage, dd_string* folder, dd_error* error);

// Whether a file can be created in folder: a probe file is made and removed, and a name already taken is left alone.
bool sys_app_folder_writable(dd_string folder);

#ifdef __cplusplus
}
#endif

#endif
