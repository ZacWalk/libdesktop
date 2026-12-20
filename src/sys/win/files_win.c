// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows side of a path's state, a folder's entries, file-name rules and canonical paths, over
// GetFileAttributesEx, FindFirstFileEx and GetFinalPathNameByHandle. The paths are long-path aware.

#include "files_win.h"

#include <stdbool.h>
#include <string.h>

dd_status sys_files_win_fail(dd_error* error, DWORD code)
{
	return sys_win_fail(error, (uint32_t)code);
}

bool sys_files_win_missing(DWORD code)
{
	return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
}

dd_string sys_files_win_text(dd_arena* arena, const wchar_t* text, size_t units)
{
	dd_string result = {NULL, 0};
	int need = 0;
	uint8_t* p;
	if (units > INT32_MAX)
	{
		return result;
	}
	if (units != 0)
	{
		need = WideCharToMultiByte(CP_UTF8, 0, text, (int)units, NULL, 0, NULL, NULL);
	}
	if (need < 0)
	{
		return result;
	}
	p = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)need + 1, 1);
	if (p == NULL)
	{
		return result;
	}
	if (need > 0)
	{
		WideCharToMultiByte(CP_UTF8, 0, text, (int)units, (LPSTR)p, need, NULL, NULL);
	}
	p[need] = 0;
	result.p = p;
	result.len = (size_t)need;
	return result;
}

// Resolves and prefixes the path in the shared conversion, sys_win_path_make, then copies the UTF-16 result into the arena.
dd_status sys_files_win_path(dd_arena* arena, dd_string path, wchar_t** out, size_t* units, dd_error* error)
{
	sys_win_path wide;
	wchar_t* text;
	size_t n;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}
	n = wcslen(wide.text);
	text = (wchar_t*)dd_arena_array(arena, n + 1, sizeof(wchar_t), 2);
	if (text == NULL)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The path could not be converted: memory is short."));
		return DD_NO_MEMORY;
	}
	memcpy(text, wide.text, (n + 1) * sizeof(wchar_t));
	*out = text;
	*units = n;
	return DD_OK;
}

// The base's flags for a Windows attribute set.
static uint32_t sys_files_win_flags(DWORD attributes)
{
	uint32_t flags = 0;
	const bool directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	const bool link = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
	if (directory)
	{
		flags |= SYS_STATE_DIRECTORY;
	}
	if (link)
	{
		flags |= SYS_STATE_LINK;
	}
	if (directory && !link)
	{
		flags |= SYS_STATE_CAN_RECURSE;
	}
	if ((attributes & FILE_ATTRIBUTE_READONLY) != 0)
	{
		flags |= SYS_STATE_READ_ONLY;
	}
	if ((attributes & FILE_ATTRIBUTE_HIDDEN) != 0)
	{
		flags |= SYS_STATE_HIDDEN;
	}
	/* A cloud placeholder carries the recall flag; a file the system stores away carries the offline one. */
	if ((attributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) != 0)
	{
		flags |= SYS_STATE_OFFLINE;
	}
	return flags;
}

static uint64_t sys_files_win_size(DWORD high, DWORD low)
{
	return ((uint64_t)high << 32) | (uint64_t)low;
}

bool sys_files_win_identity(const wchar_t* path, bool link, uint64_t* volume, uint64_t* index)
{
	BY_HANDLE_FILE_INFORMATION info;
	const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | (link ? FILE_FLAG_OPEN_REPARSE_POINT : 0);
	const HANDLE handle = CreateFileW(path, FILE_READ_ATTRIBUTES,
	                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
	                                  flags, NULL);
	BOOL ok;
	if (handle == INVALID_HANDLE_VALUE)
	{
		return false;
	}
	ok = GetFileInformationByHandle(handle, &info);
	CloseHandle(handle);
	if (!ok)
	{
		return false;
	}
	*volume = info.dwVolumeSerialNumber;
	*index = ((uint64_t)info.nFileIndexHigh << 32) | (uint64_t)info.nFileIndexLow;
	return true;
}

wchar_t* sys_files_win_plain_of(sys_win_path* path)
{
	wchar_t* wide = path->text;
	const size_t units = wcslen(wide);
	if (units >= 8 && wcsncmp(wide, L"\\\\?\\UNC\\", 8) == 0)
	{
		wide[6] = L'\\';
		return wide + 6;
	}
	if (units >= 4 && wcsncmp(wide, L"\\\\?\\", 4) == 0)
	{
		return wide + 4;
	}
	return wide;
}

dd_status sys_native_state(dd_string path, sys_path_state* out, dd_error* error)
{
	sys_win_path converted;
	const wchar_t* wide = converted.text;
	WIN32_FILE_ATTRIBUTE_DATA data;
	dd_status status;
	memset(out, 0, sizeof *out);
	status = sys_win_path_make(path, &converted, error);
	if (status == DD_OK)
	{
		if (!GetFileAttributesExW(wide, GetFileExInfoStandard, &data))
		{
			const DWORD code = GetLastError();
			if (sys_files_win_missing(code))
			{
				out->presence = SYS_PRESENCE_NOT_FOUND;
			}
			else
			{
				status = sys_files_win_fail(error, code);
			}
		}
		else
		{
			uint64_t volume = 0, index = 0;
			out->presence = SYS_PRESENCE_FOUND;
			out->flags = sys_files_win_flags(data.dwFileAttributes);
			out->size = (out->flags & SYS_STATE_DIRECTORY) != 0
			                ? 0
			                : sys_files_win_size(data.nFileSizeHigh, data.nFileSizeLow);
			out->created = sys_win_time(data.ftCreationTime);
			out->modified = sys_win_time(data.ftLastWriteTime);
			if (sys_files_win_identity(wide, (out->flags & SYS_STATE_LINK) != 0, &volume, &index))
			{
				out->flags |= SYS_STATE_IDENTITY;
				out->volume = volume;
				out->index = index;
			}
		}
	}
	return status;
}

// A folder that could not be enumerated: missing, not a folder, or refused for another reason.
static dd_status sys_files_win_folder_failure(dd_string folder, DWORD code, dd_error* error)
{
	sys_path_state state;
	dd_error ignored = {DD_OK, {0}};
	if (sys_files_win_missing(code) && sys_native_state(folder, &state, &ignored) == DD_OK)
	{
		if (state.presence == SYS_PRESENCE_NOT_FOUND)
		{
			(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The folder is not there."));
			return DD_NOT_FOUND;
		}
		if ((state.flags & SYS_STATE_DIRECTORY) == 0)
		{
			(void)dd_fail(error, DD_NOT_DIRECTORY, dd_string_cstr("The path is not a folder."));
			return DD_NOT_DIRECTORY;
		}
	}
	return sys_files_win_fail(error, code);
}

// Records one entry of a folder found by FindFirstFileEx, its name in the arena.
static dd_status sys_files_win_add(dd_arena* arena, const WIN32_FIND_DATAW* data, sys_native_entry** list, size_t* n,
                                   size_t* cap, dd_error* error)
{
	sys_native_entry entry;
	entry.name = sys_files_win_text(arena, data->cFileName, wcslen(data->cFileName));
	if (arena->failed)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The folder's entries could not be read: memory is short."));
		return DD_NO_MEMORY;
	}
	entry.flags = sys_files_win_flags(data->dwFileAttributes);
	entry.size = (entry.flags & SYS_STATE_DIRECTORY) != 0 ? 0
	                                                      : sys_files_win_size(data->nFileSizeHigh, data->nFileSizeLow);
	entry.created = sys_win_time(data->ftCreationTime);
	entry.modified = sys_win_time(data->ftLastWriteTime);
	entry.volume = 0;
	entry.index = 0;
	*list = sys_files_push(arena, *list, n, cap, sizeof entry, &entry);
	if (*list == NULL)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The folder's entries could not be read: memory is short."));
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

dd_status sys_native_list(dd_string folder, dd_arena* arena, sys_native_entries* out, dd_error* error)
{
	const dd_string pattern = sys_files_join(arena, folder, dd_string_cstr("*"));
	wchar_t* wide = NULL;
	size_t units = 0, n = 0, cap = 0;
	sys_native_entry* list = NULL;
	WIN32_FIND_DATAW data;
	HANDLE find;
	BOOL more = TRUE;
	dd_status status;
	out->p = NULL;
	out->len = 0;
	if (pattern.p == NULL)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The folder's pattern could not be made."));
		return DD_NO_MEMORY;
	}
	status = sys_files_win_path(arena, pattern, &wide, &units, error);
	if (status != DD_OK)
	{
		return status;
	}
	find = FindFirstFileExW(wide, FindExInfoBasic, &data, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
	if (find == INVALID_HANDLE_VALUE)
	{
		return sys_files_win_folder_failure(folder, GetLastError(), error);
	}
	while (more && status == DD_OK)
	{
		if (wcscmp(data.cFileName, L".") != 0 && wcscmp(data.cFileName, L"..") != 0)
		{
			status = sys_files_win_add(arena, &data, &list, &n, &cap, error);
		}
		more = FindNextFileW(find, &data);
	}
	if (status == DD_OK && !more)
	{
		const DWORD code = GetLastError();
		if (code != ERROR_NO_MORE_FILES)
		{
			status = sys_files_win_fail(error, code);
		}
	}
	FindClose(find);
	if (status != DD_OK)
	{
		return status;
	}
	out->p = list;
	out->len = n;
	return DD_OK;
}

// Whether a name's text before its first dot is a device name Windows reserves: CON, COM1 and so on.
static bool sys_files_win_device(dd_string name)
{
	char up[5];
	size_t stem = 0;
	while (stem < name.len && name.p[stem] != '.')
	{
		++stem;
	}
	if (stem < 3 || stem > 4)
	{
		return false;
	}
	for (size_t i = 0; i < stem; ++i)
	{
		const uint8_t c = name.p[i];
		up[i] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
	}
	up[stem] = 0;
	if (stem == 3)
	{
		return strcmp(up, "CON") == 0 || strcmp(up, "PRN") == 0 || strcmp(up, "AUX") == 0 || strcmp(up, "NUL") == 0;
	}
	return (strncmp(up, "COM", 3) == 0 || strncmp(up, "LPT", 3) == 0) && up[3] >= '1' && up[3] <= '9';
}

bool sys_native_name_valid(dd_string name)
{
	for (size_t i = 0; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		if (c < 32 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' ||
		    c == '*')
		{
			return false;
		}
	}
	if (name.p[name.len - 1] == '.' || name.p[name.len - 1] == ' ')
	{
		return false;
	}
	return !sys_files_win_device(name);
}

// The canonical path, as the system names it in its \\?\ form, without that prefix: a share is \\server\share, a drive
// C:\. Writes the text into storage, NUL-terminated.
static dd_status sys_files_win_store(const wchar_t* text, size_t units, dd_slice_u8 storage, dd_string* out,
                                     dd_error* error)
{
	const int need = WideCharToMultiByte(CP_UTF8, 0, text, (int)units, NULL, 0, NULL, NULL);
	if (need < 0 || (size_t)need + 1 > storage.len)
	{
		(void)dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The storage is too small for the canonical path."));
		return DD_TOO_SMALL;
	}
	WideCharToMultiByte(CP_UTF8, 0, text, (int)units, (LPSTR)storage.p, need, NULL, NULL);
	storage.p[need] = 0;
	out->p = storage.p;
	out->len = (size_t)need;
	return DD_OK;
}

dd_status sys_native_canonical(dd_string path, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	// The path's own buffer takes the final path once the file is open, since nothing reads the path after that.
	sys_win_path converted;
	DWORD got;
	DWORD code = ERROR_SUCCESS;
	HANDLE handle;
	const dd_status status = sys_win_path_make(path, &converted, error);
	if (status != DD_OK)
	{
		return status;
	}
	handle = CreateFileW(converted.text, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                     NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (handle == INVALID_HANDLE_VALUE)
	{
		code = GetLastError();
		if (sys_files_win_missing(code))
		{
			return dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The path is not there."));
		}
		return sys_files_win_fail(error, code);
	}
	got = GetFinalPathNameByHandleW(handle, converted.text, (DWORD)(sizeof converted.text / sizeof converted.text[0]),
	                                0);
	if (got == 0)
	{
		code = GetLastError();
	}
	CloseHandle(handle);
	if (got == 0)
	{
		return sys_files_win_fail(error, code);
	}
	if (got >= sizeof converted.text / sizeof converted.text[0])
	{
		return sys_files_win_fail(error, ERROR_FILENAME_EXCED_RANGE);
	}
	if (got >= 8 && wcsncmp(converted.text, L"\\\\?\\UNC\\", 8) == 0)
	{
		// Keep the two leading separators of a share: the sixth unit is the "C" of "UNC", which becomes one.
		converted.text[6] = L'\\';
		return sys_files_win_store(converted.text + 6, got - 6, storage, out, error);
	}
	if (got >= 4 && wcsncmp(converted.text, L"\\\\?\\", 4) == 0)
	{
		return sys_files_win_store(converted.text + 4, got - 4, storage, out, error);
	}
	return sys_files_win_store(converted.text, got, storage, out, error);
}
