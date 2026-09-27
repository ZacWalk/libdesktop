// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the Windows file system holds by name - the information and attributes of a path, moving and deleting,
// folders, the listing of a folder one entry at a time, and the folders the system names.

#include "sys_win.h"

#include "libdesktop/sys/path.h"

#include <shlobj.h>

// The attribute bits Windows keeps itself and sys does not set directly.
enum
{
	SYS_WIN_NOT_SET_BY_SYS = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT
};

static sys_kind sys_win_kind(const uint32_t attributes, const uint32_t reparse_tag)
{
	if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
	    (reparse_tag == IO_REPARSE_TAG_SYMLINK || reparse_tag == IO_REPARSE_TAG_MOUNT_POINT))
	{
		return SYS_KIND_LINK;
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
	{
		return SYS_KIND_DIRECTORY;
	}
	return SYS_KIND_FILE;
}

dd_status sys_path_info(const dd_string path, sys_file_info* out, dd_error* error)
{
	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}

	// The entry itself: a link is opened as a link, not followed.
	const HANDLE handle = CreateFileW(wide.text, FILE_READ_ATTRIBUTES,
	                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
	                                  FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (handle == INVALID_HANDLE_VALUE)
	{
		return sys_win_fail(error, GetLastError());
	}

	BY_HANDLE_FILE_INFORMATION info;
	const bool described = GetFileInformationByHandle(handle, &info) != 0;
	const uint32_t described_code = GetLastError();
	uint32_t reparse_tag = 0;
	if (described && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
	{
		FILE_ATTRIBUTE_TAG_INFO tag;
		if (GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof tag))
		{
			reparse_tag = tag.ReparseTag;
		}
	}
	CloseHandle(handle);
	if (!described)
	{
		return sys_win_fail(error, described_code);
	}

	sys_file_info result;
	result.size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
	result.kind = sys_win_kind(info.dwFileAttributes, reparse_tag);
	result.attributes = sys_win_attributes(info.dwFileAttributes);
	result.created = sys_win_time(info.ftCreationTime);
	result.modified = sys_win_time(info.ftLastWriteTime);
	result.accessed = sys_win_time(info.ftLastAccessTime);
	*out = result;
	return DD_OK;
}

dd_status sys_path_set_attributes(const dd_string path, const uint32_t attributes, dd_error* error)
{
	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}

	const uint32_t current = GetFileAttributesW(wide.text);
	if (current == INVALID_FILE_ATTRIBUTES)
	{
		return sys_win_fail(error, GetLastError());
	}

	const uint32_t mask = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
	                      FILE_ATTRIBUTE_ARCHIVE;
	uint32_t wanted = (current & ~(mask | SYS_WIN_NOT_SET_BY_SYS)) | sys_win_attribute_bits(attributes);
	if (wanted == 0)
	{
		wanted = FILE_ATTRIBUTE_NORMAL;
	}
	if (!SetFileAttributesW(wide.text, (uint32_t)wanted))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

dd_status sys_path_set_times(const dd_string path, const int64_t created, const int64_t modified,
                             const int64_t accessed, dd_error* error)
{
	if (created == SYS_TIME_UNSET && modified == SYS_TIME_UNSET && accessed == SYS_TIME_UNSET)
	{
		return DD_OK;
	}

	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}

	const HANDLE handle = CreateFileW(wide.text, FILE_WRITE_ATTRIBUTES,
	                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
	                                  FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (handle == INVALID_HANDLE_VALUE)
	{
		return sys_win_fail(error, GetLastError());
	}

	FILETIME c = {0, 0};
	FILETIME m = {0, 0};
	FILETIME a = {0, 0};
	if (created != SYS_TIME_UNSET)
	{
		c = sys_win_filetime(created);
	}
	if (modified != SYS_TIME_UNSET)
	{
		m = sys_win_filetime(modified);
	}
	if (accessed != SYS_TIME_UNSET)
	{
		a = sys_win_filetime(accessed);
	}
	const BOOL set = SetFileTime(handle, created != SYS_TIME_UNSET ? &c : NULL, accessed != SYS_TIME_UNSET ? &a : NULL,
	                             modified != SYS_TIME_UNSET ? &m : NULL);
	const uint32_t code = GetLastError();
	CloseHandle(handle);
	if (!set)
	{
		return sys_win_fail(error, code);
	}
	return DD_OK;
}

dd_status sys_path_delete(const dd_string path, dd_error* error)
{
	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}

	const uint32_t attributes = GetFileAttributesW(wide.text);
	if (attributes == INVALID_FILE_ATTRIBUTES)
	{
		return sys_win_fail(error, GetLastError());
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
	{
		(void)dd_fail(error, DD_IS_DIRECTORY, dd_string_make(NULL, 0));
		return DD_IS_DIRECTORY;
	}
	if (!DeleteFileW(wide.text))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

// Moves source, already as the system takes it, to to. The target is made in a frame of its own, so that neither frame
// holds both paths. *code, when not null, is the system's error, 0 on success.
static dd_status sys_win_move_to(const wchar_t* source, const dd_string to, const uint32_t flags, uint32_t* code,
                                 dd_error* error)
{
	sys_win_path target;
	const dd_status made = sys_win_path_make(to, &target, error);
	if (made != DD_OK)
	{
		return made;
	}
	if (!MoveFileExW(source, target.text, (uint32_t)flags))
	{
		const uint32_t last = GetLastError();
		if (code != NULL)
		{
			*code = last;
		}
		return sys_win_fail(error, last);
	}
	return DD_OK;
}

static dd_status sys_win_move(const dd_string from, const dd_string to, const uint32_t flags, uint32_t* code,
                              dd_error* error)
{
	sys_win_path source;
	const dd_status made = sys_win_path_make(from, &source, error);
	if (made != DD_OK)
	{
		return made;
	}
	return sys_win_move_to(source.text, to, flags, code, error);
}

dd_status sys_path_rename(const dd_string from, const dd_string to, dd_error* error)
{
	// No flags: the move never replaces, and it never copies across volumes.
	return sys_win_move(from, to, 0, NULL, error);
}

dd_status sys_path_replace(const dd_string from, const dd_string to, dd_error* error)
{
	if (sys_test_atomic_forced(SYS_ATOMIC_TEST_COMMIT))
	{
		return sys_test_fail(error, "the test set the atomic publish's commit to fail");
	}
	return sys_win_move(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH, NULL, error);
}

dd_status sys_path_move_native(const dd_string from, const dd_string to, const bool replace, bool* cross_volume,
                               dd_error* error)
{
	uint32_t code = 0;
	*cross_volume = false;
	if (replace && sys_test_atomic_forced(SYS_ATOMIC_TEST_COMMIT))
	{
		return sys_test_fail(error, "the test set the atomic publish's commit to fail");
	}
	const dd_status status = sys_win_move(from, to, replace ? MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH : 0,
	                                      &code, error);
	*cross_volume = status != DD_OK && code == ERROR_NOT_SAME_DEVICE;
	return status;
}

dd_status sys_dir_create(const dd_string path, dd_error* error)
{
	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}
	if (!CreateDirectoryW(wide.text, NULL))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

dd_status sys_dir_remove(const dd_string path, dd_error* error)
{
	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}
	if (!RemoveDirectoryW(wide.text))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

// ---- Listing a folder ----------------------------------------------------------------------------------------------

_Static_assert(sizeof(WIN32_FIND_DATAW) <= sizeof(((sys_dir_iter*)0)->state),
               "the listing's state must hold a WIN32_FIND_DATAW");

static bool sys_win_is_dot_entry(const wchar_t* name)
{
	return name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'));
}

static sys_file_info sys_win_find_info(const WIN32_FIND_DATAW* data)
{
	sys_file_info info;
	info.size = ((uint64_t)data->nFileSizeHigh << 32) | data->nFileSizeLow;
	info.kind = sys_win_kind(data->dwFileAttributes, data->dwReserved0);
	info.attributes = sys_win_attributes(data->dwFileAttributes);
	info.created = sys_win_time(data->ftCreationTime);
	info.modified = sys_win_time(data->ftLastWriteTime);
	info.accessed = sys_win_time(data->ftLastAccessTime);
	return info;
}

static bool sys_win_separator(const uint8_t c)
{
	return c == '\\' || c == '/';
}

size_t sys_path_share_root(const dd_string path)
{
	size_t at = 2;
	if (path.len < 3 || !sys_win_separator(path.p[0]) || !sys_win_separator(path.p[1]))
	{
		return 0;
	}
	if (path.len >= 4 && (path.p[2] == '?' || path.p[2] == '.') && sys_win_separator(path.p[3]))
	{
		const bool unc = path.len >= 8 && (path.p[4] | 0x20) == 'u' && (path.p[5] | 0x20) == 'n' &&
		                 (path.p[6] | 0x20) == 'c' && sys_win_separator(path.p[7]);
		if (!unc)
		{
			return 4;
		}
		at = 8;
	}
	for (int part = 0; part < 2; ++part)
	{
		at += part;
		while (at < path.len && !sys_win_separator(path.p[at]))
		{
			++at;
		}
		if (at == path.len)
		{
			break;
		}
	}
	return at;
}

dd_status sys_dir_open(const dd_string path, sys_dir_iter* it, dd_error* error)
{
	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}

	const uint32_t attributes = GetFileAttributesW(wide.text);
	if (attributes == INVALID_FILE_ATTRIBUTES)
	{
		return sys_win_fail(error, GetLastError());
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
	{
		(void)dd_fail(error, DD_NOT_DIRECTORY, dd_string_make(NULL, 0));
		return DD_NOT_DIRECTORY;
	}

	size_t length = 0;
	while (length < SYS_WIN_MAX_PATH && wide.text[length] != L'\0')
	{
		++length;
	}
	if (length + 2 > SYS_WIN_MAX_PATH)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (length > 0 && (wide.text[length - 1] == L'\\' || wide.text[length - 1] == L'/'))
	{
		wide.text[length] = L'*';
		wide.text[length + 1] = L'\0';
	}
	else
	{
		wide.text[length] = L'\\';
		wide.text[length + 1] = L'*';
		wide.text[length + 2] = L'\0';
	}

	WIN32_FIND_DATAW* data = (WIN32_FIND_DATAW*)(void*)it->state;
	const HANDLE find = FindFirstFileExW(wide.text, FindExInfoBasic, data, FindExSearchNameMatch, NULL,
	                                     FIND_FIRST_EX_LARGE_FETCH);
	if (find == INVALID_HANDLE_VALUE)
	{
		const uint32_t code = GetLastError();
		if (code != ERROR_FILE_NOT_FOUND)
		{
			return sys_win_fail(error, code);
		}
		// A drive's root has no "." entry, so an empty one has nothing to find.
		it->native = 0;
		it->done = true;
		return DD_OK;
	}

	it->native = (uintptr_t)find;
	it->done = false;
	return DD_OK;
}

dd_status sys_dir_next_one(sys_dir_iter* it, dd_slice_u8 name_storage, sys_dir_entry* entry, bool* found,
                           dd_error* error)
{
	*found = false;
	if (it->done)
	{
		return DD_OK;
	}
	if (it->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	const HANDLE find = (HANDLE)it->native;
	WIN32_FIND_DATAW* data = (WIN32_FIND_DATAW*)(void*)it->state;
	while (sys_win_is_dot_entry(data->cFileName))
	{
		if (!FindNextFileW(find, data))
		{
			const uint32_t code = GetLastError();
			if (code == ERROR_NO_MORE_FILES)
			{
				it->done = true;
				return DD_OK;
			}
			return sys_win_fail(error, code);
		}
	}

	// The entry is taken only once its name fits, so a caller with too little storage can retry with more.
	dd_string name;
	const dd_status narrowed = sys_win_narrow(data->cFileName, wcslen(data->cFileName), name_storage, &name);
	if (narrowed != DD_OK)
	{
		if (narrowed != DD_TOO_SMALL)
		{
			(void)dd_fail(error, narrowed, dd_string_make(NULL, 0));
		}
		return narrowed;
	}

	entry->name = name;
	entry->info = sys_win_find_info(data);

	const uint32_t advance_failed = FindNextFileW(find, data) ? 0 : GetLastError();
	if (advance_failed == ERROR_NO_MORE_FILES)
	{
		it->done = true;
	}
	else if (advance_failed != 0)
	{
		it->done = true;
		return sys_win_fail(error, advance_failed);
	}

	*found = true;
	return DD_OK;
}

void sys_dir_close(sys_dir_iter* it)
{
	if (it->native != 0)
	{
		FindClose((HANDLE)it->native);
	}
	memset(it, 0, sizeof *it);
}

// ---- The folders the system names ----------------------------------------------------------------------------------

// Writes a wide path into storage through the UTF-8 conversion every result takes, with the trailing separator dropped
// unless the path is a drive's root.
static dd_status sys_win_folder_result(const wchar_t* text, size_t units, dd_slice_u8 storage, dd_string* out)
{
	if (units > 3 && (text[units - 1] == L'\\' || text[units - 1] == L'/'))
	{
		--units;
	}
	return sys_win_narrow(text, units, storage, out);
}

dd_status sys_folder_path(const sys_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	sys_win_path wide;
	const uint32_t capacity = SYS_WIN_MAX_PATH + 8;
	uint32_t units = 0;

	switch (folder)
	{
	case SYS_FOLDER_CURRENT: units = GetCurrentDirectoryW((uint32_t)capacity, wide.text); break;
	case SYS_FOLDER_TEMP: units = GetTempPathW((uint32_t)capacity, wide.text); break;
	case SYS_FOLDER_HOME:
	{
		PWSTR known = NULL;
		const HRESULT hr = SHGetKnownFolderPath(&FOLDERID_Profile, 0, NULL, &known);
		if (FAILED(hr) || known == NULL)
		{
			if (known != NULL)
			{
				CoTaskMemFree(known);
			}
			(void)dd_fail(error, DD_NOT_FOUND, dd_string_make(NULL, 0));
			return DD_NOT_FOUND;
		}
		const size_t length = wcslen(known);
		if (length >= capacity)
		{
			CoTaskMemFree(known);
			return DD_TOO_SMALL;
		}
		memcpy(wide.text, known, (length + 1) * sizeof(wchar_t));
		CoTaskMemFree(known);
		units = (uint32_t)length;
		break;
	}
	case SYS_FOLDER_EXECUTABLE:
	{
		units = GetModuleFileNameW(NULL, wide.text, (uint32_t)capacity);
		if (units == 0 || units >= capacity)
		{
			return sys_win_fail(error, units == 0 ? GetLastError() : ERROR_INSUFFICIENT_BUFFER);
		}
		while (units > 0 && wide.text[units - 1] != L'\\' && wide.text[units - 1] != L'/')
		{
			--units;
		}
		if (units > 0)
		{
			--units; // the separator before the file name
		}
		break;
	}
	}

	if (units == 0 || units >= capacity)
	{
		return sys_win_fail(error, units == 0 ? GetLastError() : ERROR_INSUFFICIENT_BUFFER);
	}
	const dd_status status = sys_win_folder_result(wide.text, units, storage, out);
	if (status != DD_OK && status != DD_TOO_SMALL)
	{
		(void)dd_fail(error, status, dd_string_make(NULL, 0));
	}
	return status;
}

// The space on the volume that holds an existing path. GetDiskFreeSpaceExW takes a folder, so a file is asked by the folder it
// is in, which is on the same volume.
dd_status sys_volume_space(const dd_string path, uint64_t* available, uint64_t* total, dd_error* error)
{
	*available = 0;
	*total = 0;
	// The path is made absolute as the system takes it - sys_win_path_make resolves every path that is not prefixed - so it
	// names the volume whatever folder the program works in, and a long path's \\?\ prefix stays.
	sys_win_path full;
	const dd_status made = sys_win_path_make(path, &full, error);
	if (made != DD_OK)
	{
		return made;
	}

	const uint32_t attributes = GetFileAttributesW(full.text);
	if (attributes == INVALID_FILE_ATTRIBUTES)
	{
		return sys_win_fail(error, GetLastError());
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
	{
		wchar_t* separator = wcsrchr(full.text, L'\\');
		wchar_t* other = wcsrchr(full.text, L'/');
		if (other != NULL && (separator == NULL || other > separator))
		{
			separator = other;
		}
		if (separator == NULL)
		{
			return sys_win_fail(error, ERROR_PATH_NOT_FOUND);
		}
		separator[1] = L'\0';
	}

	ULARGE_INTEGER caller_free;
	ULARGE_INTEGER volume_total;
	ULARGE_INTEGER volume_free;
	if (!GetDiskFreeSpaceExW(full.text, &caller_free, &volume_total, &volume_free))
	{
		return sys_win_fail(error, GetLastError());
	}
	*available = caller_free.QuadPart;
	*total = volume_total.QuadPart;
	return DD_OK;
}

dd_status sys_executable_path(dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	sys_win_path wide;
	const uint32_t capacity = SYS_WIN_MAX_PATH + 8;
	const uint32_t units = GetModuleFileNameW(NULL, wide.text, (uint32_t)capacity);
	if (units == 0 || units >= capacity)
	{
		return sys_win_fail(error, units == 0 ? GetLastError() : ERROR_INSUFFICIENT_BUFFER);
	}
	const dd_status status = sys_win_narrow(wide.text, units, storage, out);
	if (status != DD_OK && status != DD_TOO_SMALL)
	{
		(void)dd_fail(error, status, dd_string_make(NULL, 0));
	}
	return status;
}
