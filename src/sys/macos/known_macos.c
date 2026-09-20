// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS's known folders, under the home folder: Desktop, Documents, Downloads, Music, Pictures and Movies, and
// ~/Library/Preferences for roaming data. macOS has no OneDrive folders, so those are empty. The home folder comes from
// sys_folder_path, so this file makes no system call of its own.

#include "sys_posix.h"

#include "../files/files_internal.h"

#include "libdesktop/sys/path.h"

#include <stdbool.h>
#include <string.h>

// The folder beneath the home folder that a known folder names: empty for the home folder itself, and null where macOS has
// none.
static const char* sys_known_macos_suffix(sys_known_folder folder)
{
	switch (folder)
	{
	case SYS_KNOWN_HOME: return "";
	case SYS_KNOWN_DESKTOP: return "Desktop";
	case SYS_KNOWN_DOCUMENTS: return "Documents";
	case SYS_KNOWN_DOWNLOADS: return "Downloads";
	case SYS_KNOWN_MUSIC: return "Music";
	case SYS_KNOWN_PICTURES: return "Pictures";
	case SYS_KNOWN_VIDEO: return "Movies";
	case SYS_KNOWN_ROAMING_APP_DATA: return "Library/Preferences";
	case SYS_KNOWN_ONEDRIVE_PICTURES: return NULL;
	case SYS_KNOWN_ONEDRIVE_VIDEO: return NULL;
	case SYS_KNOWN_ONEDRIVE_MUSIC: return NULL;
	case SYS_KNOWN_ONEDRIVE_CAMERA_ROLL: return NULL;
	}
	return NULL;
}

dd_status sys_native_known(sys_known_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	uint8_t home_text[SYS_POSIX_MAX_PATH];
	dd_string home = {NULL, 0};
	const char* suffix = sys_known_macos_suffix(folder);
	size_t suffix_len;
	size_t total;
	*out = ld_string_make(NULL, 0);
	// The home folder as sys gives it, when it is an absolute path; else the folder is not known, and is empty.
	if (suffix == NULL ||
	    sys_folder_path(SYS_FOLDER_HOME, (dd_slice_u8){home_text, sizeof home_text}, &home, NULL) != DD_OK ||
	    home.len == 0 || home.p[0] != '/')
	{
		return DD_OK;
	}
	suffix_len = strlen(suffix);
	total = home.len + (suffix_len != 0 ? 1 + suffix_len : 0);
	if (total + 1 > storage.len)
	{
		return dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The storage is too small for the folder's path."));
	}
	memcpy(storage.p, home.p, home.len);
	if (suffix_len != 0)
	{
		storage.p[home.len] = '/';
		memcpy(storage.p + home.len + 1, suffix, suffix_len);
	}
	storage.p[total] = 0;
	*out = ld_string_make(storage.p, total);
	return DD_OK;
}
