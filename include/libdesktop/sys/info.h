// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the system and this process say of themselves: the operating system, its version, the platform identity the
// daily ping packs, the arguments the process was started with, its memory, the user's name, the last error's words, and
// the process id. A system fact means "right now"; each read is fresh.

#ifndef LIBDESKTOP_SYS_INFO_H
#define LIBDESKTOP_SYS_INFO_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Every enumeration below follows two rules: 0 is always unknown, and the top value is always other. A meaning is fixed
// once assigned; a value is retired by leaving it unused, never by giving it to something else.
typedef enum sys_os_family
{
	SYS_FAMILY_UNKNOWN = 0,
	SYS_FAMILY_WINDOWS = 1,
	SYS_FAMILY_LINUX = 2,
	SYS_FAMILY_MAC = 3,
	SYS_FAMILY_OTHER = 15,
} sys_os_family;

typedef enum sys_machine_arch
{
	SYS_ARCH_UNKNOWN = 0,
	SYS_ARCH_X86 = 1,
	SYS_ARCH_X64 = 2,
	SYS_ARCH_ARM32 = 3,
	SYS_ARCH_ARM64 = 4,
	SYS_ARCH_RISCV64 = 5,
	SYS_ARCH_OTHER = 15,
} sys_machine_arch;

typedef enum sys_package_kind
{
	SYS_PACKAGE_UNKNOWN = 0,
	SYS_PACKAGE_INSTALLER = 1,
	SYS_PACKAGE_MICROSOFT_STORE = 2,
	SYS_PACKAGE_PORTABLE = 3,
	SYS_PACKAGE_DEB = 4,
	SYS_PACKAGE_RPM = 5,
	SYS_PACKAGE_FLATPAK = 6,
	SYS_PACKAGE_SNAP = 7,
	SYS_PACKAGE_APPIMAGE = 8,
	SYS_PACKAGE_OTHER = 31,
} sys_package_kind;

// Coarse on purpose: Windows 10 against Windows 11 decides what to support, 23H2 against 24H2 does not.
typedef enum sys_os_release
{
	SYS_RELEASE_UNKNOWN = 0,
	SYS_RELEASE_WINDOWS_7 = 1,
	SYS_RELEASE_WINDOWS_8_1 = 2,
	SYS_RELEASE_WINDOWS_10 = 3,
	SYS_RELEASE_WINDOWS_11 = 4,
	SYS_RELEASE_WINDOWS_LATER = 5,
	SYS_RELEASE_OTHER = 63,
} sys_os_release;

// The platform identity: the tuple every measurement is sliced by.
typedef struct sys_environment_facts
{
	uint8_t family;  // sys_os_family
	uint8_t release; // sys_os_release
	uint8_t process; // sys_machine_arch: the architecture the process was built for
	uint8_t machine; // sys_machine_arch: the native architecture
	uint8_t package; // sys_package_kind
} sys_environment_facts;

// The layout version the packed form carries, and the packed form of facts: fields at fixed bits, version in the low four.
enum
{
	SYS_ENVIRONMENT_LAYOUT = 1
};
uint64_t sys_environment_pack(const sys_environment_facts* facts);
// False for a layout this reader does not know, or a value that carries bits it does not define.
bool sys_environment_unpack(uint64_t packed, sys_environment_facts* facts);
// The facts of this process and its system, read now.
sys_environment_facts sys_environment_facts_now(void);

// The system's name: "Windows", "Linux" or "macOS"; a static string.
dd_string sys_os_name(void);
// The system's version, written into storage: Windows' major.minor with Windows 11 as 11.0; elsewhere the kernel's release
// or the product version. DD_UNSUPPORTED where the system does not say.
dd_status sys_os_version(dd_slice_u8 storage, dd_string* version);

// The arguments the process was started with, its own name first, each a copy in arena.
dd_status sys_command_line(dd_arena* arena, dd_view_string* args);

typedef struct sys_memory_usage
{
	int64_t private_working_set; // the part of the working set that is the process's own
	int64_t shared_working_set;  // the part that is files and shared memory other processes may map
	int64_t working_set;
	int64_t peak_working_set;
	int64_t commit;
} sys_memory_usage;

// The process's memory now, in bytes. False where the system does not say.
bool sys_memory_usage_now(sys_memory_usage* usage);

// The account name the process runs as, written into storage.
dd_status sys_user_name(dd_slice_u8 storage, dd_string* name);
// The words for the most recent system error of the calling thread (GetLastError on Windows, errno elsewhere), written
// into storage. An error the system has no words for is described by its number.
dd_status sys_last_error_text(dd_slice_u8 storage, dd_string* text);
// The same for a given error number, written into storage.
dd_status sys_error_text(uint32_t code, dd_slice_u8 storage, dd_string* text);

uint32_t sys_process_id(void);

#ifdef __cplusplus
}
#endif

#endif
