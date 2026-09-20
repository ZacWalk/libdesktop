// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folders a person's files live in, from the shell's known folders (SHGetKnownFolderPath) and, for OneDrive,
// from the account's registry value, each returned only where it exists.

#include "files_win.h"

#include <knownfolders.h>
#include <shlobj.h>

#include <string.h>

// The shell's known folder for a sys folder, or null where the sys folder has no shell folder of its own.
static const GUID* sys_files_win_folder_id(sys_known_folder folder)
{
	switch (folder)
	{
	case SYS_KNOWN_HOME: return &FOLDERID_Profile;
	case SYS_KNOWN_DESKTOP: return &FOLDERID_Desktop;
	case SYS_KNOWN_DOCUMENTS: return &FOLDERID_Documents;
	case SYS_KNOWN_DOWNLOADS: return &FOLDERID_Downloads;
	case SYS_KNOWN_MUSIC: return &FOLDERID_Music;
	case SYS_KNOWN_PICTURES: return &FOLDERID_Pictures;
	case SYS_KNOWN_VIDEO: return &FOLDERID_Videos;
	case SYS_KNOWN_ROAMING_APP_DATA: return &FOLDERID_RoamingAppData;
	case SYS_KNOWN_ONEDRIVE_PICTURES:
	case SYS_KNOWN_ONEDRIVE_VIDEO:
	case SYS_KNOWN_ONEDRIVE_MUSIC:
	case SYS_KNOWN_ONEDRIVE_CAMERA_ROLL: return NULL;
	}
	return NULL;
}

// The path of a shell folder in the arena; empty where the shell has none.
static dd_status sys_files_win_shell_folder(const GUID* id, dd_arena* arena, dd_string* out)
{
	wchar_t* path = NULL;
	*out = ld_string_make(NULL, 0);
	if (FAILED(SHGetKnownFolderPath(id, 0, NULL, &path)) || path == NULL)
	{
		if (path != NULL)
		{
			CoTaskMemFree(path);
		}
		return DD_OK;
	}
	*out = sys_files_win_text(arena, path, wcslen(path));
	CoTaskMemFree(path);
	return out->p == NULL ? DD_NO_MEMORY : DD_OK;
}

// folder\name, with a backslash between them, in the arena.
static dd_string sys_files_win_child(dd_arena* arena, dd_string folder, const char* name)
{
	const size_t name_len = strlen(name);
	const bool separator = folder.len != 0 && folder.p[folder.len - 1] != '\\';
	const size_t len = folder.len + (separator ? 1 : 0) + name_len;
	uint8_t* p = (uint8_t*)dd_arena_alloc_uninit(arena, len + 1, 1);
	dd_string result = {NULL, 0};
	if (p == NULL)
	{
		return result;
	}
	if (folder.len != 0)
	{
		memcpy(p, folder.p, folder.len);
	}
	if (separator)
	{
		p[folder.len] = '\\';
	}
	memcpy(p + folder.len + (separator ? 1 : 0), name, name_len);
	p[len] = 0;
	result.p = p;
	result.len = len;
	return result;
}

// OneDrive's root: the folder the account's registry value names, else %USERPROFILE%\OneDrive.
static dd_status sys_files_win_onedrive_root(dd_arena* arena, dd_string* out)
{
	wchar_t value[1024];
	DWORD bytes = sizeof value;
	dd_status status = DD_OK;
	memset(value, 0, sizeof value);
	*out = ld_string_make(NULL, 0);
	if (RegGetValueW(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\OneDrive", L"UserFolder", RRF_RT_REG_SZ, NULL, value,
	                 &bytes) == ERROR_SUCCESS &&
	    value[0] != 0)
	{
		*out = sys_files_win_text(arena, value, wcslen(value));
		return out->p == NULL ? DD_NO_MEMORY : DD_OK;
	}
	status = sys_files_win_shell_folder(&FOLDERID_Profile, arena, out);
	if (status != DD_OK || out->len == 0)
	{
		return status;
	}
	*out = sys_files_win_child(arena, *out, "OneDrive");
	return out->p == NULL ? DD_NO_MEMORY : DD_OK;
}

// A folder beneath OneDrive's root, made of one or two names, where it exists; empty where it does not.
static dd_status sys_files_win_onedrive(dd_arena* arena, const char* first, const char* second, dd_string* out)
{
	dd_string root = {NULL, 0};
	sys_path_state state = {0};
	dd_status status = sys_files_win_onedrive_root(arena, &root);
	*out = ld_string_make(NULL, 0);
	if (status != DD_OK || root.len == 0)
	{
		return status;
	}
	if (sys_native_state(root, &state, NULL) != DD_OK || state.presence != SYS_PRESENCE_FOUND)
	{
		return DD_OK;
	}
	*out = sys_files_win_child(arena, root, first);
	if (out->p == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (second != NULL)
	{
		*out = sys_files_win_child(arena, *out, second);
	}
	if (out->p == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (sys_native_state(*out, &state, NULL) != DD_OK || state.presence != SYS_PRESENCE_FOUND ||
	    (state.flags & SYS_STATE_DIRECTORY) == 0)
	{
		*out = ld_string_make(NULL, 0);
	}
	return DD_OK;
}

// The folder's path in arena; empty where the system has none.
static dd_status sys_files_win_known_in(sys_known_folder folder, dd_arena* arena, dd_string* out)
{
	const GUID* id = sys_files_win_folder_id(folder);
	switch (folder)
	{
	case SYS_KNOWN_ONEDRIVE_PICTURES: return sys_files_win_onedrive(arena, "pictures", NULL, out);
	case SYS_KNOWN_ONEDRIVE_VIDEO: return sys_files_win_onedrive(arena, "video", NULL, out);
	case SYS_KNOWN_ONEDRIVE_MUSIC: return sys_files_win_onedrive(arena, "music", NULL, out);
	case SYS_KNOWN_ONEDRIVE_CAMERA_ROLL: return sys_files_win_onedrive(arena, "pictures", "Camera Roll", out);
	case SYS_KNOWN_HOME:
	case SYS_KNOWN_DESKTOP:
	case SYS_KNOWN_DOCUMENTS:
	case SYS_KNOWN_DOWNLOADS:
	case SYS_KNOWN_MUSIC:
	case SYS_KNOWN_PICTURES:
	case SYS_KNOWN_VIDEO:
	case SYS_KNOWN_ROAMING_APP_DATA: break;
	}
	if (id == NULL)
	{
		*out = ld_string_make(NULL, 0);
		return DD_OK;
	}
	return sys_files_win_shell_folder(id, arena, out);
}

dd_status sys_native_known(sys_known_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	// The paths are made in a frame of their own: a known folder's path is far shorter than this.
	uint8_t frame[8192];
	dd_arena arena;
	dd_string path = {NULL, 0};
	dd_status status;
	dd_arena_init(&arena, dd_slice_of(frame, sizeof frame));
	status = sys_files_win_known_in(folder, &arena, &path);
	if (status == DD_NO_MEMORY)
	{
		return dd_fail(error, DD_TOO_LARGE,
		               dd_string_cstr("The folder's path is longer than a known folder's can be."));
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (sys_put_text(storage, path, out) != DD_OK)
	{
		return dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The storage is too small for the folder's path."));
	}
	return DD_OK;
}
