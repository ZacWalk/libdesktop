// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the drives a machine has and what a path's volume is, over GetLogicalDrives, GetDriveType, the volume and space
// queries, and the seek penalty a device reports (IOCTL_STORAGE_QUERY_PROPERTY).

#include "files_win.h"

#include <winioctl.h>

// The drive type of a drive letter, as drive_type reports it: removable, remote, CD-ROM, and fixed for every other type.
static sys_drive_type sys_files_win_drive_type(UINT type)
{
	switch (type)
	{
	case DRIVE_REMOVABLE: return SYS_DRIVE_REMOVABLE;
	case DRIVE_REMOTE: return SYS_DRIVE_REMOTE;
	case DRIVE_CDROM: return SYS_DRIVE_CDROM;
	default: return SYS_DRIVE_FIXED;
	}
}

dd_status sys_native_drive_list(dd_arena* arena, sys_native_drives* out, dd_error* error)
{
	const DWORD mask = GetLogicalDrives();
	sys_native_drive* list = NULL;
	size_t n = 0, cap = 0;
	DWORD previous = 0;
	dd_status status = DD_OK;
	out->p = NULL;
	out->len = 0;
	/* A drive with no media must not raise the system's dialog while it is asked about. */
	(void)SetThreadErrorMode(SEM_FAILCRITICALERRORS, &previous);
	for (uint32_t letter = 0; letter < 26 && status == DD_OK; ++letter)
	{
		wchar_t root[4];
		wchar_t label[MAX_PATH + 1];
		wchar_t system_name[MAX_PATH + 1];
		ULARGE_INTEGER available, total, free_bytes;
		sys_native_drive drive;
		if ((mask & (1u << letter)) == 0)
		{
			continue;
		}
		root[0] = (wchar_t)(L'A' + letter);
		root[1] = L':';
		root[2] = L'\\';
		root[3] = 0;
		memset(&drive, 0, sizeof drive);
		drive.type = (uint32_t)sys_files_win_drive_type(GetDriveTypeW(root));
		drive.name = sys_files_win_text(arena, root, 3);
		drive.vol_name = ld_string_make(NULL, 0);
		drive.file_system = ld_string_make(NULL, 0);
		if (GetVolumeInformationW(root, label, MAX_PATH + 1, NULL, NULL, NULL, system_name, MAX_PATH + 1))
		{
			drive.vol_name = sys_files_win_text(arena, label, wcslen(label));
			drive.file_system = sys_files_win_text(arena, system_name, wcslen(system_name));
		}
		if (GetDiskFreeSpaceExW(root, &available, &total, &free_bytes))
		{
			drive.capacity = total.QuadPart;
			drive.available = available.QuadPart;
			drive.used = total.QuadPart - free_bytes.QuadPart;
		}
		if (arena->failed)
		{
			status = DD_NO_MEMORY;
			(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The drives could not be listed: memory is short."));
			break;
		}
		list = sys_files_push(arena, list, &n, &cap, sizeof drive, &drive);
		if (list == NULL)
		{
			status = DD_NO_MEMORY;
			(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The drives could not be listed: memory is short."));
		}
	}
	(void)SetThreadErrorMode(previous, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	out->p = list;
	out->len = n;
	return DD_OK;
}

// Whether the device under a volume reports no seek penalty: a solid-state or flash device does not.
static bool sys_files_win_seek_free(const wchar_t* volume_root)
{
	wchar_t guid[64];
	STORAGE_PROPERTY_QUERY query;
	DEVICE_SEEK_PENALTY_DESCRIPTOR desc;
	DWORD returned = 0;
	HANDLE device;
	bool free_seeks = false;
	size_t length;
	if (!GetVolumeNameForVolumeMountPointW(volume_root, guid, 64))
	{
		return false;
	}
	length = wcslen(guid);
	if (length > 0 && guid[length - 1] == L'\\')
	{
		guid[length - 1] = 0;
	}
	device = CreateFileW(guid, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (device == INVALID_HANDLE_VALUE)
	{
		return false;
	}
	memset(&query, 0, sizeof query);
	memset(&desc, 0, sizeof desc);
	query.PropertyId = StorageDeviceSeekPenaltyProperty;
	query.QueryType = PropertyStandardQuery;
	if (DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &desc, sizeof desc, &returned,
	                    NULL) &&
	    returned >= sizeof desc)
	{
		free_seeks = desc.IncursSeekPenalty == FALSE;
	}
	CloseHandle(device);
	return free_seeks;
}

dd_status sys_native_storage(dd_string path, dd_arena* scratch, sys_storage* out, dd_error* error)
{
	sys_win_path converted;
	const wchar_t* wide = converted.text;
	wchar_t volume[MAX_PATH + 1];
	dd_status status;
	(void)scratch;
	memset(out, 0, sizeof *out);
	status = sys_win_path_make(path, &converted, error);
	if (status == DD_OK && GetFileAttributesW(wide) == INVALID_FILE_ATTRIBUTES)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The path is not there."));
		status = DD_NOT_FOUND;
	}
	if (status == DD_OK && wcsncmp(wide, L"\\\\", 2) == 0 && wcsncmp(wide, L"\\\\?\\", 4) != 0)
	{
		/* A share on another machine: no drive letter answers for it. */
		out->network = true;
		out->type = SYS_DRIVE_REMOTE;
	}
	else if (status == DD_OK && GetVolumePathNameW(wide, volume, MAX_PATH + 1))
	{
		out->type = sys_files_win_drive_type(GetDriveTypeW(volume));
		out->network = out->type == SYS_DRIVE_REMOTE;
		out->removable = out->type == SYS_DRIVE_REMOVABLE;
		if (out->type == SYS_DRIVE_FIXED)
		{
			out->seek_free = sys_files_win_seek_free(volume);
		}
	}
	return status;
}
