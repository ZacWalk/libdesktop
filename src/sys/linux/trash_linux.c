// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Linux Trash under the freedesktop.org Trash specification 1.0: the mounts decide where a trash can be
// made, the .trashinfo is written before an item moves, and a mount that keeps none - a network's, a Windows drive's
// and memory's - refuses. An item moves by one rename, so a trash is only made on the item's own file system; a folder
// is trashed whole.

#define _GNU_SOURCE 1

#include "sys_posix.h"

#include "../files/files_internal.h"
#include "files_linux.h"
#include "mount_table.h"

#include "libdesktop/sys/path.h"

#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum
{
	// renameat2's RENAME_NOREPLACE, which an older C library's header does not name.
	SYS_TRASH_RENAME_NOREPLACE = 1,
	// The longest name kept in files/: NAME_MAX less ".trashinfo" and a counter, so a name and its info file's both fit.
	SYS_TRASH_STORED_MAX = 235,
	SYS_TRASH_NAME_BUF = SYS_TRASH_STORED_MAX + 32,
	SYS_TRASH_TRIES = 100000,
	// The percent-encoded path an info file records, each byte of which may be written as three, and the info file's
	// text: its header and date around that path.
	SYS_TRASH_ENCODED = 3 * SYS_POSIX_MAX_PATH + 1,
	SYS_TRASH_TEXT = 3 * SYS_POSIX_MAX_PATH + 256
};

// A Trash directory, and the top directory its info files record paths relative to. The home Trash has none, and its
// info files record absolute paths.
typedef struct sys_trash_place
{
	sys_posix_path path;
	sys_posix_path top;
	bool has_top;
} sys_trash_place;

// A directory the user may trash into, or the error that kept it from being one.
typedef struct sys_trash_lookup
{
	sys_posix_path path;
	int error;
} sys_trash_lookup;

// The paths a step works with come from the call's scratch, since a few of them would make a frame too large.
static void* sys_trash_take(dd_arena* scratch, size_t size)
{
	return dd_arena_alloc_uninit(scratch, size, 16);
}

static dd_status sys_trash_refused(dd_error* error, dd_string item, int code, const char* why)
{
	dd_error serr;
	char words[512];
	const dd_status status = sys_posix_fail(&serr, code);
	(void)snprintf(words, sizeof words, "Cannot move %.*s to the Trash: %s", (int)item.len, (const char*)item.p,
	               why != NULL ? why : serr.text);
	(void)dd_fail(error, status, dd_string_cstr(words));
	return status;
}

static dd_string sys_trash_empty(void)
{
	return ld_string_make(NULL, 0);
}

// The folder above an absolute path with no trailing separator; the root is its own.
static dd_string sys_trash_parent(dd_string path)
{
	size_t slash = path.len;
	while (slash > 0 && path.p[slash - 1] != '/')
	{
		--slash;
	}
	if (slash <= 1)
	{
		return dd_string_cstr("/");
	}
	return ld_string_make(path.p, slash - 1);
}

static dd_string sys_trash_leaf(dd_string path)
{
	size_t slash = path.len;
	while (slash > 0 && path.p[slash - 1] != '/')
	{
		--slash;
	}
	return ld_string_make(path.p + slash, path.len - slash);
}

// Joins a folder and a name with one separator between them, into a path the system takes.
static bool sys_trash_join(sys_posix_path* out, dd_string folder, dd_string name)
{
	const bool separator = !(folder.len != 0 && folder.p[folder.len - 1] == '/');
	const size_t total = folder.len + (separator ? 1 : 0) + name.len;
	if (total >= sizeof out->text)
	{
		return false;
	}
	if (folder.len != 0)
	{
		memcpy(out->text, folder.p, folder.len);
	}
	if (separator)
	{
		out->text[folder.len] = '/';
	}
	if (name.len != 0)
	{
		memcpy(out->text + folder.len + (separator ? 1 : 0), name.p, name.len);
	}
	out->text[total] = 0;
	return true;
}

// Copies a path into a NUL-terminated buffer for a system call.
static bool sys_trash_cstr(sys_posix_path* out, dd_string path)
{
	if (path.len >= sizeof out->text)
	{
		return false;
	}
	if (path.len != 0)
	{
		memcpy(out->text, path.p, path.len);
	}
	out->text[path.len] = 0;
	return true;
}

// The environment: $XDG_DATA_HOME as it is set, and the home folder the account database gives where sys has one. The
// strings are copied into arena.
static dd_status sys_trash_env_read(dd_arena* arena, sys_trash_env* env)
{
	const char* xdg = getenv("XDG_DATA_HOME");
	uint8_t home_storage[SYS_POSIX_MAX_PATH];
	dd_string home = {NULL, 0};
	const dd_slice_u8 storage = {home_storage, sizeof home_storage};
	env->xdg_data_home = sys_trash_empty();
	env->home = sys_trash_empty();
	if (xdg != NULL)
	{
		env->xdg_data_home = dd_arena_string(arena, dd_string_cstr(xdg));
	}
	if (sys_folder_path(SYS_FOLDER_HOME, storage, &home, NULL) == DD_OK && home.len > 0 && home.p[0] == '/')
	{
		env->home = dd_arena_string(arena, home);
	}
	env->flatpak = access("/.flatpak-info", F_OK) == 0;
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

// $XDG_DATA_HOME/Trash, except in a Flatpak sandbox, where that variable is the application's own and the desktop's
// Trash is the host's $HOME/.local/share/Trash. A relative $XDG_DATA_HOME is ignored, as the specification says.
static bool sys_trash_home_directory(const sys_trash_env* env, sys_posix_path* out)
{
	if (!env->flatpak && env->xdg_data_home.len != 0 && env->xdg_data_home.p[0] == '/')
	{
		return sys_trash_join(out, env->xdg_data_home, dd_string_cstr("Trash"));
	}
	if (env->home.len == 0)
	{
		return false;
	}
	return sys_trash_join(out, env->home, dd_string_cstr(".local/share/Trash"));
}

// Whether a path is the directory itself or a path within it, by whole components.
static bool sys_trash_within(dd_string path, dd_string directory)
{
	return sys_path_within(path, directory);
}

// Makes a path and each folder above it that is missing, with the mode a trash has: only its owner may look in it.
// Zero on success, else the errno.
static int sys_trash_make_folders(const sys_posix_path* path, dd_arena* scratch)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_posix_path* partial = (sys_posix_path*)sys_trash_take(scratch, sizeof(sys_posix_path));
	const size_t len = strlen(path->text);
	struct stat info;
	int code = partial != NULL ? 0 : ENOMEM;
	for (size_t i = 1; code == 0 && i <= len; ++i)
	{
		if (i < len && path->text[i] != '/')
		{
			continue;
		}
		memcpy(partial->text, path->text, i);
		partial->text[i] = 0;
		if (mkdir(partial->text, 0700) != 0 && errno != EEXIST)
		{
			code = errno;
		}
	}
	dd_arena_restore(scratch, mark);
	if (code != 0)
	{
		return code;
	}
	if (stat(path->text, &info) != 0)
	{
		return errno;
	}
	return S_ISDIR(info.st_mode) ? 0 : ENOTDIR;
}

// Makes a trash's files/ and info/ folders. Zero on success, else the errno.
static int sys_trash_layout(const sys_posix_path* trash, dd_arena* scratch)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_posix_path* child = (sys_posix_path*)sys_trash_take(scratch, sizeof(sys_posix_path));
	int code = child != NULL ? 0 : ENOMEM;
	if (code == 0 && !sys_trash_join(child, dd_string_cstr(trash->text), dd_string_cstr("files")))
	{
		code = ENAMETOOLONG;
	}
	if (code == 0)
	{
		code = sys_trash_make_folders(child, scratch);
	}
	if (code == 0 && !sys_trash_join(child, dd_string_cstr(trash->text), dd_string_cstr("info")))
	{
		code = ENAMETOOLONG;
	}
	if (code == 0)
	{
		code = sys_trash_make_folders(child, scratch);
	}
	dd_arena_restore(scratch, mark);
	return code;
}

// Zero when the folder above path may be written to and entered, else the errno.
static int sys_trash_parent_writable(dd_string path, dd_arena* scratch)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_posix_path* parent = (sys_posix_path*)sys_trash_take(scratch, sizeof(sys_posix_path));
	int code = 0;
	if (parent == NULL)
	{
		code = ENOMEM;
	}
	else if (!sys_trash_cstr(parent, sys_trash_parent(path)))
	{
		code = ENAMETOOLONG;
	}
	else if (access(parent->text, W_OK | X_OK) != 0)
	{
		code = errno;
	}
	dd_arena_restore(scratch, mark);
	return code;
}

// A directory of the user's, made if it is missing: someone else's, or a link to one, is not a place to put what the
// user deleted. Without create it says whether the directory could be used or made.
static void sys_trash_own(const sys_posix_path* path, bool create, dd_arena* scratch, sys_trash_lookup* out)
{
	struct stat info;
	out->error = 0;
	out->path = *path;
	if (lstat(path->text, &info) != 0)
	{
		if (errno != ENOENT)
		{
			out->error = errno;
			return;
		}
		if (!create)
		{
			out->error = sys_trash_parent_writable(dd_string_cstr(path->text), scratch);
			return;
		}
		if (mkdir(path->text, 0700) != 0 && errno != EEXIST)
		{
			out->error = errno;
			return;
		}
		if (lstat(path->text, &info) != 0)
		{
			out->error = errno;
			return;
		}
	}
	if (!S_ISDIR(info.st_mode))
	{
		out->error = ENOTDIR;
		return;
	}
	if (info.st_uid != getuid())
	{
		out->error = EACCES;
		return;
	}
	if (!create && access(path->text, W_OK | X_OK) != 0)
	{
		out->error = errno;
	}
}

// The user's trash at a top directory: $top/.Trash/$uid where an administrator made $top/.Trash with the sticky bit and
// no symbolic link, else $top/.Trash-$uid.
static void sys_trash_top_trash(dd_string top, bool create, dd_arena* scratch, sys_trash_lookup* out)
{
	const uint32_t uid = (uint32_t)getuid();
	const dd_string prefix = top.len == 1 && top.p[0] == '/' ? sys_trash_empty() : top;
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_posix_path* shared = (sys_posix_path*)sys_trash_take(scratch, sizeof(sys_posix_path));
	sys_posix_path* own = (sys_posix_path*)sys_trash_take(scratch, sizeof(sys_posix_path));
	struct stat info;
	char name[64];
	bool done = false;
	if (shared == NULL || own == NULL)
	{
		out->error = ENOMEM;
		done = true;
	}
	else if (!sys_trash_join(shared, prefix, dd_string_cstr(".Trash")))
	{
		out->error = ENAMETOOLONG;
		done = true;
	}
	if (!done && lstat(shared->text, &info) == 0 && S_ISDIR(info.st_mode) && (info.st_mode & S_ISVTX) != 0)
	{
		(void)snprintf(name, sizeof name, "%" PRIu32, uid);
		if (sys_trash_join(own, dd_string_cstr(shared->text), dd_string_cstr(name)))
		{
			sys_trash_own(own, create, scratch, out);
			done = out->error == 0;
		}
	}
	if (!done)
	{
		(void)snprintf(name, sizeof name, ".Trash-%" PRIu32, uid);
		if (!sys_trash_join(own, prefix, dd_string_cstr(name)))
		{
			out->error = ENAMETOOLONG;
		}
		else
		{
			sys_trash_own(own, create, scratch, out);
		}
	}
	dd_arena_restore(scratch, mark);
}

// The top directory of a directory: its mount point, or inside that mount the boundary of a file system the table does
// not list, as a Btrfs subvolume has. Writes the top into out; false when it does not fit.
static bool sys_trash_top_of(sys_mounts mounts, dd_string directory, dd_arena* scratch, sys_posix_path* out)
{
	const sys_mount* mount = sys_mounts_find(mounts, directory);
	const dd_string mount_point = mount != NULL ? mount->mount_point : dd_string_cstr("/");
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_posix_path* copy = (sys_posix_path*)sys_trash_take(scratch, sizeof(sys_posix_path));
	struct stat info;
	dd_string current = directory;
	if (copy == NULL || !sys_trash_cstr(copy, directory))
	{
		dd_arena_restore(scratch, mark);
		return false;
	}
	if (stat(copy->text, &info) != 0)
	{
		dd_arena_restore(scratch, mark);
		return sys_trash_cstr(out, mount_point);
	}
	while (!dd_string_eq(current, mount_point) && !(current.len == 1 && current.p[0] == '/'))
	{
		const dd_string above = sys_trash_parent(current);
		struct stat above_info;
		if (!sys_trash_cstr(copy, above) || stat(copy->text, &above_info) != 0 || above_info.st_dev != info.st_dev)
		{
			break;
		}
		current = above;
	}
	dd_arena_restore(scratch, mark);
	return sys_trash_cstr(out, current);
}

// An item already in a trash is deleted, not trashed again into a trash that would then hold its own contents.
static bool sys_trash_in_trash(dd_string item, const sys_posix_path* home, bool has_home, dd_string top)
{
	char own[SYS_POSIX_MAX_PATH];
	const dd_string prefix = top.len == 1 && top.p[0] == '/' ? sys_trash_empty() : top;
	const uint32_t uid = (uint32_t)getuid();
	if (has_home && sys_trash_within(item, dd_string_cstr(home->text)))
	{
		return true;
	}
	(void)snprintf(own, sizeof own, "%.*s/.Trash-%" PRIu32, (int)prefix.len, (const char*)prefix.p, uid);
	if (sys_trash_within(item, dd_string_cstr(own)))
	{
		return true;
	}
	(void)snprintf(own, sizeof own, "%.*s/.Trash/%" PRIu32, (int)prefix.len, (const char*)prefix.p, uid);
	return sys_trash_within(item, dd_string_cstr(own));
}

// Why a mount keeps no Trash, in words the user can read, or false where it can have one.
static bool sys_trash_no_reason(const sys_mount* mount, char* out, size_t cap)
{
	if (sys_mount_is_network(mount))
	{
		(void)snprintf(out, cap, "it is on a network file system");
		return true;
	}
	if (sys_mount_is_windows_drive(mount))
	{
		(void)snprintf(out, cap, "it is on a Windows drive");
		return true;
	}
	if (sys_mount_is_virtual(mount))
	{
		(void)snprintf(out, cap, "it is on a %.*s file system, which keeps no Trash", (int)mount->fs_type.len,
		               (const char*)mount->fs_type.p);
		return true;
	}
	return false;
}

// The name an item takes on its attempt'th try, written into out (NUL-terminated); its length, or zero where it does not
// fit. The counter goes before the extension, as GLib's does, so a trashed photo is still a .jpg to the desktop's Trash.
// A name too long is cut on a character boundary to leave room for its info file's name, and then takes the counter at
// its end: the counter also parts names that truncate alike.
static size_t sys_trash_stored(dd_string name, uint32_t attempt, char* out, size_t cap)
{
	char counter[16];
	size_t split = name.len;
	size_t n = 0;
	size_t counter_len;
	if (name.len > SYS_TRASH_STORED_MAX)
	{
		size_t cut = SYS_TRASH_STORED_MAX;
		while (cut > 0 && (name.p[cut] & 0xC0) == 0x80)
		{
			--cut;
		}
		name = ld_string_make(name.p, cut);
		split = cut;
	}
	else if (attempt != 1)
	{
		size_t dot = name.len;
		while (dot > 0 && name.p[dot - 1] != '.')
		{
			--dot;
		}
		split = dot == 0 || dot == 1 ? name.len : dot - 1;
	}
	if (attempt == 1)
	{
		if (name.len + 1 > cap)
		{
			return 0;
		}
		memcpy(out, name.p, name.len);
		out[name.len] = 0;
		return name.len;
	}
	(void)snprintf(counter, sizeof counter, ".%" PRIu32, attempt);
	counter_len = strlen(counter);
	if (split + counter_len + (name.len - split) + 1 > cap)
	{
		return 0;
	}
	if (split != 0)
	{
		memcpy(out, name.p, split);
	}
	memcpy(out + split, counter, counter_len);
	n = split + counter_len;
	if (name.len - split != 0)
	{
		memcpy(out + n, name.p + split, name.len - split);
	}
	n += name.len - split;
	out[n] = 0;
	return n;
}

// The percent-encoded form of a path as the trash records it: every byte outside the unreserved marks, and the
// letters and digits, is written as %XX. Writes it NUL-terminated; its length.
static size_t sys_trash_encode(dd_string path, char* out, size_t cap)
{
	static const char digits[] = "0123456789ABCDEF";
	size_t n = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		const uint8_t c = path.p[i];
		const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		                   (c != 0 && strchr("-_.!~*'()/", (int)c) != NULL);
		if (plain)
		{
			if (n + 2 > cap)
			{
				break;
			}
			out[n++] = (char)c;
		}
		else
		{
			if (n + 4 > cap)
			{
				break;
			}
			out[n++] = '%';
			out[n++] = digits[c >> 4];
			out[n++] = digits[c & 0x0F];
		}
	}
	if (n < cap)
	{
		out[n] = 0;
	}
	return n;
}

// The .trashinfo text: its header, the path recorded, and the deletion time in local time. The encoded path is made in
// scratch; zero when scratch refuses it.
static size_t sys_trash_info(dd_string recorded, dd_arena* scratch, char* out, size_t cap)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	char* encoded = (char*)sys_trash_take(scratch, SYS_TRASH_ENCODED);
	char date[64];
	const time_t now = time(NULL);
	struct tm local;
	int n;
	if (encoded == NULL)
	{
		dd_arena_restore(scratch, mark);
		return 0;
	}
	if (localtime_r(&now, &local) == NULL)
	{
		(void)gmtime_r(&now, &local);
	}
	(void)sys_trash_encode(recorded, encoded, SYS_TRASH_ENCODED);
	(void)snprintf(date, sizeof date, "%04d-%02d-%02dT%02d:%02d:%02d", local.tm_year + 1900, local.tm_mon + 1,
	               local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
	n = snprintf(out, cap, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", encoded, date);
	dd_arena_restore(scratch, mark);
	if (n < 0)
	{
		return 0;
	}
	return (size_t)n < cap ? (size_t)n : cap - 1;
}

static bool sys_trash_write_all(int fd, const char* text, size_t len)
{
	size_t done = 0;
	while (done < len)
	{
		const ssize_t written = write(fd, text + done, len - done);
		if (written < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			return false;
		}
		if (written == 0)
		{
			errno = EIO;
			return false;
		}
		done += (size_t)written;
	}
	return true;
}

// Creates an info file exclusively, so two processes trashing one name get two names. Zero on success, else the errno,
// and the file is removed again.
static int sys_trash_create_info(const char* path, const char* text, size_t len)
{
	const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	int error = 0;
	if (fd < 0)
	{
		return errno;
	}
	if (!sys_trash_write_all(fd, text, len))
	{
		error = errno;
	}
	// A file system with no fsync has nothing to wait for.
	else if (fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS)
	{
		error = errno;
	}
	if (close(fd) != 0 && error == 0)
	{
		error = errno;
	}
	if (error != 0)
	{
		(void)unlink(path);
	}
	return error;
}

// What a move into a trash works with, from scratch: the trash's two folders, the names an attempt takes, and the info
// file's text.
typedef struct sys_trash_move_work
{
	sys_posix_path files;
	sys_posix_path info_dir;
	sys_posix_path moved_to;
	sys_posix_path info_path;
	char info_text[SYS_TRASH_TEXT];
} sys_trash_move_work;

// One attempt at a name in the trash: DD_OK when the item moved, DD_EXISTS when the name is taken and the next one is to be
// tried, else the refusal.
static dd_status sys_trash_attempt(const sys_posix_path* item, dd_string name, uint32_t attempt, size_t info_len,
                                   sys_trash_move_work* w, dd_error* error)
{
	const dd_string text_item = dd_string_cstr(item->text);
	char stored[SYS_TRASH_NAME_BUF];
	char stored_info[SYS_TRASH_NAME_BUF + 16];
	struct stat existing;
	const size_t stored_len = sys_trash_stored(name, attempt, stored, sizeof stored);
	int code;
	if (stored_len == 0)
	{
		return sys_trash_refused(error, text_item, ENAMETOOLONG, NULL);
	}
	(void)snprintf(stored_info, sizeof stored_info, "%s.trashinfo", stored);
	if (!sys_trash_join(&w->moved_to, dd_string_cstr(w->files.text), dd_string_cstr(stored)) ||
	    !sys_trash_join(&w->info_path, dd_string_cstr(w->info_dir.text), dd_string_cstr(stored_info)))
	{
		return sys_trash_refused(error, text_item, ENAMETOOLONG, NULL);
	}
	// An entry in files/ that no info file names is not ours to replace.
	if (lstat(w->moved_to.text, &existing) == 0)
	{
		return DD_EXISTS;
	}
	if (errno != ENOENT)
	{
		return sys_trash_refused(error, text_item, errno, NULL);
	}
	code = sys_trash_create_info(w->info_path.text, w->info_text, info_len);
	if (code == EEXIST)
	{
		return DD_EXISTS;
	}
	if (code != 0)
	{
		return sys_trash_refused(error, text_item, code, NULL);
	}
	// A replacing rename could discard an entry added after the check above.
	if (renameat2(AT_FDCWD, item->text, AT_FDCWD, w->moved_to.text, SYS_TRASH_RENAME_NOREPLACE) == 0)
	{
		return DD_OK;
	}
	code = errno;
	(void)unlink(w->info_path.text);
	if (code == EEXIST || code == ENOTEMPTY)
	{
		return DD_EXISTS;
	}
	return sys_trash_refused(error, text_item, code, NULL);
}

// Moves an item into a trash: its info file is claimed first under a name nothing in the trash holds, and removed again
// if the rename fails.
static dd_status sys_trash_move_into(const sys_trash_place* place, const sys_posix_path* item, dd_arena* scratch,
                                     dd_error* error)
{
	const dd_string text_item = dd_string_cstr(item->text);
	const dd_string top = place->has_top ? dd_string_cstr(place->top.text) : sys_trash_empty();
	const dd_string name = sys_trash_leaf(text_item);
	const bool relative = top.len != 0 && text_item.len > top.len && sys_trash_within(text_item, top);
	sys_trash_move_work* w = (sys_trash_move_work*)sys_trash_take(scratch, sizeof(sys_trash_move_work));
	dd_string recorded = text_item;
	size_t info_len;
	int code;
	dd_status status = DD_EXISTS;
	if (w == NULL)
	{
		return sys_trash_refused(error, text_item, ENOMEM, NULL);
	}
	if (relative)
	{
		const size_t skip = top.len == 1 ? 1 : top.len + 1;
		recorded = ld_string_make(text_item.p + skip, text_item.len - skip);
	}
	code = sys_trash_layout(&place->path, scratch);
	if (code != 0)
	{
		return sys_trash_refused(error, text_item, code, NULL);
	}
	if (!sys_trash_join(&w->files, dd_string_cstr(place->path.text), dd_string_cstr("files")) ||
	    !sys_trash_join(&w->info_dir, dd_string_cstr(place->path.text), dd_string_cstr("info")))
	{
		return sys_trash_refused(error, text_item, ENAMETOOLONG, NULL);
	}
	info_len = sys_trash_info(recorded, scratch, w->info_text, sizeof w->info_text);
	if (info_len == 0)
	{
		return sys_trash_refused(error, text_item, ENOMEM, NULL);
	}
	for (uint32_t attempt = 1; status == DD_EXISTS && attempt <= SYS_TRASH_TRIES; ++attempt)
	{
		status = sys_trash_attempt(item, name, attempt, info_len, w, error);
	}
	if (status == DD_EXISTS)
	{
		return sys_trash_refused(error, text_item, EEXIST, "no free name was found in the Trash");
	}
	return status;
}

// What choosing a Trash works with, from scratch: the item's top directory, and the home Trash, resolved, and its top.
typedef struct sys_trash_choose_work
{
	sys_posix_path top;
	sys_posix_path home;
	sys_posix_path resolved;
	sys_posix_path resolved_top;
} sys_trash_choose_work;

// Chooses the Trash an item in folder goes to: the home Trash when it is on the item's file system, else the top
// directory's own. A mount that keeps no Trash refuses, with its reason in why. Zero on success, else the errno.
static int sys_trash_choose(sys_mounts mounts, const sys_trash_env* env, dd_string folder, dd_arena* scratch,
                            sys_trash_place* place, char* why, size_t why_cap)
{
	sys_trash_choose_work* w = (sys_trash_choose_work*)sys_trash_take(scratch, sizeof(sys_trash_choose_work));
	sys_trash_lookup* lookup = (sys_trash_lookup*)sys_trash_take(scratch, sizeof(sys_trash_lookup));
	bool has_home;
	const sys_mount* mount;
	if (w == NULL || lookup == NULL)
	{
		return ENOMEM;
	}
	has_home = sys_trash_home_directory(env, &w->home);
	if (!sys_trash_top_of(mounts, folder, scratch, &w->top))
	{
		return ENAMETOOLONG;
	}
	// The home Trash serves the file system it is on, so it is made even when this item is elsewhere: that is how the
	// file system is known.
	if (has_home && sys_trash_layout(&w->home, scratch) == 0)
	{
		if (realpath(w->home.text, w->resolved.text) != NULL &&
		    sys_trash_top_of(mounts, dd_string_cstr(w->resolved.text), scratch, &w->resolved_top) &&
		    dd_string_eq(dd_string_cstr(w->resolved_top.text), dd_string_cstr(w->top.text)))
		{
			place->path = w->resolved;
			place->has_top = false;
			return 0;
		}
	}
	mount = sys_mounts_find(mounts, dd_string_cstr(w->top.text));
	if (mount != NULL && sys_trash_no_reason(mount, why, why_cap))
	{
		return ENOTSUP;
	}
	sys_trash_top_trash(dd_string_cstr(w->top.text), true, scratch, lookup);
	if (lookup->error != 0)
	{
		return lookup->error;
	}
	place->path = lookup->path;
	place->top = w->top;
	place->has_top = true;
	return 0;
}

// What moving one item works with, from scratch: the item and its folder as the system takes them, the folder resolved,
// the item in it, and the Trash it goes to.
typedef struct sys_trash_item_work
{
	sys_posix_path item_c;
	sys_posix_path directory_c;
	sys_posix_path resolved;
	sys_posix_path item;
	sys_trash_place place;
	char why[256];
} sys_trash_item_work;

// Moves one item into the Trash it belongs to. The item's folder is resolved, not the item, so a symbolic link is moved
// and never what it points to.
static dd_status sys_trash_item(const sys_trash_env* env, sys_mounts mounts, dd_string path, dd_arena* scratch,
                                dd_error* error)
{
	sys_trash_item_work* w = (sys_trash_item_work*)sys_trash_take(scratch, sizeof(sys_trash_item_work));
	dd_string p = path;
	dd_string name;
	dd_string directory;
	struct stat entry;
	bool has_slash = false;
	size_t slash = 0;
	int code;
	if (w == NULL)
	{
		return sys_trash_refused(error, path, ENOMEM, NULL);
	}
	while (p.len > 1 && p.p[p.len - 1] == '/')
	{
		p.len--;
	}
	for (size_t i = p.len; i > 0 && !has_slash; --i)
	{
		if (p.p[i - 1] == '/')
		{
			has_slash = true;
			slash = i - 1;
		}
	}
	if (!has_slash)
	{
		name = p;
		directory = dd_string_cstr(".");
	}
	else
	{
		name = ld_string_make(p.p + slash + 1, p.len - slash - 1);
		directory = slash == 0 ? dd_string_cstr("/") : ld_string_make(p.p, slash);
	}
	if (name.len == 0 || (name.len == 1 && name.p[0] == '.') || (name.len == 2 && name.p[0] == '.' && name.p[1] == '.'))
	{
		return sys_trash_refused(error, path, EINVAL, NULL);
	}
	if (!sys_trash_cstr(&w->item_c, path))
	{
		return sys_trash_refused(error, path, ENAMETOOLONG, NULL);
	}
	if (lstat(w->item_c.text, &entry) != 0)
	{
		return sys_trash_refused(error, path, errno, NULL);
	}
	if (!sys_trash_cstr(&w->directory_c, directory))
	{
		return sys_trash_refused(error, path, ENAMETOOLONG, NULL);
	}
	if (realpath(w->directory_c.text, w->resolved.text) == NULL)
	{
		return sys_trash_refused(error, path, errno, NULL);
	}
	// Checked before anything is made, since a rename that is bound to fail would only leave a trash behind.
	if (access(w->resolved.text, W_OK | X_OK) != 0)
	{
		return sys_trash_refused(error, path, errno, NULL);
	}
	code = sys_trash_choose(mounts, env, dd_string_cstr(w->resolved.text), scratch, &w->place, w->why, sizeof w->why);
	if (code != 0)
	{
		return sys_trash_refused(error, path, code, code == ENOTSUP ? w->why : NULL);
	}
	if (!sys_trash_join(&w->item, dd_string_cstr(w->resolved.text), name))
	{
		return sys_trash_refused(error, path, ENAMETOOLONG, NULL);
	}
	if (sys_trash_within(dd_string_cstr(w->item.text), dd_string_cstr(w->place.path.text)))
	{
		return sys_trash_refused(error, path, EPERM, "it is in a Trash already");
	}
	return sys_trash_move_into(&w->place, &w->item, scratch, error);
}

dd_string sys_native_trash_name(void)
{
	return dd_string_cstr("Trash");
}

// Whether a mount the item is on may keep a Trash, past the home Trash's own mount and a trash the item is in already.
static bool sys_trash_can_on(sys_mounts mounts, const sys_trash_env* env, dd_string item, const sys_mount* mount,
                             dd_arena* scratch)
{
	sys_posix_path* home = (sys_posix_path*)sys_trash_take(scratch, sizeof(sys_posix_path));
	sys_trash_lookup* lookup = (sys_trash_lookup*)sys_trash_take(scratch, sizeof(sys_trash_lookup));
	char reason[256];
	bool has_home;
	const sys_mount* home_mount;
	if (home == NULL || lookup == NULL)
	{
		return false;
	}
	has_home = sys_trash_home_directory(env, home);
	home_mount = has_home ? sys_mounts_find(mounts, dd_string_cstr(home->text)) : NULL;
	if (sys_trash_in_trash(item, home, has_home, mount->mount_point))
	{
		return false;
	}
	// The home trash serves its own mount, whatever kind that is.
	if (home_mount != NULL && dd_string_eq(home_mount->mount_point, mount->mount_point))
	{
		return true;
	}
	if (sys_trash_no_reason(mount, reason, sizeof reason))
	{
		return false;
	}
	sys_trash_top_trash(mount->mount_point, false, scratch, lookup);
	return lookup->error == 0;
}

bool sys_trash_can_in(sys_mounts mounts, const sys_trash_env* env, dd_string path, dd_arena* scratch)
{
	dd_arena_mark mark;
	dd_string item = {NULL, 0};
	bool can = false;
	if (scratch == NULL)
	{
		return false;
	}
	mark = dd_arena_save(scratch);
	if (sys_path_lexical(path, scratch, &item) && item.len != 0 && !(item.len == 1 && item.p[0] == '/'))
	{
		const sys_mount* mount = sys_mounts_find(mounts, sys_trash_parent(item));
		can = mount != NULL && sys_trash_can_on(mounts, env, item, mount, scratch);
	}
	dd_arena_restore(scratch, mark);
	return can;
}

bool sys_native_trash_can(dd_string path, dd_arena* scratch)
{
	dd_arena_mark mark;
	sys_mounts mounts = {NULL, 0};
	sys_trash_env env;
	bool can = false;
	if (scratch == NULL)
	{
		return false;
	}
	mark = dd_arena_save(scratch);
	if (sys_mounts_read(scratch, &mounts, NULL) == DD_OK && sys_trash_env_read(scratch, &env) == DD_OK)
	{
		can = sys_trash_can_in(mounts, &env, path, scratch);
	}
	dd_arena_restore(scratch, mark);
	return can;
}

dd_status sys_native_trash_move(dd_string path, dd_arena* scratch, dd_error* error)
{
	dd_arena_mark mark;
	sys_mounts mounts = {NULL, 0};
	sys_trash_env env;
	dd_status status;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = sys_mounts_read(scratch, &mounts, error);
	if (status == DD_OK)
	{
		status = sys_trash_env_read(scratch, &env);
		if (status != DD_OK)
		{
			(void)sys_files_no_memory(error);
		}
	}
	if (status == DD_OK)
	{
		status = sys_trash_item(&env, mounts, path, scratch, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}
