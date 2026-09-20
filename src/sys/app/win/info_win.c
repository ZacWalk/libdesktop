// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what Windows says of the system and the process (info.h): the platform identity, the version, the arguments the
// process was started with, its memory, the user's name, the words for an error, and the process id. The version is read
// with RtlGetVersion, which is not disguised as the compatibility shim's answer GetVersionEx gives an unmanifested program.

#include "app_win.h"
#include "libdesktop/sys/info.h"

#include <shellapi.h>
#include <psapi.h>
#include <stdio.h>

typedef LONG(WINAPI* rtl_get_version_fn)(OSVERSIONINFOW*);

// The version of the running Windows, read from the kernel's own answer.
static bool windows_version(DWORD* major, DWORD* minor, DWORD* build)
{
	static uintptr_t cached = 0;
	uintptr_t resolved = sys_atomic_load_uptr(&cached);
	if (resolved == 0)
	{
		const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
		const FARPROC proc = ntdll != NULL ? GetProcAddress(ntdll, "RtlGetVersion") : NULL;
		resolved = proc != NULL ? (uintptr_t)(void*)proc : 1;
		sys_atomic_store_uptr(&cached, resolved);
	}
	if (resolved == 1)
	{
		return false;
	}
	const rtl_get_version_fn get_version = (rtl_get_version_fn)(void*)resolved;
	OSVERSIONINFOW info;
	memset(&info, 0, sizeof info);
	info.dwOSVersionInfoSize = sizeof info;
	if (get_version(&info) != 0 || info.dwMajorVersion == 0)
	{
		return false;
	}
	*major = info.dwMajorVersion;
	*minor = info.dwMinorVersion;
	*build = info.dwBuildNumber;
	return true;
}

sys_environment_facts sys_environment_facts_now(void)
{
	sys_environment_facts facts = {SYS_FAMILY_WINDOWS, SYS_RELEASE_UNKNOWN, SYS_ARCH_UNKNOWN, SYS_ARCH_UNKNOWN,
	                               SYS_PACKAGE_UNKNOWN};

	DWORD major = 0;
	DWORD minor = 0;
	DWORD build = 0;
	if (windows_version(&major, &minor, &build))
	{
		if (major > 10)
		{
			facts.release = SYS_RELEASE_WINDOWS_LATER;
		}
		else if (major == 10)
		{
			facts.release = build >= 22000 ? SYS_RELEASE_WINDOWS_11 : SYS_RELEASE_WINDOWS_10;
		}
		else if (major == 6 && minor >= 3)
		{
			facts.release = SYS_RELEASE_WINDOWS_8_1;
		}
		else if (major == 6 && minor == 1)
		{
			facts.release = SYS_RELEASE_WINDOWS_7;
		}
		else
		{
			facts.release = SYS_RELEASE_OTHER;
		}
	}

#if defined(_M_X64)
	facts.process = SYS_ARCH_X64;
#elif defined(_M_IX86)
	facts.process = SYS_ARCH_X86;
#elif defined(_M_ARM64)
	facts.process = SYS_ARCH_ARM64;
#else
	facts.process = SYS_ARCH_OTHER;
#endif

	SYSTEM_INFO native;
	GetNativeSystemInfo(&native);
	switch (native.wProcessorArchitecture)
	{
	case PROCESSOR_ARCHITECTURE_AMD64: facts.machine = SYS_ARCH_X64; break;
	case PROCESSOR_ARCHITECTURE_INTEL: facts.machine = SYS_ARCH_X86; break;
	case PROCESSOR_ARCHITECTURE_ARM64: facts.machine = SYS_ARCH_ARM64; break;
	case PROCESSOR_ARCHITECTURE_ARM: facts.machine = SYS_ARCH_ARM32; break;
	default: facts.machine = SYS_ARCH_OTHER; break;
	}

	// The package is the application's to tell: the installer's folder is named for the application, which this call does
	// not know, so the package is reported as unknown rather than guessed.
	return facts;
}

dd_string sys_os_name(void)
{
	return dd_string_cstr("Windows");
}

dd_status sys_os_version(dd_slice_u8 storage, dd_string* version)
{
	DWORD major = 0;
	DWORD minor = 0;
	DWORD build = 0;
	if (!windows_version(&major, &minor, &build))
	{
		return DD_UNSUPPORTED;
	}
	if (major == 10 && build >= 22000)
	{
		major = 11;
	}

	// The version is written as major.minor, the two numbers in decimal.
	char text[32];
	const int n = snprintf(text, sizeof text, "%lu.%lu", (unsigned long)major, (unsigned long)minor);
	if (n <= 0 || (size_t)n >= sizeof text)
	{
		return DD_TOO_SMALL;
	}
	return sys_put_text(storage, (dd_string){(const uint8_t*)text, (size_t)n}, version);
}

dd_status sys_command_line(dd_arena* arena, dd_view_string* args)
{
	int count = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
	if (argv == NULL)
	{
		return DD_UNSUPPORTED;
	}

	dd_string* items = dd_arena_array(arena, count != 0 ? (size_t)count : 1, sizeof(dd_string), 8);
	dd_status status = items == NULL ? DD_NO_MEMORY : DD_OK;
	for (int i = 0; status == DD_OK && i < count; ++i)
	{
		// Each argument is converted into the arena, sized by a first call.
		const int needed = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, NULL, 0, NULL, NULL);
		uint8_t* text = needed > 0 ? dd_arena_alloc_uninit(arena, (size_t)needed, 1) : NULL;
		if (needed <= 0 || text == NULL)
		{
			status = DD_NO_MEMORY;
			break;
		}
		(void)WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, (LPSTR)text, needed, NULL, NULL);
		items[i] = (dd_string){text, (size_t)needed - 1};
	}
	LocalFree(argv);
	if (status == DD_OK)
	{
		*args = (dd_view_string){items, (size_t)count};
	}
	return status;
}

bool sys_memory_usage_now(sys_memory_usage* usage)
{
	PROCESS_MEMORY_COUNTERS_EX counters;
	memset(&counters, 0, sizeof counters);
	counters.cb = sizeof counters;
	if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&counters, sizeof counters))
	{
		return false;
	}

	memset(usage, 0, sizeof *usage);
	usage->working_set = (int64_t)counters.WorkingSetSize;
	usage->peak_working_set = (int64_t)counters.PeakWorkingSetSize;
	usage->commit = (int64_t)counters.PrivateUsage;
	return true;
}

dd_status sys_user_name(dd_slice_u8 storage, dd_string* name)
{
	wchar_t user[256];
	DWORD length = sizeof user / sizeof user[0];
	if (!GetUserNameW(user, &length))
	{
		return app_win_fail(GetLastError(), NULL);
	}
	return app_win_text(user, length != 0 ? length - 1 : 0, storage, name);
}

dd_status sys_error_text(uint32_t code, dd_slice_u8 storage, dd_string* text)
{
	wchar_t message[512];
	const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0,
	                                    message, sizeof message / sizeof message[0], NULL);
	if (length == 0)
	{
		char hex[32];
		const int n = snprintf(hex, sizeof hex, "error 0x%08lx", (unsigned long)code);
		return sys_put_text(storage, (dd_string){(const uint8_t*)hex, (size_t)n}, text);
	}

	// The system's words end with a line break, which is not part of them.
	size_t units = length;
	while (units != 0 && (message[units - 1] == L'\r' || message[units - 1] == L'\n' || message[units - 1] == L' '))
	{
		--units;
	}
	return app_win_text(message, units, storage, text);
}

dd_status sys_last_error_text(dd_slice_u8 storage, dd_string* text)
{
	return sys_error_text((uint32_t)GetLastError(), storage, text);
}

uint32_t sys_process_id(void)
{
	return (uint32_t)GetCurrentProcessId();
}
