// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the POSIX file system holds by name - the information and attributes of a path, moving, replacing and
// deleting, folders, the listing of a folder one entry at a time, and the folders the system names.

#include "sys_posix.h"

#include "seams.h"

#include "libdesktop/sys/path.h"

#include <dirent.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>

dd_status sys_path_info(const dd_string path, sys_file_info* out, dd_error* error)
{
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}
	return sys_posix_info_at(AT_FDCWD, text.text, AT_SYMLINK_NOFOLLOW, out, error);
}

dd_status sys_path_set_attributes(const dd_string path, const uint32_t attributes, dd_error* error)
{
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}

	struct stat status;
	if (stat(text.text, &status) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	if (S_ISDIR(status.st_mode))
	{
		return sys_posix_store_attributes(-1, text.text, true, attributes, error);
	}

	// Storing takes write permission, which a read-only file has given up; read-only is then taken from everyone, or given
	// back to the owner.
	const bool added_write = (status.st_mode & S_IWUSR) == 0;
	if (added_write && chmod(text.text, (status.st_mode | S_IWUSR) & 07777) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	const dd_status stored = sys_posix_store_attributes(-1, text.text, false, attributes, error);
	if (stored != DD_OK)
	{
		if (added_write)
		{
			(void)chmod(text.text, status.st_mode & 07777);
		}
		return stored;
	}
	const mode_t mode = (attributes & SYS_ATTR_READ_ONLY) != 0 ? status.st_mode & ~(mode_t)0222
	                                                           : status.st_mode | S_IWUSR;
	if (chmod(text.text, mode & 07777) != 0)
	{
		return sys_posix_fail(error, errno);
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

	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}
	if (created != SYS_TIME_UNSET)
	{
		(void)dd_fail(error, DD_UNSUPPORTED, dd_string_make(NULL, 0));
		return DD_UNSUPPORTED;
	}

	// UTIME_OMIT leaves a time as it is.
	struct timespec times[2];
	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_OMIT;
	times[1].tv_sec = 0;
	times[1].tv_nsec = UTIME_OMIT;
	if (accessed != SYS_TIME_UNSET)
	{
		times[0] = sys_posix_timespec(accessed);
	}
	if (modified != SYS_TIME_UNSET)
	{
		times[1] = sys_posix_timespec(modified);
	}
	if (utimensat(AT_FDCWD, text.text, times, AT_SYMLINK_NOFOLLOW) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

size_t sys_path_share_root(const dd_string path)
{
	(void)path;
	return 0;
}

dd_status sys_path_delete(const dd_string path, dd_error* error)
{
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}

	struct stat status;
	if (lstat(text.text, &status) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	if (S_ISDIR(status.st_mode))
	{
		(void)dd_fail(error, DD_IS_DIRECTORY, dd_string_make(NULL, 0));
		return DD_IS_DIRECTORY;
	}
	if (unlink(text.text) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

// Renames from to to, never over an entry there. *code is errno on a refusal, 0 otherwise.
static dd_status sys_posix_rename(const dd_string from, const dd_string to, int* code, dd_error* error)
{
	sys_posix_path source;
	sys_posix_path target;
	const dd_status made = sys_posix_path_make(from, &source, error);
	if (made != DD_OK)
	{
		return made;
	}
	const dd_status target_made = sys_posix_path_make(to, &target, error);
	if (target_made != DD_OK)
	{
		return target_made;
	}
	if (sys_posix_rename_no_replace(source.text, target.text) != 0)
	{
		*code = errno;
		return sys_posix_fail(error, *code);
	}
	return DD_OK;
}

// Puts from over to. *code is errno on a refusal, 0 otherwise.
static dd_status sys_posix_replace(const dd_string from, const dd_string to, int* code, dd_error* error)
{
	sys_posix_path source;
	sys_posix_path target;
	const dd_status made = sys_posix_path_make(from, &source, error);
	if (made != DD_OK)
	{
		return made;
	}
	const dd_status target_made = sys_posix_path_make(to, &target, error);
	if (target_made != DD_OK)
	{
		return target_made;
	}
	struct stat dst_st;
	if (lstat(target.text, &dst_st) == 0 && S_ISREG(dst_st.st_mode))
	{
		(void)chmod(source.text, dst_st.st_mode & 07777u);
	}
	if (rename(source.text, target.text) != 0)
	{
		*code = errno;
		return sys_posix_fail(error, *code);
	}
	return DD_OK;
}

dd_status sys_path_rename(const dd_string from, const dd_string to, dd_error* error)
{
	int code = 0;
	return sys_posix_rename(from, to, &code, error);
}

dd_status sys_path_replace(const dd_string from, const dd_string to, dd_error* error)
{
	if (sys_test_atomic_forced(SYS_ATOMIC_TEST_COMMIT))
	{
		return sys_test_fail(error, "the test set the atomic publish's commit to fail");
	}
	int code = 0;
	return sys_posix_replace(from, to, &code, error);
}

dd_status sys_path_move_native(const dd_string from, const dd_string to, const bool replace, bool* cross_volume,
                               dd_error* error)
{
	int code = 0;
	*cross_volume = false;
	if (replace && sys_test_atomic_forced(SYS_ATOMIC_TEST_COMMIT))
	{
		return sys_test_fail(error, "the test set the atomic publish's commit to fail");
	}
	const dd_status status = replace ? sys_posix_replace(from, to, &code, error)
	                                 : sys_posix_rename(from, to, &code, error);
	*cross_volume = status != DD_OK && code == EXDEV;
	return status;
}

dd_status sys_dir_create(const dd_string path, dd_error* error)
{
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}
	if (mkdir(text.text, 0777) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

dd_status sys_dir_remove(const dd_string path, dd_error* error)
{
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}
	if (rmdir(text.text) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

// ---- Listing a folder ----------------------------------------------------------------------------------------------

dd_status sys_dir_open(const dd_string path, sys_dir_iter* it, dd_error* error)
{
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}

	struct stat status;
	if (stat(text.text, &status) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	if (!S_ISDIR(status.st_mode))
	{
		(void)dd_fail(error, DD_NOT_DIRECTORY, dd_string_make(NULL, 0));
		return DD_NOT_DIRECTORY;
	}
	DIR* dir = opendir(text.text);
	if (dir == NULL)
	{
		return sys_posix_fail(error, errno);
	}

	memset(it, 0, sizeof *it);
	it->native = (uintptr_t)dir;
	return DD_OK;
}

// Stashed entry in it->state when the caller's name_storage is too small, avoiding per-entry telldir() allocations.
enum
{
	SYS_POSIX_DIR_NAME_MAX = 512
};

typedef struct sys_posix_dir_saved
{
	bool has_pending;
	size_t name_len;
	sys_file_info info;
	char name[SYS_POSIX_DIR_NAME_MAX];
} sys_posix_dir_saved;

_Static_assert(sizeof(sys_posix_dir_saved) <= sizeof(((sys_dir_iter*)0)->state),
               "sys_posix_dir_saved must fit inside sys_dir_iter.state");

dd_status sys_dir_next_one(sys_dir_iter* it, const dd_slice_u8 name_storage, sys_dir_entry* entry, bool* found,
                           dd_error* error)
{
	*found = false;
	if (it->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (it->done)
	{
		return DD_OK;
	}

	sys_posix_dir_saved* saved = (sys_posix_dir_saved*)(void*)it->state;
	if (saved->has_pending)
	{
		dd_string copy;
		const dd_status put = sys_put_text(name_storage, ld_string_make((const uint8_t*)saved->name, saved->name_len),
		                                   &copy);
		if (put != DD_OK)
		{
			return put;
		}
		saved->has_pending = false;
		entry->name = copy;
		entry->info = saved->info;
		*found = true;
		return DD_OK;
	}

	DIR* dir = (DIR*)it->native;
	for (;;)
	{
		errno = 0;
		const struct dirent* item = readdir(dir);
		if (item == NULL)
		{
			if (errno != 0)
			{
				return sys_posix_fail(error, errno);
			}
			it->done = true;
			return DD_OK;
		}
		const char* name = item->d_name;
		if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))
		{
			continue;
		}

		sys_file_info info;
		const dd_status described = sys_posix_info_at(dirfd(dir), name, AT_SYMLINK_NOFOLLOW, &info, error);
		if (described == DD_NOT_FOUND)
		{
			continue; // removed since the folder was read
		}
		if (described != DD_OK)
		{
			return described;
		}

		const size_t name_len = strlen(name);
		dd_string copy;
		const dd_status put = sys_put_text(name_storage, ld_string_make((const uint8_t*)name, name_len), &copy);
		if (put == DD_TOO_SMALL)
		{
			if (name_len < sizeof saved->name)
			{
				saved->has_pending = true;
				saved->name_len = name_len;
				saved->info = info;
				memcpy(saved->name, name, name_len + 1);
			}
			return DD_TOO_SMALL;
		}
		if (put != DD_OK)
		{
			return put;
		}

		entry->name = copy;
		entry->info = info;
		*found = true;
		return DD_OK;
	}
}

void sys_dir_close(sys_dir_iter* it)
{
	if (it->native != 0)
	{
		(void)closedir((DIR*)it->native);
	}
	memset(it, 0, sizeof *it);
}

// ---- The folders the system names ----------------------------------------------------------------------------------

// Writes a folder's path into storage, without the trailing slash a root keeps.
static dd_status sys_posix_folder_result(const char* text, size_t len, dd_slice_u8 storage, dd_string* out)
{
	if (len > 1 && text[len - 1] == '/')
	{
		--len;
	}
	return sys_put_text(storage, ld_string_make((const uint8_t*)text, len), out);
}

dd_status sys_folder_path(const sys_folder folder, const dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	char text[SYS_POSIX_MAX_PATH];
	const char* value = NULL;
	switch (folder)
	{
	case SYS_FOLDER_CURRENT:
		if (getcwd(text, sizeof text) == NULL)
		{
			return sys_posix_fail(error, errno);
		}
		value = text;
		break;
	case SYS_FOLDER_TEMP:
		value = getenv("TMPDIR");
		if (value == NULL || value[0] == 0)
		{
			value = "/tmp";
		}
		break;
	case SYS_FOLDER_HOME:
	{
		value = getenv("HOME");
		if (value == NULL || value[0] == 0)
		{
			struct passwd account;
			struct passwd* found = NULL;
			char scratch[4096];
			if (getpwuid_r(getuid(), &account, scratch, sizeof scratch, &found) != 0 || found == NULL)
			{
				(void)dd_fail(error, DD_NOT_FOUND, dd_string_make(NULL, 0));
				return DD_NOT_FOUND;
			}
			value = found->pw_dir;
		}
		break;
	}
	case SYS_FOLDER_EXECUTABLE:
	{
		char exe[SYS_POSIX_MAX_PATH];
		if (sys_posix_executable_path(exe, sizeof exe) < 0)
		{
			return sys_posix_fail(error, errno);
		}
		const char* slash = strrchr(exe, '/');
		if (slash == NULL)
		{
			return sys_posix_fail(error, ENOENT);
		}
		const size_t len = slash == exe ? 1 : (size_t)(slash - exe);
		return sys_put_text(storage, ld_string_make((const uint8_t*)exe, len), out);
	}
	}
	// A folder that no case named - a number that is not a sys_folder - finds nothing.
	if (value == NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	return sys_posix_folder_result(value, strlen(value), storage, out);
}

// The space on the volume that holds an existing path, from statvfs: what the caller may use, and the volume's size, both
// in the fundamental block size the system reports.
dd_status sys_volume_space(const dd_string path, uint64_t* available, uint64_t* total, dd_error* error)
{
	*available = 0;
	*total = 0;
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}
	struct statvfs space;
	if (statvfs(text.text, &space) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	*available = (uint64_t)space.f_bavail * (uint64_t)space.f_frsize;
	*total = (uint64_t)space.f_blocks * (uint64_t)space.f_frsize;
	return DD_OK;
}

dd_status sys_executable_path(const dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	char text[SYS_POSIX_MAX_PATH];
	if (sys_posix_executable_path(text, sizeof text) < 0)
	{
		return sys_posix_fail(error, errno);
	}
	return sys_posix_text_result(storage, text, out);
}
