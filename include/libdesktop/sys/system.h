// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the process's environment, random bytes from the system, and clearing memory the compiler must not elide. A
// variable fills the caller's buffer; the whole environment is packed (dd_pack).

#ifndef LIBDESKTOP_SYS_SYSTEM_H
#define LIBDESKTOP_SYS_SYSTEM_H

#include "libdesktop/base.h"

#ifdef __cplusplus
extern "C"
{
#endif

// The value of an environment variable, written into storage and given as *value, NUL-terminated after its text. A
// variable that is not set answers DD_NOT_FOUND; one set to nothing answers an empty value. Storage too small answers
// DD_TOO_SMALL with nothing written. *needed, when needed is not null, is the bytes the value takes with its terminator,
// whether or not it fit. For the whole environment at once, see sys_environment.
dd_status sys_env_get(dd_string name, dd_slice_u8 storage, dd_string* value, size_t* needed, dd_error* error);

// One variable of the environment: its name and its value, strings in the block.
typedef struct sys_env_var
{
	dd_ref name;
	dd_ref value;
} sys_env_var;

// The magic and layout version of an environment's block, for dd_block_check of one read back from a cache.
enum
{
	SYS_ENVIRONMENT_MAGIC = 0x53594556, // "SYEV"
	SYS_ENVIRONMENT_VERSION = 1
};

// The whole environment as one packed block, in the order the system keeps it. Entries Windows keeps for the working
// folders of drives ("=C:") are left out. The draft is built in scratch, given back before the call returns. The block
// goes where pack says: into its buffer, or from its allocator, to be freed with dd_block_free; a buffer too small with
// no allocator answers DD_TOO_SMALL with pack->needed set. Writes *out.
dd_status sys_environment(dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error);

// The variables of an environment from sys_environment, and their number in *count; null, with *count 0, for a block
// that is not one.
const sys_env_var* sys_environment_vars(const dd_block* environment, size_t* count);

// Fills out with bytes from the system's random source. On failure out is zeroed, and callers must not use its contents.
dd_status sys_random_bytes(dd_slice_u8 out, dd_error* error);

// Zeroes memory in a way the compiler may not remove as dead stores.
void sys_secure_zero(dd_slice_u8 memory);

#ifdef __cplusplus
}
#endif

#endif
