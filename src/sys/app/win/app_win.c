// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows' answers for the application's own folders: its data folder is %LOCALAPPDATA%\<name>, the name the
// application shows, where an existing user's data is; its log is kept beside the program where that is writable.

#include "app_win.h"

#include <shlobj.h>

dd_status sys_app_platform_data(const sys_app* app, dd_slice_u8 storage, dd_string* folder, dd_error* error)
{
	PWSTR local = NULL;
	const HRESULT hr = SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local);
	if (FAILED(hr) || local == NULL)
	{
		(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("the local application data folder is not known"));
		return DD_UNSUPPORTED;
	}

	// The root and the application's name, joined with a separator, are written into storage in UTF-8.
	const size_t root_units = wcslen(local);
	dd_string root = {NULL, 0};
	dd_status status = app_win_text(local, root_units, storage, &root);
	CoTaskMemFree(local);
	if (status != DD_OK)
	{
		return status;
	}

	const size_t name_at = root.len;
	if (storage.len < name_at + 1 + app->name.len + 1)
	{
		return DD_TOO_SMALL;
	}
	storage.p[name_at] = '\\';
	if (app->name.len != 0)
	{
		memcpy(storage.p + name_at + 1, app->name.p, app->name.len);
	}
	storage.p[name_at + 1 + app->name.len] = 0;
	*folder = (dd_string){storage.p, name_at + 1 + app->name.len};
	return DD_OK;
}

bool sys_app_log_in_running_folder(void)
{
	return true;
}

static const sys_program_rules sys_app_win_rules = {';', '\\', true, true};

const sys_program_rules* sys_program_system_rules(void)
{
	return &sys_app_win_rules;
}

bool sys_program_is_file(dd_string path)
{
	sys_win_path wide;
	if (sys_win_path_make(path, &wide, NULL) != DD_OK)
	{
		return false;
	}
	const DWORD attrs = GetFileAttributesW(wide.text);
	if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
	{
		return false;
	}
	if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
	{
		return true;
	}
	// Follow symlinks so broken links and links to folders are rejected; App Execution Aliases (such as wt.exe in
	// WindowsApps) cannot be opened with CreateFileW without FILE_FLAG_OPEN_REPARSE_POINT, so check their tag.
	const HANDLE handle = CreateFileW(wide.text, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                                  OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (handle != INVALID_HANDLE_VALUE)
	{
		BY_HANDLE_FILE_INFORMATION info;
		const bool ok = GetFileInformationByHandle(handle, &info) != FALSE &&
		                (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
		CloseHandle(handle);
		return ok;
	}
	WIN32_FIND_DATAW found;
	const HANDLE search = FindFirstFileW(wide.text, &found);
	if (search == INVALID_HANDLE_VALUE)
	{
		return false;
	}
	FindClose(search);
#ifndef IO_REPARSE_TAG_APPEXECLINK
	const DWORD app_exec_tag = 0x8000001Bu;
#else
	const DWORD app_exec_tag = IO_REPARSE_TAG_APPEXECLINK;
#endif
	return (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && found.dwReserved0 == app_exec_tag;
}
