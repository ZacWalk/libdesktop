// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the POSIX side of a path's state, a folder's entries, file-name rules and canonical paths, over lstat, stat,
// access, opendir and realpath. Shared by Linux and macOS; what the two systems answer differently is in their own
// folders (the seams for birth times are in seams.h).

#include "sys_posix.h"

#include "../files/files_internal.h"
#include "seams.h"

#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sys_native_copy_mode(const sys_file* from, const sys_file* to)
{
	struct stat status;
	if (fstat((int)(from->native - 1), &status) == 0)
	{
		(void)fchmod((int)(to->native - 1), status.st_mode & 0777);
	}
}

// Records an errno, with the system's words for it, and returns its status.
static dd_status sys_files_posix_fail(dd_error* error, int code)
{
	return sys_posix_fail(error, code);
}

// The path as a NUL-terminated buffer for a system call.
static dd_status sys_files_posix_path(dd_string path, sys_posix_path* out, dd_error* error)
{
	return sys_posix_path_make(path, out, error);
}

// The base's flags for an entry under dirfd (or AT_FDCWD), from its link status and its target's status.
static uint32_t sys_files_posix_flags_at(int dfd, const char* path, const struct stat* link, const struct stat* target,
                                         const char* name, size_t name_len)
{
	uint32_t flags = 0;
	const bool is_link = S_ISLNK(link->st_mode);
	const bool directory = !is_link && S_ISDIR(link->st_mode);
	(void)target;
	if (is_link)
	{
		flags |= SYS_STATE_LINK;
	}
	if (directory)
	{
		flags |= SYS_STATE_DIRECTORY | SYS_STATE_CAN_RECURSE;
	}
	if (name_len != 0 && name[0] == '.')
	{
		flags |= SYS_STATE_HIDDEN;
	}
	if (faccessat(dfd, path, W_OK, 0) != 0)
	{
		flags |= SYS_STATE_READ_ONLY;
	}
	return flags;
}

static int64_t sys_files_posix_ticks(struct timespec ts)
{
	return sys_posix_ticks(ts);
}

// The state of the entry at path: its link status, and its size and times as its target reports them.
dd_status sys_native_state(dd_string path, sys_path_state* out, dd_error* error)
{
	sys_posix_path buf;
	struct stat link, target;
	struct timespec birth;
	dd_status status;
	const char* base;
	size_t base_len;
	memset(out, 0, sizeof *out);
	status = sys_files_posix_path(path, &buf, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (lstat(buf.text, &link) != 0)
	{
		const int code = errno;
		if (code == ENOENT || code == ENOTDIR)
		{
			out->presence = SYS_PRESENCE_NOT_FOUND;
			return DD_OK;
		}
		return sys_files_posix_fail(error, code);
	}
	if (S_ISLNK(link.st_mode))
	{
		if (stat(buf.text, &target) != 0)
		{
			target = link;
		}
	}
	else
	{
		target = link;
	}
	base = strrchr(buf.text, '/');
	base = base != NULL ? base + 1 : buf.text;
	base_len = strlen(base);
	out->presence = SYS_PRESENCE_FOUND;
	out->flags = sys_files_posix_flags_at(AT_FDCWD, buf.text, &link, &target, base, base_len);
	out->size = S_ISREG(target.st_mode) ? (uint64_t)target.st_size : 0;
	out->modified = sys_files_posix_ticks(sys_posix_mtime(&target));
	out->created = sys_posix_birth_at(AT_FDCWD, buf.text, S_ISLNK(link.st_mode), &birth) ? sys_files_posix_ticks(birth)
	                                                                                     : SYS_TIME_UNSET;
	out->volume = (uint64_t)link.st_dev;
	out->index = (uint64_t)link.st_ino;
	out->flags |= SYS_STATE_IDENTITY;
	return DD_OK;
}

// The state of one entry of a folder being listed, relative to dfd.
static void sys_files_posix_entry(int dfd, const char* name, sys_native_entry* entry, const struct stat* link,
                                  const struct stat* target)
{
	struct timespec birth;
	entry->size = S_ISREG(target->st_mode) ? (uint64_t)target->st_size : 0;
	entry->created = sys_posix_birth_at(dfd, name, S_ISLNK(link->st_mode), &birth) ? sys_files_posix_ticks(birth)
	                                                                               : SYS_TIME_UNSET;
	entry->modified = sys_files_posix_ticks(sys_posix_mtime(target));
	entry->volume = (uint64_t)link->st_dev;
	entry->index = (uint64_t)link->st_ino;
	entry->flags = sys_files_posix_flags_at(dfd, name, link, target, name, strlen(name)) | SYS_STATE_IDENTITY;
}

// The refusal of a listing's memory, with the folder closed.
static dd_status sys_files_posix_list_refused(DIR* dir, dd_error* error)
{
	(void)closedir(dir);
	(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The folder's entries could not be read: memory is short."));
	return DD_NO_MEMORY;
}

dd_status sys_native_list(dd_string folder, dd_arena* arena, sys_native_entries* out, dd_error* error)
{
	sys_posix_path buf;
	DIR* dir;
	int dfd;
	sys_native_entry* list = NULL;
	size_t n = 0;
	size_t cap = 0;
	dd_status status;
	out->p = NULL;
	out->len = 0;
	status = sys_files_posix_path(folder, &buf, error);
	if (status != DD_OK)
	{
		return status;
	}
	dir = opendir(buf.text);
	if (dir == NULL)
	{
		const int code = errno;
		if (code == ENOENT)
		{
			(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The folder is not there."));
			return DD_NOT_FOUND;
		}
		if (code == ENOTDIR)
		{
			(void)dd_fail(error, DD_NOT_DIRECTORY, dd_string_cstr("The path is not a folder."));
			return DD_NOT_DIRECTORY;
		}
		return sys_files_posix_fail(error, code);
	}
	dfd = dirfd(dir);
	for (;;)
	{
		const struct dirent* item;
		struct stat link;
		struct stat target;
		sys_native_entry entry;
		errno = 0;
		item = readdir(dir);
		if (item == NULL)
		{
			break;
		}
		if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0)
		{
			continue;
		}
		if (fstatat(dfd, item->d_name, &link, AT_SYMLINK_NOFOLLOW) != 0)
		{
			continue;
		}
		if (S_ISLNK(link.st_mode))
		{
			if (fstatat(dfd, item->d_name, &target, 0) != 0)
			{
				target = link;
			}
		}
		else
		{
			target = link;
		}
		entry.name = dd_arena_string(arena, dd_string_cstr(item->d_name));
		if (arena->failed)
		{
			return sys_files_posix_list_refused(dir, error);
		}
		sys_files_posix_entry(dfd, item->d_name, &entry, &link, &target);
		list = (sys_native_entry*)sys_files_push(arena, list, &n, &cap, sizeof entry, &entry);
		if (list == NULL)
		{
			return sys_files_posix_list_refused(dir, error);
		}
	}
	if (errno != 0)
	{
		const int code = errno;
		(void)closedir(dir);
		return sys_files_posix_fail(error, code);
	}
	(void)closedir(dir);
	out->p = list;
	out->len = n;
	return DD_OK;
}

// The POSIX rules: a name is anything but '/' and NUL, and is not "." or "..".
bool sys_native_name_valid(dd_string name)
{
	if (name.len == 0)
	{
		return false;
	}
	if (name.len == 1 && name.p[0] == '.')
	{
		return false;
	}
	if (name.len == 2 && name.p[0] == '.' && name.p[1] == '.')
	{
		return false;
	}
	for (size_t i = 0; i < name.len; ++i)
	{
		if (name.p[i] == '/' || name.p[i] == 0)
		{
			return false;
		}
	}
	return true;
}

dd_status sys_native_canonical(dd_string path, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	sys_posix_path buf;
	char resolved[SYS_POSIX_MAX_PATH];
	size_t len;
	dd_status status = sys_files_posix_path(path, &buf, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (realpath(buf.text, resolved) == NULL)
	{
		const int code = errno;
		if (code == ENOENT || code == ENOTDIR)
		{
			(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The path is not there."));
			return DD_NOT_FOUND;
		}
		return sys_files_posix_fail(error, code);
	}
	len = strlen(resolved);
	if (len + 1 > storage.len)
	{
		(void)dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The storage is too small for the canonical path."));
		return DD_TOO_SMALL;
	}
	memcpy(storage.p, resolved, len);
	storage.p[len] = 0;
	out->p = storage.p;
	out->len = len;
	return DD_OK;
}
