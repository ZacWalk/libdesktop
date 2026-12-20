// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: memory mapped files. A mapping is a read-only view of part of an open file, held until it is unmapped.

#ifndef LIBDESKTOP_SYS_MAPPING_H
#define LIBDESKTOP_SYS_MAPPING_H

#include "libdesktop/base.h"
#include "libdesktop/sys/file.h"

#ifdef __cplusplus
extern "C"
{
#endif

// A read-only mapping. Zeroed means none. view is the bytes asked for; base and base_len are the whole mapping the
// system made, which begins on an allocation boundary, and are what unmapping releases: base is its address as a number,
// read through nothing. section is the Windows file mapping object, closed by unmapping; it is 0 on POSIX.
typedef struct sys_mapping
{
	dd_view_u8 view;
	uintptr_t base;
	size_t base_len;
	uintptr_t section;
} sys_mapping;

// Maps [offset, offset + length) of an open file read-only. A length of 0 maps from offset to the end of the file. An
// empty range maps to an empty view. The file may be closed once this returns: the mapping does not depend on it.
dd_status sys_map_file(const sys_file* file, uint64_t offset, size_t length, sys_mapping* out, dd_error* error);
// Releases a mapping and zeroes it. The bytes of its view must not be used afterwards.
void sys_unmap(sys_mapping* mapping);
// Drops the mapping's pages from the working set without unmapping them. The bytes stay valid and fault back in on the next
// touch, so this only lowers the memory the process is charged for. Best effort: nothing is reported if it does not.
void sys_map_trim(const sys_mapping* mapping);
// Asks the system to start reading the bytes of view into memory. Best effort: nothing is reported if it does not.
void sys_map_prefetch(dd_view_u8 view);

// The mapping's view as dd.h's reader, for a library that reads a file it never names: its ctx is mapping, which must
// stay mapped, and not move, while the reader is used.
dd_file_reader sys_mapping_reader(sys_mapping* mapping);

#ifdef __cplusplus
}
#endif

#endif
