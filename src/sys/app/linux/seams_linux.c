// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what Linux answers for the POSIX seams (app_posix.h): the folders the freedesktop specification names, the
// architecture, the process's arguments, memory and kernel files from /proc, a reveal that opens the folder that holds an
// item, a thread's name, and a fault's registers.

#include "../posix/app_posix.h"

#include "libdesktop/sys/info.h"

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <ucontext.h>
#include <unistd.h>

enum
{
	SYS_APP_LINUX_ARGS_MAX = 1024 * 1024,
	// /proc/self/status holds about 1.5 KB; the counts read lie in its first half.
	SYS_APP_LINUX_STATUS_MAX = 8 * 1024
};

// The bytes a line of /proc/self/status counts in kilobytes, such as "VmRSS:   12345 kB": false, with 0, when there is no
// such line.
static bool status_bytes(const dd_string text, const char* name, int64_t* bytes)
{
	*bytes = 0;
	const size_t name_len = strlen(name);
	size_t at = 0;
	while (at < text.len)
	{
		size_t end = at;
		while (end < text.len && text.p[end] != '\n')
		{
			++end;
		}
		if (end - at > name_len && memcmp(text.p + at, name, name_len) == 0 && text.p[at + name_len] == ':')
		{
			size_t i = at + name_len + 1;
			while (i < end && (text.p[i] == ' ' || text.p[i] == '\t'))
			{
				++i;
			}
			uint64_t kilobytes = 0;
			size_t digits = 0;
			while (i < end && text.p[i] >= '0' && text.p[i] <= '9' && digits < 15)
			{
				kilobytes = kilobytes * 10 + (uint64_t)(text.p[i] - '0');
				++i;
				++digits;
			}
			if (digits == 0)
			{
				return false;
			}
			*bytes = (int64_t)(kilobytes * 1024);
			return true;
		}
		at = end + 1;
	}
	return false;
}

// Reads a /proc file whole, as much of it as buffer holds; its length, or -1 when it cannot be opened.
static ssize_t read_proc(const char* path, const dd_slice_u8 buffer)
{
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
	{
		return -1;
	}
	size_t total = 0;
	while (total < buffer.len)
	{
		const ssize_t got = read(fd, buffer.p + total, buffer.len - total);
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		if (got <= 0)
		{
			break;
		}
		total += (size_t)got;
	}
	(void)close(fd);
	return (ssize_t)total;
}

dd_status app_posix_data_root(dd_slice_u8 storage, dd_string* root, dd_error* error)
{
	// $XDG_DATA_HOME when it is an absolute path, as the specification says; else ~/.local/share.
	const char* xdg = getenv("XDG_DATA_HOME");
	if (xdg != NULL && xdg[0] == '/')
	{
		return sys_put_text(storage, dd_string_cstr(xdg), root);
	}
	return app_posix_home_join(storage, dd_string_cstr(".local/share"), root, error);
}

bool app_posix_session_folder(dd_slice_u8 storage, dd_string* folder)
{
	const char* runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime == NULL || runtime[0] != '/' || !app_posix_owned_private(runtime))
	{
		return false;
	}
	return sys_put_text(storage, dd_string_cstr(runtime), folder) == DD_OK;
}

sys_machine_arch app_posix_machine_arch(void)
{
	// The kernel's machine name is the native processor's, whatever the process was built for.
	struct utsname names;
	if (uname(&names) != 0)
	{
		return SYS_ARCH_UNKNOWN;
	}
	const char* machine = names.machine;
	if (strcmp(machine, "x86_64") == 0)
	{
		return SYS_ARCH_X64;
	}
	if (strcmp(machine, "i386") == 0 || strcmp(machine, "i486") == 0 || strcmp(machine, "i586") == 0 ||
	    strcmp(machine, "i686") == 0)
	{
		return SYS_ARCH_X86;
	}
	if (strncmp(machine, "aarch64", 7) == 0)
	{
		return SYS_ARCH_ARM64;
	}
	if (strncmp(machine, "arm", 3) == 0)
	{
		return SYS_ARCH_ARM32;
	}
	if (strcmp(machine, "riscv64") == 0)
	{
		return SYS_ARCH_RISCV64;
	}
	return SYS_ARCH_OTHER;
}

dd_status app_posix_reveal(dd_string path, dd_error* error)
{
	// Linux selects nothing: the folder that holds the item opens, or the folder itself when the item is one.
	uint8_t text[SYS_APP_POSIX_PATH_MAX];
	const char* c = NULL;
	dd_status status = app_posix_cstring(path, (dd_slice_u8){text, sizeof text}, &c);
	if (status != DD_OK)
	{
		(void)dd_fail(error, status, dd_string_cstr("the path is too long to reveal"));
		return status;
	}
	struct stat info;
	if (stat(c, &info) != 0)
	{
		return app_posix_fail(errno, error);
	}
	if (S_ISDIR(info.st_mode))
	{
		return app_posix_open_file(path, error);
	}

	const dd_string folder = sys_app_folder_of(path);
	return app_posix_open_file(folder.len != 0 ? folder : dd_string_cstr("."), error);
}

dd_status sys_command_line(dd_arena* arena, dd_view_string* args)
{
	// /proc keeps the arguments, each ended by a NUL. Its size is not known to stat, so it is read until it ends.
	size_t capacity = 4096;
	uint8_t* bytes = dd_arena_alloc_uninit(arena, capacity, 1);
	if (bytes == NULL)
	{
		return DD_NO_MEMORY;
	}
	const int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
	{
		return DD_UNSUPPORTED;
	}

	dd_status status = DD_OK;
	size_t total = 0;
	for (;;)
	{
		if (total == capacity)
		{
			if (capacity >= SYS_APP_LINUX_ARGS_MAX)
			{
				break;
			}
			const size_t grown = capacity * 2;
			bytes = dd_arena_grow(arena, bytes, capacity, grown, 1);
			if (bytes == NULL)
			{
				status = DD_NO_MEMORY;
				break;
			}
			capacity = grown;
		}
		const ssize_t got = read(fd, bytes + total, capacity - total);
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		if (got < 0)
		{
			status = DD_UNSUPPORTED;
			break;
		}
		if (got == 0)
		{
			break;
		}
		total += (size_t)got;
	}
	(void)close(fd);
	if (status != DD_OK)
	{
		return status;
	}

	// Each NUL ends an argument; a last one with no NUL is one too.
	size_t count = 0;
	for (size_t i = 0; i < total; ++i)
	{
		if (bytes[i] == 0)
		{
			++count;
		}
	}
	if (total != 0 && bytes[total - 1] != 0)
	{
		++count;
	}
	dd_string* items = dd_arena_array(arena, count != 0 ? count : 1, sizeof(dd_string), 8);
	if (items == NULL)
	{
		return DD_NO_MEMORY;
	}

	size_t start = 0;
	size_t n = 0;
	for (size_t i = 0; i < total; ++i)
	{
		if (bytes[i] != 0)
		{
			continue;
		}
		items[n++] = (dd_string){bytes + start, i - start};
		start = i + 1;
	}
	if (start < total)
	{
		items[n++] = (dd_string){bytes + start, total - start};
	}
	*args = (dd_view_string){items, n};
	return DD_OK;
}

bool sys_memory_usage_now(sys_memory_usage* usage)
{
	// The kernel's counts for the process, as the working set is on Windows: the resident set and its peak; the anonymous part
	// is private, and the file and shared part shared; the writable data and stack are the commit.
	uint8_t text[SYS_APP_LINUX_STATUS_MAX];
	const ssize_t length = read_proc("/proc/self/status", dd_slice_u8_make(text, sizeof text));
	if (length < 0)
	{
		return false;
	}
	const dd_string status = dd_string_make(text, (size_t)length);

	int64_t resident = 0;
	if (!status_bytes(status, "VmRSS", &resident))
	{
		return false;
	}
	memset(usage, 0, sizeof *usage);
	usage->working_set = resident;

	int64_t value = 0;
	(void)status_bytes(status, "VmHWM", &value);
	usage->peak_working_set = value != 0 ? value : resident;
	(void)status_bytes(status, "RssAnon", &usage->private_working_set);
	(void)status_bytes(status, "RssFile", &value);
	usage->shared_working_set = value;
	(void)status_bytes(status, "RssShmem", &value);
	usage->shared_working_set += value;
	(void)status_bytes(status, "VmData", &value);
	usage->commit = value;
	(void)status_bytes(status, "VmStk", &value);
	usage->commit += value;
	return true;
}

const char* app_posix_status_file(void)
{
	return "/proc/self/status";
}

const char* app_posix_maps_file(void)
{
	return "/proc/self/maps";
}

bool app_posix_thread_name(uint64_t thread, dd_slice_u8 name, size_t* length)
{
	// The kernel keeps a thread's name in its own entry under /proc/self/task.
	uint8_t path_text[64];
	ld_string_buf path = ld_string_buf_make((dd_slice_u8){path_text, sizeof path_text});
	ld_string_buf_add(&path, dd_string_cstr("/proc/self/task/"));
	ld_string_buf_add_u64(&path, thread);
	ld_string_buf_add(&path, dd_string_cstr("/comm"));
	if (path.truncated)
	{
		return false;
	}

	const ssize_t got = read_proc((const char*)path_text, name);
	if (got < 0)
	{
		return false;
	}
	size_t n = (size_t)got;
	while (n != 0 && name.p[n - 1] == '\n')
	{
		--n;
	}
	*length = n;
	return true;
}

bool app_posix_fault_registers(const void* context, uint64_t* pc, uint64_t* sp)
{
	const ucontext_t* uc = (const ucontext_t*)context;
#if defined(__x86_64__)
	*pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
	*sp = (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
	return true;
#elif defined(__aarch64__)
	*pc = uc->uc_mcontext.pc;
	*sp = uc->uc_mcontext.sp;
	return true;
#else
	(void)uc;
	(void)pc;
	(void)sp;
	return false;
#endif
}

bool app_posix_fault_caller(const void* context, uint64_t* pc, uint64_t* sp)
{
	const ucontext_t* uc = (const ucontext_t*)context;
#if defined(__x86_64__)
	const uint64_t at = (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
	memcpy(pc, (const void*)(uintptr_t)at, sizeof *pc);
	*sp = at + sizeof *pc;
	return true;
#elif defined(__aarch64__)
	*pc = uc->uc_mcontext.regs[30];
	*sp = uc->uc_mcontext.sp;
	return true;
#else
	(void)uc;
	(void)pc;
	(void)sp;
	return false;
#endif
}

bool app_posix_fault_set_registers(void* context, uint64_t pc, uint64_t sp)
{
	ucontext_t* uc = (ucontext_t*)context;
#if defined(__x86_64__)
	uc->uc_mcontext.gregs[REG_RIP] = (greg_t)pc;
	uc->uc_mcontext.gregs[REG_RSP] = (greg_t)sp;
	return true;
#elif defined(__aarch64__)
	uc->uc_mcontext.pc = pc;
	uc->uc_mcontext.sp = sp;
	return true;
#else
	(void)uc;
	(void)pc;
	(void)sp;
	return false;
#endif
}
