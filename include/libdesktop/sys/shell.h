// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the shell says about a file - the name of its type, as the user sees it, and the properties other
// programs write into it: its title, keywords and rating. Windows reads them from the property store and the shell's
// type registry; Linux names the type by its MIME type and has no property store; macOS reads Spotlight's metadata.

#ifndef LIBDESKTOP_SYS_SHELL_H
#define LIBDESKTOP_SYS_SHELL_H

#include "libdesktop/base.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Reads the shell's description of the file at path, as one packed block the accessors below read. Text is empty and
// rating zero where the system knows none; a rating is Windows' 0 to 99 scale and is zero where the system has no rating
// to give. A file that does not exist answers DD_NOT_FOUND. The draft is built in scratch, which is given back before the
// call returns. The block goes where pack says: into its buffer, or from its allocator, to be freed with dd_block_free;
// a buffer too small with no allocator answers DD_TOO_SMALL with pack->needed set. Writes *out.
dd_status sys_shell_properties(dd_string path, dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error);

// The magic and layout version of a description's block, for dd_block_check of one read back from a cache.
enum
{
	SYS_SHELL_MAGIC = 0x53595052, // "SYPR"
	SYS_SHELL_VERSION = 1
};

// The name of the file's type, such as "Text Document" or "JPEG image"; on Linux the MIME type, such as "image/jpeg".
// Each accessor answers empty, or zero, for a block that is not a description.
dd_string sys_shell_type_name(const dd_block* properties);
dd_string sys_shell_title(const dd_block* properties);
// The keywords, separated by "; ".
dd_string sys_shell_keywords(const dd_block* properties);
uint32_t sys_shell_rating(const dd_block* properties);

#ifdef __cplusplus
}
#endif

#endif
