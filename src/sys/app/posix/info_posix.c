// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what POSIX says of the system and the process (info.h): the platform identity, the version, the user's name, the
// words for an error, and the process id. The arguments, the memory and the architecture the native processor has are the
// seams Linux and macOS answer (seams_linux.c, seams_macos.c).

#include "app_posix.h"
#include "libdesktop/sys/info.h"

#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>

sys_environment_facts sys_environment_facts_now(void)
{
	sys_environment_facts facts;
	memset(&facts, 0, sizeof facts);
#if defined(__APPLE__)
	facts.family = SYS_FAMILY_MAC;
#elif defined(__linux__)
	facts.family = SYS_FAMILY_LINUX;
#else
	facts.family = SYS_FAMILY_OTHER;
#endif

	// Release means a Windows release; POSIX has none to name, so it is unknown rather than guessed.
	facts.release = SYS_RELEASE_UNKNOWN;

#if defined(__x86_64__)
	facts.process = SYS_ARCH_X64;
#elif defined(__i386__)
	facts.process = SYS_ARCH_X86;
#elif defined(__aarch64__) || defined(__arm64__)
	facts.process = SYS_ARCH_ARM64;
#elif defined(__arm__)
	facts.process = SYS_ARCH_ARM32;
#elif defined(__riscv) && __riscv_xlen == 64
	facts.process = SYS_ARCH_RISCV64;
#else
	facts.process = SYS_ARCH_OTHER;
#endif
	facts.machine = (uint8_t)app_posix_machine_arch();

	// The package is the application's to tell: an installer's folder is named for the application, which this call does
	// not know.
	facts.package = SYS_PACKAGE_UNKNOWN;
	return facts;
}

dd_string sys_os_name(void)
{
#if defined(__APPLE__)
	return dd_string_cstr("macOS");
#elif defined(__linux__)
	return dd_string_cstr("Linux");
#else
	return dd_string_cstr("POSIX");
#endif
}

dd_status sys_os_version(dd_slice_u8 storage, dd_string* version)
{
	// The kernel's release, which on macOS is Darwin's own version rather than the product's: the product version needs a
	// property list, which sys does not read.
	struct utsname names;
	if (uname(&names) != 0)
	{
		return DD_UNSUPPORTED;
	}
	return sys_put_text(storage, dd_string_cstr(names.release), version);
}

dd_status sys_user_name(dd_slice_u8 storage, dd_string* name)
{
	struct passwd account;
	struct passwd* found = NULL;
	char scratch[4096];
	if (getpwuid_r(geteuid(), &account, scratch, sizeof scratch, &found) == 0 && found != NULL &&
	    found->pw_name != NULL)
	{
		return sys_put_text(storage, dd_string_cstr(found->pw_name), name);
	}

	const char* user = getenv("USER");
	if (user != NULL && user[0] != 0)
	{
		return sys_put_text(storage, dd_string_cstr(user), name);
	}
	return DD_NOT_FOUND;
}

dd_status sys_error_text(uint32_t code, dd_slice_u8 storage, dd_string* text)
{
	char message[256];
	const char* words = NULL;
#if defined(_GNU_SOURCE)
	words = strerror_r((int)code, message, sizeof message);
#else
	if (strerror_r((int)code, message, sizeof message) == 0)
	{
		words = message;
	}
#endif
	if (words == NULL || words[0] == 0)
	{
		// A number the system has no words for is described by it.
		ld_string_buf described = ld_string_buf_make(storage);
		ld_string_buf_add(&described, dd_string_cstr("error "));
		ld_string_buf_add_u64(&described, code);
		if (described.truncated)
		{
			return DD_TOO_SMALL;
		}
		*text = ld_string_buf_text(&described);
		return DD_OK;
	}
	return sys_put_text(storage, dd_string_cstr(words), text);
}

dd_status sys_last_error_text(dd_slice_u8 storage, dd_string* text)
{
	// The errno is read before anything else can change it.
	const int code = errno;
	return sys_error_text((uint32_t)code, storage, text);
}

uint32_t sys_process_id(void)
{
	return (uint32_t)getpid();
}
