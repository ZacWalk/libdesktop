// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folders a person's files live in, as the system names them. An application's own folders - its data,
// its cache - depend on its name, so the platform layer makes them, not sys.

#ifndef LIBDESKTOP_SYS_KNOWN_H
#define LIBDESKTOP_SYS_KNOWN_H

#include "libdesktop/base.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum sys_known_folder
{
	SYS_KNOWN_HOME,
	SYS_KNOWN_DESKTOP,
	SYS_KNOWN_DOCUMENTS,
	SYS_KNOWN_DOWNLOADS,
	SYS_KNOWN_MUSIC,
	SYS_KNOWN_PICTURES,
	SYS_KNOWN_VIDEO,
	// Per-user application settings that roam with the account: AppData\Roaming on Windows, $XDG_CONFIG_HOME on Linux,
	// ~/Library/Preferences on macOS.
	SYS_KNOWN_ROAMING_APP_DATA,
	// The OneDrive folders for pictures, videos, music and the camera roll, where OneDrive is set up. Empty otherwise.
	SYS_KNOWN_ONEDRIVE_PICTURES,
	SYS_KNOWN_ONEDRIVE_VIDEO,
	SYS_KNOWN_ONEDRIVE_MUSIC,
	SYS_KNOWN_ONEDRIVE_CAMERA_ROLL,
} sys_known_folder;

// Writes the folder's path into storage, NUL-terminated, and sets *out to it. The path is empty, and the call succeeds,
// where the system has no such folder: a provider's folder that is not set up. A storage too small answers DD_TOO_SMALL
// with nothing written. The path stays valid while storage does.
dd_status sys_known_folder_path(sys_known_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
