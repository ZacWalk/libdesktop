// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what macOS answers for the POSIX seams (app_posix.h), each from libSystem, with no framework: the Library folder
// the application keeps its data in, the per-user temporary folder for the instance, the processor's architecture under
// Rosetta, the arguments the loader keeps, the task's memory, and an item revealed in Finder by open -R.

#include "../posix/app_posix.h"

#include "libdesktop/sys/info.h"

#include <crt_externs.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <unistd.h>

dd_status app_posix_data_root(dd_slice_u8 storage, dd_string* root, dd_error* error)
{
	return app_posix_home_join(storage, dd_string_cstr("Library/Application Support"), root, error);
}

bool app_posix_session_folder(dd_slice_u8 storage, dd_string* folder)
{
	// The per-user temporary folder is private to the user, and what TMPDIR names on a Mac.
	char text[SYS_APP_POSIX_PATH_MAX];
	const size_t length = confstr(_CS_DARWIN_USER_TEMP_DIR, text, sizeof text);
	if (length == 0 || length > sizeof text)
	{
		return false;
	}
	size_t n = length - 1;
	while (n > 1 && text[n - 1] == '/')
	{
		--n;
	}
	text[n] = 0;
	if (!app_posix_owned_private(text))
	{
		return false;
	}
	return sys_put_text(storage, ld_string_make((const uint8_t*)text, n), folder) == DD_OK;
}

sys_machine_arch app_posix_machine_arch(void)
{
#if defined(__aarch64__)
	return SYS_ARCH_ARM64;
#elif defined(__x86_64__)
	// A translated process is one Rosetta runs on an Apple silicon processor, which is the machine it runs on.
	int translated = 0;
	size_t size = sizeof translated;
	if (sysctlbyname("sysctl.proc_translated", &translated, &size, NULL, 0) == 0 && translated == 1)
	{
		return SYS_ARCH_ARM64;
	}
	return SYS_ARCH_X64;
#else
	return SYS_ARCH_OTHER;
#endif
}

dd_status app_posix_reveal(dd_string path, dd_error* error)
{
	uint8_t absolute_text[SYS_APP_POSIX_PATH_MAX];
	dd_string absolute = {NULL, 0};
	dd_status status = app_posix_absolute(path, (dd_slice_u8){absolute_text, sizeof absolute_text}, &absolute, error);
	if (status != DD_OK)
	{
		return status;
	}

	// The item must be there: open -R would select nothing and say nothing of it.
	uint8_t text[SYS_APP_POSIX_PATH_MAX];
	const char* c = NULL;
	status = app_posix_cstring(absolute, (dd_slice_u8){text, sizeof text}, &c);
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

	// The start's argument vector is made in a fixed arena of the call's own: the path and two short words.
	const dd_string args_text[2] = {dd_string_cstr("-R"), absolute};
	const dd_view_string args = {args_text, 2};
	uint8_t space[SYS_APP_POSIX_PATH_MAX + 256];
	dd_arena scratch;
	dd_arena_init(&scratch, (dd_slice_u8){space, sizeof space});
	return app_posix_start(dd_string_cstr("open"), args, (dd_string){NULL, 0}, &scratch, error);
}

dd_status sys_command_line(dd_arena* arena, dd_view_string* args)
{
	// The loader keeps the arguments the process was started with, as argc and argv.
	const int* argc = _NSGetArgc();
	char*** argv = _NSGetArgv();
	if (argc == NULL || argv == NULL || *argv == NULL || *argc <= 0)
	{
		return DD_UNSUPPORTED;
	}

	const size_t count = (size_t)*argc;
	dd_string* items = dd_arena_array(arena, count, sizeof(dd_string), 8);
	if (items == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const char* text = (*argv)[i];
		const dd_string copy = dd_arena_string(arena, dd_string_cstr(text != NULL ? text : ""));
		if (copy.p == NULL && copy.len == 0 && text != NULL && text[0] != 0)
		{
			return DD_NO_MEMORY;
		}
		items[i] = copy;
	}
	*args = (dd_view_string){items, count};
	return DD_OK;
}

bool sys_memory_usage_now(sys_memory_usage* usage)
{
	// The task's own accounting: the resident set and its peak, the internal (anonymous) part as private, the external (file)
	// part as shared, and the physical footprint as the commit.
	task_vm_info_data_t info;
	mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
	memset(&info, 0, sizeof info);
	if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
	{
		return false;
	}

	memset(usage, 0, sizeof *usage);
	usage->working_set = (int64_t)info.resident_size;
	const uint64_t peak = info.resident_size_peak > info.resident_size ? info.resident_size_peak : info.resident_size;
	usage->peak_working_set = (int64_t)peak;
	usage->private_working_set = (int64_t)info.internal;
	usage->shared_working_set = (int64_t)info.external;
	usage->commit = (int64_t)info.phys_footprint;
	return true;
}

const char* app_posix_status_file(void)
{
	return NULL;
}

const char* app_posix_maps_file(void)
{
	return NULL;
}

bool app_posix_thread_name(uint64_t thread, dd_slice_u8 name, size_t* length)
{
	(void)thread;
	(void)name;
	*length = 0;
	return false;
}

bool app_posix_fault_registers(const void* context, uint64_t* pc, uint64_t* sp)
{
	const ucontext_t* uc = (const ucontext_t*)context;
#if defined(__x86_64__)
	*pc = uc->uc_mcontext->__ss.__rip;
	*sp = uc->uc_mcontext->__ss.__rsp;
	return true;
#elif defined(__aarch64__)
	*pc = uc->uc_mcontext->__ss.__pc;
	*sp = uc->uc_mcontext->__ss.__sp;
	return true;
#else
	(void)uc;
	(void)pc;
	(void)sp;
	return false;
#endif
}

// Apple's walk of the stack follows the frame pointers, not the signal's context, so the context is not rewound.
bool app_posix_fault_caller(const void* context, uint64_t* pc, uint64_t* sp)
{
	(void)context;
	(void)pc;
	(void)sp;
	return false;
}

bool app_posix_fault_set_registers(void* context, uint64_t pc, uint64_t sp)
{
	(void)context;
	(void)pc;
	(void)sp;
	return false;
}
