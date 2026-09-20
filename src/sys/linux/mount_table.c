// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the mount table as /proc/self/mountinfo gives it, the mount a path is on, and what a mount is. The file is
// read in chunks into the caller's arena and parsed field by field; the lists of file system types are the ones the C++
// layer names, so the drives, the storage and the Trash agree.

#define _GNU_SOURCE 1

#include "sys_posix.h"

#include "../files/files_internal.h"
#include "mount_table.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

enum
{
	SYS_MOUNTINFO_CHUNK = 64 * 1024,
	SYS_MOUNTINFO_MAX = 16 * 1024 * 1024
};

// The file system types of a network: a mount of one may wait on a server. FUSE types are named after their program
// with a "fuse." prefix, which is removed before the list is read.
static const char* const sys_mount_network_types[] = {
	"afs",    "autofs",        "beegfs",  "blobfuse2", "ceph", "ceph-fuse", "cifs",   "coda",       "curlftpfs",
	"davfs",  "davfs2",        "gcsfuse", "gfs",       "gfs2", "glusterfs", "goofys", "gvfsd-fuse", "juicefs",
	"lustre", "mountpoint-s3", "ncp",     "ncpfs",     "nfs",  "nfs4",      "ocfs2",  "orangefs",   "ossfs",
	"panfs",  "pvfs2",         "rclone",  "s3fs",      "smb",  "smb3",      "smbfs",  "smbnetfs",   "sshfs",
};

// The file systems of the kernel and of memory: nothing on them outlasts a boot.
static const char* const sys_mount_virtual_types[] = {
	"binfmt_misc", "bpf",        "cgroup",     "cgroup2",   "configfs", "cpuset", "debugfs", "devpts", "devtmpfs",
	"efivarfs",    "fusectl",    "hugetlbfs",  "mqueue",    "nfsd",     "nsfs",   "proc",    "pstore", "ramfs",
	"rootfs",      "rpc_pipefs", "securityfs", "selinuxfs", "sysfs",    "tmpfs",  "tracefs",
};

static dd_status sys_mounts_errno(dd_error* error, int code)
{
	return sys_posix_fail(error, code);
}

// Whether text is exactly one of the names in the list.
static bool sys_mount_listed(dd_string text, const char* const* names, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		const size_t n = strlen(names[i]);
		if (text.len == n && memcmp(text.p, names[i], n) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool sys_mount_starts(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && (n == 0 || memcmp(text.p, prefix, n) == 0);
}

static bool sys_mount_contains(dd_string text, const char* needle)
{
	const size_t n = strlen(needle);
	for (size_t at = 0; at + n <= text.len; ++at)
	{
		if (memcmp(text.p + at, needle, n) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool sys_mount_letter(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

// Reads /proc/self/mountinfo whole into the arena, growing the buffer in place while it is the newest allocation.
static dd_status sys_mounts_read_text(dd_arena* arena, dd_string* text, dd_error* error)
{
	const int fd = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
	uint8_t* buffer = NULL;
	size_t used = 0, cap = 0;
	if (fd < 0)
	{
		return sys_mounts_errno(error, errno);
	}
	for (;;)
	{
		ssize_t got;
		uint8_t extra;
		const bool full = used == SYS_MOUNTINFO_MAX;
		if (used == cap && !full)
		{
			const size_t next = cap == 0 ? (size_t)SYS_MOUNTINFO_CHUNK : cap * 2;
			buffer = (uint8_t*)dd_arena_grow(arena, buffer, cap, next, 1);
			if (buffer == NULL)
			{
				close(fd);
				(void)dd_fail(error, DD_NO_MEMORY,
				              dd_string_cstr("The mount table could not be read: memory is short."));
				return DD_NO_MEMORY;
			}
			cap = next;
		}
		got = read(fd, full ? &extra : buffer + used, full ? 1 : cap - used);
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		if (got < 0)
		{
			const int code = errno;
			close(fd);
			return sys_mounts_errno(error, code);
		}
		if (got == 0)
		{
			break;
		}
		if (full)
		{
			close(fd);
			return dd_fail(error, DD_LIMIT, dd_string_cstr("The mount table exceeds the read limit."));
		}
		used += (size_t)got;
	}
	close(fd);
	*text = ld_string_make(buffer, used);
	return DD_OK;
}

// Copies a mountinfo field into the arena with its octal escapes decoded: the kernel writes a space, tab, newline and
// backslash as \040, \011, \012 and \134. What is not the three digits of a byte stays as written.
static dd_string sys_mounts_unescape(dd_arena* arena, dd_string field, bool* failed)
{
	uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(arena, field.len + 1, 1);
	size_t n = 0;
	if (out == NULL)
	{
		*failed = true;
		return ld_string_make(NULL, 0);
	}
	for (size_t i = 0; i < field.len; ++i)
	{
		if (field.p[i] == '\\' && i + 3 < field.len && field.p[i + 1] >= '0' && field.p[i + 1] <= '3' &&
		    field.p[i + 2] >= '0' && field.p[i + 2] <= '7' && field.p[i + 3] >= '0' && field.p[i + 3] <= '7')
		{
			out[n++] = (uint8_t)(((field.p[i + 1] - '0') << 6) | ((field.p[i + 2] - '0') << 3) |
			                     (field.p[i + 3] - '0'));
			i += 3;
		}
		else
		{
			out[n++] = field.p[i];
		}
	}
	out[n] = 0;
	return ld_string_make(out, n);
}

// Splits a line at its spaces: an empty field between two spaces is kept, and the last field runs to the end of the
// line. Writes the fields into the arena.
static bool sys_mounts_split(dd_arena* arena, dd_string line, dd_string** out, size_t* count)
{
	dd_string* fields = NULL;
	size_t n = 0, cap = 0, start = 0;
	for (;;)
	{
		size_t end = start;
		dd_string field;
		while (end < line.len && line.p[end] != ' ')
		{
			++end;
		}
		field = ld_string_make(line.p + start, end - start);
		fields = (dd_string*)sys_files_push(arena, fields, &n, &cap, sizeof field, &field);
		if (fields == NULL)
		{
			return false;
		}
		if (end == line.len)
		{
			break;
		}
		start = end + 1;
	}
	*out = fields;
	*count = n;
	return true;
}

// The number at the start of text, which must begin with a digit; a number too large for 32 bits is refused. Text after
// the digits is ignored.
static bool sys_mounts_number(dd_string text, uint32_t* out)
{
	uint64_t value = 0;
	size_t i = 0;
	if (text.len == 0 || text.p[0] < '0' || text.p[0] > '9')
	{
		return false;
	}
	for (; i < text.len && text.p[i] >= '0' && text.p[i] <= '9'; ++i)
	{
		value = value * 10 + (uint64_t)(text.p[i] - '0');
		if (value > UINT32_MAX)
		{
			return false;
		}
	}
	*out = (uint32_t)value;
	return true;
}

// Parses one line: "id parent major:minor root mount-point options [optional fields] - fs-type source super-options".
// Writes out and sets *parsed when the line is a mount; a line that is not one is skipped.
static dd_status sys_mounts_line(dd_arena* arena, dd_string line, sys_mount* out, bool* parsed)
{
	dd_string* fields = NULL;
	size_t count = 0, separator = 6;
	dd_string device;
	size_t colon;
	bool failed = false;
	*parsed = false;
	if (!sys_mounts_split(arena, line, &fields, &count))
	{
		return DD_NO_MEMORY;
	}
	while (separator < count && !(fields[separator].len == 1 && fields[separator].p[0] == '-'))
	{
		++separator;
	}
	if (separator + 2 >= count)
	{
		return DD_OK;
	}
	device = fields[2];
	for (colon = 0; colon < device.len && device.p[colon] != ':'; ++colon)
	{
	}
	if (colon == device.len)
	{
		return DD_OK;
	}
	if (!sys_mounts_number(ld_string_make(device.p, colon), &out->major) ||
	    !sys_mounts_number(ld_string_make(device.p + colon + 1, device.len - colon - 1), &out->minor))
	{
		return DD_OK;
	}
	out->root = sys_mounts_unescape(arena, fields[3], &failed);
	out->mount_point = sys_mounts_unescape(arena, fields[4], &failed);
	if (failed)
	{
		return DD_NO_MEMORY;
	}
	if (out->mount_point.len == 0 || out->mount_point.p[0] != '/')
	{
		return DD_OK;
	}
	out->fs_type = dd_arena_string(arena, fields[separator + 1]);
	out->source = sys_mounts_unescape(arena, fields[separator + 2], &failed);
	if (failed || arena->failed)
	{
		return DD_NO_MEMORY;
	}
	{
		const bool super = separator + 3 < count;
		const size_t len = fields[5].len + (super ? 1 + fields[separator + 3].len : 0);
		uint8_t* p = (uint8_t*)dd_arena_alloc_uninit(arena, len + 1, 1);
		if (p == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (fields[5].len != 0)
		{
			memcpy(p, fields[5].p, fields[5].len);
		}
		if (super)
		{
			p[fields[5].len] = ',';
			if (fields[separator + 3].len != 0)
			{
				memcpy(p + fields[5].len + 1, fields[separator + 3].p, fields[separator + 3].len);
			}
		}
		p[len] = 0;
		out->options = ld_string_make(p, len);
	}
	*parsed = true;
	return DD_OK;
}

dd_status sys_mounts_parse(dd_string text, dd_arena* arena, sys_mounts* out)
{
	sys_mount* mounts = NULL;
	size_t n = 0, cap = 0, start = 0;
	out->p = NULL;
	out->len = 0;
	while (start < text.len)
	{
		size_t end = start;
		sys_mount mount;
		bool parsed = false;
		dd_status status;
		while (end < text.len && text.p[end] != '\n')
		{
			++end;
		}
		memset(&mount, 0, sizeof mount);
		status = sys_mounts_line(arena, ld_string_make(text.p + start, end - start), &mount, &parsed);
		if (status != DD_OK)
		{
			return status;
		}
		if (parsed)
		{
			mounts = (sys_mount*)sys_files_push(arena, mounts, &n, &cap, sizeof mount, &mount);
			if (mounts == NULL)
			{
				return DD_NO_MEMORY;
			}
		}
		start = end + 1;
	}
	out->p = mounts;
	out->len = n;
	return DD_OK;
}

dd_status sys_mounts_read(dd_arena* arena, sys_mounts* out, dd_error* error)
{
	dd_string text = {NULL, 0};
	const dd_status status = sys_mounts_read_text(arena, &text, error);
	out->p = NULL;
	out->len = 0;
	if (status != DD_OK)
	{
		return status;
	}
	return sys_mounts_parse(text, arena, out);
}

const sys_mount* sys_mounts_find(sys_mounts mounts, dd_string path)
{
	const sys_mount* result = NULL;
	for (size_t i = 0; i < mounts.len; ++i)
	{
		if (!sys_path_within(path, mounts.p[i].mount_point))
		{
			continue;
		}
		if (result == NULL || mounts.p[i].mount_point.len >= result->mount_point.len)
		{
			result = &mounts.p[i];
		}
	}
	return result;
}

bool sys_path_within(dd_string path, dd_string directory)
{
	if (path.len < directory.len)
	{
		return false;
	}
	if (directory.len != 0 && memcmp(path.p, directory.p, directory.len) != 0)
	{
		return false;
	}
	return path.len == directory.len || (directory.len != 0 && directory.p[directory.len - 1] == '/') ||
	       path.p[directory.len] == '/';
}

bool sys_path_lexical(dd_string path, dd_arena* arena, dd_string* out)
{
	dd_string base = path;
	uint8_t* buf;
	size_t w = 0, i = 0;
	*out = ld_string_make(NULL, 0);
	if (path.len == 0)
	{
		return true;
	}
	if (path.p[0] != '/')
	{
		sys_posix_path cwd;
		uint8_t* joined;
		size_t cwd_len, total;
		if (getcwd(cwd.text, sizeof cwd.text) == NULL)
		{
			return false;
		}
		cwd_len = strlen(cwd.text);
		if (!dd_add_size(cwd_len, 1 + path.len, &total))
		{
			return false;
		}
		joined = (uint8_t*)dd_arena_alloc_uninit(arena, total + 1, 1);
		if (joined == NULL)
		{
			return false;
		}
		memcpy(joined, cwd.text, cwd_len);
		joined[cwd_len] = '/';
		memcpy(joined + cwd_len + 1, path.p, path.len);
		base = ld_string_make(joined, total);
	}
	buf = (uint8_t*)dd_arena_alloc_uninit(arena, base.len + 2, 1);
	if (buf == NULL)
	{
		return false;
	}
	while (i < base.len)
	{
		size_t start;
		while (i < base.len && base.p[i] == '/')
		{
			++i;
		}
		start = i;
		while (i < base.len && base.p[i] != '/')
		{
			++i;
		}
		if (i == start)
		{
			break;
		}
		if (i - start == 1 && base.p[start] == '.')
		{
			continue;
		}
		if (i - start == 2 && base.p[start] == '.' && base.p[start + 1] == '.')
		{
			while (w > 0 && buf[w - 1] != '/')
			{
				--w;
			}
			if (w > 0)
			{
				--w;
			}
			continue;
		}
		buf[w++] = '/';
		memcpy(buf + w, base.p + start, i - start);
		w += i - start;
	}
	if (w == 0)
	{
		buf[w++] = '/';
	}
	*out = ld_string_make(buf, w);
	return true;
}

bool sys_mount_is_windows_drive(const sys_mount* mount)
{
	if (sys_mount_listed(mount->fs_type, (const char* const[]){"drvfs"}, 1))
	{
		return true;
	}
	if (!sys_mount_listed(mount->fs_type, (const char* const[]){"9p"}, 1))
	{
		return false;
	}
	/* Over 9p a drive has aname=drvfs and a drive or share as its source, and WSL mounts one at /mnt/<letter>. */
	return sys_mount_contains(mount->options, "aname=drvfs") ||
	       (mount->source.len >= 2 && sys_mount_letter(mount->source.p[0]) && mount->source.p[1] == ':') ||
	       sys_mount_starts(mount->source, "\\\\") ||
	       (mount->mount_point.len == 6 && sys_mount_starts(mount->mount_point, "/mnt/") &&
	        sys_mount_letter(mount->mount_point.p[5]));
}

bool sys_mount_is_network(const sys_mount* mount)
{
	dd_string type = mount->fs_type;
	if (sys_mount_is_windows_drive(mount))
	{
		return sys_mount_starts(mount->source, "\\\\");
	}
	if (sys_mount_starts(type, "fuse."))
	{
		type = ld_string_make(type.p + 5, type.len - 5);
	}
	return sys_mount_listed(type, sys_mount_network_types,
	                        sizeof sys_mount_network_types / sizeof sys_mount_network_types[0]);
}

bool sys_mount_is_virtual(const sys_mount* mount)
{
	return sys_mount_listed(mount->fs_type, sys_mount_virtual_types,
	                        sizeof sys_mount_virtual_types / sizeof sys_mount_virtual_types[0]);
}

bool sys_mounts_network_path(sys_mounts mounts, dd_string path, dd_arena* scratch)
{
	dd_arena_mark mark;
	dd_string absolute = {NULL, 0};
	const sys_mount* mount;
	bool network = false;
	if (scratch == NULL)
	{
		return false;
	}
	mark = dd_arena_save(scratch);
	if (sys_path_lexical(path, scratch, &absolute) && absolute.len != 0)
	{
		mount = sys_mounts_find(mounts, absolute);
		network = mount != NULL && sys_mount_is_network(mount);
	}
	dd_arena_restore(scratch, mark);
	return network;
}
