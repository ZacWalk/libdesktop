// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows side of a path's state, a folder's entries, file-name rules and canonical paths, over
// GetFileAttributesEx, FindFirstFileEx and GetFinalPathNameByHandle. The paths are long-path aware.

#include "files_win.h"
#include "libdesktop/sys/atomic.h"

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
	(void)sys_win_arena_text(arena, text, units, &result);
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

static bool sys_files_win_is_link_tag(DWORD tag)
{
	return tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT;
}

static DWORD sys_files_win_reparse_tag(const wchar_t* path)
{
	WIN32_FIND_DATAW found;
	const HANDLE search = FindFirstFileW(path, &found);
	if (search == INVALID_HANDLE_VALUE)
	{
		return 0;
	}
	FindClose(search);
	return found.dwReserved0;
}

// The base's flags for a Windows attribute set and reparse tag (dwReserved0).
static uint32_t sys_files_win_flags(DWORD attributes, DWORD reparse_tag)
{
	uint32_t flags = 0;
	const bool directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	const bool link = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && sys_files_win_is_link_tag(reparse_tag);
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

// GetFileInformationByName's FileStatBasicByNameInfo answer, as the Windows 11 24H2 SDK lays it out: the build targets
// systems older than the call, so it is declared here and resolved at run time.
typedef struct sys_files_win_stat_basic
{
	LARGE_INTEGER file_id;
	LARGE_INTEGER creation_time;
	LARGE_INTEGER last_access_time;
	LARGE_INTEGER last_write_time;
	LARGE_INTEGER change_time;
	LARGE_INTEGER allocation_size;
	LARGE_INTEGER end_of_file;
	DWORD attributes;
	DWORD reparse_tag;
	DWORD links;
	DWORD device_type;
	DWORD device_characteristics;
	DWORD reserved;
	LARGE_INTEGER volume_serial;
	uint8_t file_id_128[16];
} sys_files_win_stat_basic;

enum
{
	SYS_FILES_WIN_STAT_BASIC_BY_NAME = 3 // FileStatBasicByNameInfo
};

typedef BOOL(WINAPI* sys_files_win_by_name_fn)(PCWSTR, int, PVOID, ULONG);

// GetFileInformationByName, from Windows 11 24H2, or NULL on a system without it. Resolved once.
static sys_files_win_by_name_fn sys_files_win_by_name(void)
{
	static uintptr_t resolved_once;
	uintptr_t resolved = sys_atomic_load_uptr(&resolved_once);
	if (resolved == 0)
	{
		FARPROC proc = NULL;
		const HMODULE base = GetModuleHandleW(L"kernelbase.dll");
		proc = base != NULL ? GetProcAddress(base, "GetFileInformationByName") : NULL;
		if (proc == NULL)
		{
			const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
			proc = kernel32 != NULL ? GetProcAddress(kernel32, "GetFileInformationByName") : NULL;
		}
		resolved = proc != NULL ? (uintptr_t)(void*)proc : 1;
		sys_atomic_store_uptr(&resolved_once, resolved);
	}
	return resolved != 1 ? (sys_files_win_by_name_fn)(void*)resolved : NULL;
}

static FILETIME sys_files_win_filetime(const LARGE_INTEGER time)
{
	FILETIME out;
	out.dwLowDateTime = (DWORD)((uint64_t)time.QuadPart & 0xFFFFFFFFu);
	out.dwHighDateTime = (DWORD)((uint64_t)time.QuadPart >> 32);
	return out;
}

// The state of path from one call that opens nothing, where the system has GetFileInformationByName and the file
// system answers it: true with *out filled, or with *missing set where nothing is there. False where the caller must
// ask the older way.
static bool sys_files_win_state_by_name(const wchar_t* wide, sys_path_state* out, bool* missing)
{
	const sys_files_win_by_name_fn by_name = sys_files_win_by_name();
	if (by_name == NULL)
	{
		return false;
	}
	sys_files_win_stat_basic info;
	memset(&info, 0, sizeof info);
	if (!by_name(wide, SYS_FILES_WIN_STAT_BASIC_BY_NAME, &info, (ULONG)sizeof info))
	{
		*missing = sys_files_win_missing(GetLastError());
		return *missing;
	}
	out->presence = SYS_PRESENCE_FOUND;
	out->flags = sys_files_win_flags(info.attributes, info.reparse_tag);
	out->size = (out->flags & SYS_STATE_DIRECTORY) != 0 ? 0 : (uint64_t)info.end_of_file.QuadPart;
	out->created = sys_win_time(sys_files_win_filetime(info.creation_time));
	out->modified = sys_win_time(sys_files_win_filetime(info.last_write_time));
	// The serial is the 32 bits the older call gives, so a file's identity is the same whichever way it was asked.
	out->flags |= SYS_STATE_IDENTITY;
	out->volume = (uint32_t)((uint64_t)info.volume_serial.QuadPart & 0xFFFFFFFFu);
	out->index = (uint64_t)info.file_id.QuadPart;
	return true;
}

// One call that opens nothing where the system has GetFileInformationByName, since a state is asked for each item a
// view shows and an open costs a round trip on a share; otherwise the attributes, the reparse tag of a reparse point,
// and the identity from a handle.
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
		bool missing = false;
		if (sys_files_win_state_by_name(wide, out, &missing))
		{
			if (missing)
			{
				memset(out, 0, sizeof *out);
				out->presence = SYS_PRESENCE_NOT_FOUND;
			}
		}
		else if (!GetFileAttributesExW(wide, GetFileExInfoStandard, &data))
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
			const DWORD reparse_tag = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0
			                              ? sys_files_win_reparse_tag(wide)
			                              : 0;
			out->presence = SYS_PRESENCE_FOUND;
			out->flags = sys_files_win_flags(data.dwFileAttributes, reparse_tag);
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

// A folder that could not be enumerated: missing, not a folder, or refused for another reason. A drive's root has no "."
// entry, so an empty one finds nothing: that is a folder with no entries, DD_OK.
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
		if (state.presence == SYS_PRESENCE_FOUND && code == ERROR_FILE_NOT_FOUND)
		{
			return DD_OK;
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
	entry.flags = sys_files_win_flags(data->dwFileAttributes, data->dwReserved0);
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

// Windows gives a new file the permissions of its folder.
void sys_native_copy_mode(const sys_file* from, const sys_file* to)
{
	(void)from;
	(void)to;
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
	if (sys_win_narrow(text, units, storage, out) != DD_OK)
	{
		(void)dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The storage is too small for the canonical path."));
		return DD_TOO_SMALL;
	}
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
