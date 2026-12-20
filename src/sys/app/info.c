// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the platform identity, packed (info.h). The layout is the one the daily ping sends: the version in the low
// four bits, then the family, the release, the process and machine architectures and the package kind, each in its own
// field. A value with bits beyond the last field, or a layout other than this one, is not read. The facts of the
// running system are the backends' (info_win.c, info_posix.c).

#include "app_internal.h"
#include "libdesktop/sys/info.h"

enum
{
	SYS_ENV_VERSION_SHIFT = 0,
	SYS_ENV_VERSION_WIDTH = 4,
	SYS_ENV_FAMILY_SHIFT = 4,
	SYS_ENV_FAMILY_WIDTH = 4,
	SYS_ENV_RELEASE_SHIFT = 8,
	SYS_ENV_RELEASE_WIDTH = 6,
	SYS_ENV_PROCESS_SHIFT = 14,
	SYS_ENV_PROCESS_WIDTH = 4,
	SYS_ENV_MACHINE_SHIFT = 18,
	SYS_ENV_MACHINE_WIDTH = 4,
	SYS_ENV_PACKAGE_SHIFT = 22,
	SYS_ENV_PACKAGE_WIDTH = 5,
	SYS_ENV_FIELDS_END = 27
};

static uint64_t field_pack(uint64_t value, int shift, int width)
{
	return (value & (((uint64_t)1 << width) - 1)) << shift;
}

static uint64_t field_unpack(uint64_t packed, int shift, int width)
{
	return (packed >> shift) & (((uint64_t)1 << width) - 1);
}

uint64_t sys_environment_pack(const sys_environment_facts* facts)
{
	return field_pack(SYS_ENVIRONMENT_LAYOUT, SYS_ENV_VERSION_SHIFT, SYS_ENV_VERSION_WIDTH) |
	       field_pack(facts->family, SYS_ENV_FAMILY_SHIFT, SYS_ENV_FAMILY_WIDTH) |
	       field_pack(facts->release, SYS_ENV_RELEASE_SHIFT, SYS_ENV_RELEASE_WIDTH) |
	       field_pack(facts->process, SYS_ENV_PROCESS_SHIFT, SYS_ENV_PROCESS_WIDTH) |
	       field_pack(facts->machine, SYS_ENV_MACHINE_SHIFT, SYS_ENV_MACHINE_WIDTH) |
	       field_pack(facts->package, SYS_ENV_PACKAGE_SHIFT, SYS_ENV_PACKAGE_WIDTH);
}

bool sys_environment_unpack(uint64_t packed, sys_environment_facts* facts)
{
	if (field_unpack(packed, SYS_ENV_VERSION_SHIFT, SYS_ENV_VERSION_WIDTH) != SYS_ENVIRONMENT_LAYOUT)
	{
		return false;
	}
	if ((packed >> SYS_ENV_FIELDS_END) != 0)
	{
		return false;
	}

	facts->family = (uint8_t)field_unpack(packed, SYS_ENV_FAMILY_SHIFT, SYS_ENV_FAMILY_WIDTH);
	facts->release = (uint8_t)field_unpack(packed, SYS_ENV_RELEASE_SHIFT, SYS_ENV_RELEASE_WIDTH);
	facts->process = (uint8_t)field_unpack(packed, SYS_ENV_PROCESS_SHIFT, SYS_ENV_PROCESS_WIDTH);
	facts->machine = (uint8_t)field_unpack(packed, SYS_ENV_MACHINE_SHIFT, SYS_ENV_MACHINE_WIDTH);
	facts->package = (uint8_t)field_unpack(packed, SYS_ENV_PACKAGE_SHIFT, SYS_ENV_PACKAGE_WIDTH);
	return true;
}

// A field's values are fixed: the top value of each is "other", and a width is checked where the value is assigned.
_Static_assert(SYS_RELEASE_OTHER < (1 << SYS_ENV_RELEASE_WIDTH), "release field too narrow");
_Static_assert(SYS_PACKAGE_OTHER < (1 << SYS_ENV_PACKAGE_WIDTH), "package field too narrow");
_Static_assert(SYS_ARCH_OTHER < (1 << SYS_ENV_PROCESS_WIDTH), "architecture field too narrow");
_Static_assert(SYS_FAMILY_OTHER < (1 << SYS_ENV_FAMILY_WIDTH), "family field too narrow");
