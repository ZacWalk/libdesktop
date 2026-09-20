// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the embedded resource registry (resources.h): a fixed table of the blobs the build embedded, held in static
// storage, which an application registers at start and reads by name.

#include "app_internal.h"

static sys_resource resource_table[SYS_RESOURCES_MAX];
static size_t resource_count;

dd_status sys_resources_register(sys_resource_list items)
{
	if (items.p == NULL && items.len != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 0; i < items.len; ++i)
	{
		if (resource_count >= SYS_RESOURCES_MAX)
		{
			return DD_LIMIT;
		}
		resource_table[resource_count++] = items.p[i];
	}
	return DD_OK;
}

static const sys_resource* find_resource(dd_string name)
{
	for (size_t i = 0; i < resource_count; ++i)
	{
		if (dd_string_eq(resource_table[i].name, name))
		{
			return &resource_table[i];
		}
	}
	return NULL;
}

dd_view_u8 sys_resource_bytes(dd_string name)
{
	const sys_resource* found = find_resource(name);
	return found != NULL ? found->bytes : dd_view_u8_make(NULL, 0);
}

dd_string sys_resource_text(dd_string name)
{
	const sys_resource* found = find_resource(name);
	return found != NULL ? dd_string_of_bytes(found->bytes) : dd_string_make(NULL, 0);
}
