// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: data embedded in the executable by the build (cmake/embed_resources.cmake): a registry of named blobs, which
// the application reads by name. The registry is static storage of a fixed size, and keeps the caller's views: the bytes
// must outlive the process, as generated tables in static storage do.

#ifndef LIBDESKTOP_SYS_RESOURCES_H
#define LIBDESKTOP_SYS_RESOURCES_H

#include "libdesktop/base.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The most resources the registry holds at once.
enum
{
	SYS_RESOURCES_MAX = 256
};

// A named blob: { DD_STR("about.md"), { about_md, sizeof about_md - 1 } } for a table the generator writes with a
// terminator after the bytes it counts.
typedef struct sys_resource
{
	dd_string name;
	dd_view_u8 bytes;
} sys_resource;

typedef struct sys_resource_list
{
	const sys_resource* p;
	size_t len;
} sys_resource_list;

// Registers the resources, keeping the views. DD_LIMIT when the registry cannot hold them all; those before it stay
// registered.
dd_status sys_resources_register(sys_resource_list items);

// The bytes of the named resource; empty when it is not registered. The text form is NUL-terminated by the generator.
dd_view_u8 sys_resource_bytes(dd_string name);
dd_string sys_resource_text(dd_string name);

#ifdef __cplusplus
}
#endif

#endif
