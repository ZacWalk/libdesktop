// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folders a person's files live in on Linux. The XDG user directories are read from their variables, as
// platform/linux/system.cpp reads them, and fall back to the home folder's usual names; the roaming data is the XDG config
// home. Linux has no OneDrive, so those folders are empty. The home folder comes from sys_folder_path.

#include "sys_posix.h"

#include "../files/files_internal.h"

#include "libdesktop/sys/path.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The home folder as sys gives it, written into storage, when it is an absolute path.
static bool sys_known_linux_home(dd_slice_u8 storage, dd_string* home)
{
	home->p = NULL;
	home->len = 0;
	if (sys_folder_path(SYS_FOLDER_HOME, storage, home, NULL) != DD_OK)
	{
		return false;
	}
	return home->len != 0 && home->p[0] == '/';
}

// Writes text, NUL-terminated, into storage as the folder's path; DD_TOO_SMALL, with nothing written, when it does not fit.
static dd_status sys_known_put(dd_string text, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	if (text.len + 1 > storage.len)
	{
		return dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The storage is too small for the folder's path."));
	}
	if (text.len != 0)
	{
		memcpy(storage.p, text.p, text.len);
	}
	storage.p[text.len] = 0;
	*out = ld_string_make(storage.p, text.len);
	return DD_OK;
}

// The variable's value when it is set and not empty; else the fallback under the home folder, or the home folder itself
// with no fallback. Empty where neither is known.
static dd_status sys_known_env(const char* variable, const char* fallback, dd_slice_u8 storage, dd_string* out,
                               dd_error* error)
{
	const char* value = variable != NULL ? getenv(variable) : NULL;
	uint8_t home_text[SYS_POSIX_MAX_PATH];
	char path[SYS_POSIX_MAX_PATH];
	dd_string home;
	int n;
	*out = ld_string_make(NULL, 0);
	if (value != NULL && value[0] != 0)
	{
		return sys_known_put(dd_string_cstr(value), storage, out, error);
	}
	if (!sys_known_linux_home((dd_slice_u8){home_text, sizeof home_text}, &home))
	{
		return DD_OK;
	}
	if (fallback == NULL)
	{
		return sys_known_put(home, storage, out, error);
	}
	n = snprintf(path, sizeof path, "%.*s/%s", (int)home.len, (const char*)home.p, fallback);
	if (n < 0 || (size_t)n >= sizeof path)
	{
		return DD_OK;
	}
	return sys_known_put(dd_string_cstr(path), storage, out, error);
}

dd_status sys_native_known(sys_known_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	*out = ld_string_make(NULL, 0);
	switch (folder)
	{
	case SYS_KNOWN_HOME: return sys_known_env(NULL, NULL, storage, out, error);
	case SYS_KNOWN_DESKTOP: return sys_known_env("XDG_DESKTOP_DIR", "Desktop", storage, out, error);
	case SYS_KNOWN_DOCUMENTS: return sys_known_env("XDG_DOCUMENTS_DIR", "Documents", storage, out, error);
	case SYS_KNOWN_DOWNLOADS: return sys_known_env("XDG_DOWNLOAD_DIR", "Downloads", storage, out, error);
	case SYS_KNOWN_MUSIC: return sys_known_env("XDG_MUSIC_DIR", "Music", storage, out, error);
	case SYS_KNOWN_PICTURES: return sys_known_env("XDG_PICTURES_DIR", "Pictures", storage, out, error);
	case SYS_KNOWN_VIDEO: return sys_known_env("XDG_VIDEOS_DIR", "Videos", storage, out, error);
	case SYS_KNOWN_ROAMING_APP_DATA: return sys_known_env("XDG_CONFIG_HOME", ".config", storage, out, error);
	case SYS_KNOWN_ONEDRIVE_PICTURES: return DD_OK;
	case SYS_KNOWN_ONEDRIVE_VIDEO: return DD_OK;
	case SYS_KNOWN_ONEDRIVE_MUSIC: return DD_OK;
	case SYS_KNOWN_ONEDRIVE_CAMERA_ROLL: return DD_OK;
	}
	return DD_OK;
}
