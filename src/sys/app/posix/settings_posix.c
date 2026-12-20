// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the settings store on POSIX (settings.h). There is no registry and no profile API, so the native stores answer
// unsupported, and the application's own store is <stem>.ini in its data folder: an INI file the portable store reads and
// rewrites whole (settings.c).

#include "app_posix.h"
#include "../settings_internal.h"

dd_status sys_settings_native_get(const sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                                  dd_slice_u8 storage, size_t* len)
{
	(void)s;
	(void)section;
	(void)name;
	(void)type;
	(void)storage;
	if (len != NULL)
	{
		*len = 0;
	}
	return DD_UNSUPPORTED;
}

bool sys_settings_native_set(sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                             dd_view_u8 data)
{
	(void)s;
	(void)section;
	(void)name;
	(void)type;
	(void)data;
	return false;
}

dd_status sys_settings_open_native(dd_slice_u8 block, const sys_settings_config* config, uint32_t kind, dd_string path,
                                   sys_settings** out, dd_error* error)
{
	(void)block;
	(void)config;
	(void)kind;
	(void)path;
	(void)out;
	(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("this system keeps no settings registry or profile file"));
	return DD_UNSUPPORTED;
}

dd_status sys_settings_platform_open(dd_slice_u8 block, const sys_settings_config* config, const sys_app* app,
                                     dd_string folder, sys_settings** out, dd_error* error)
{
	uint8_t path_text[SYS_SETTINGS_PATH_MAX];
	ld_string_buf path = ld_string_buf_make((dd_slice_u8){path_text, sizeof path_text});
	ld_string_buf_add(&path, folder);
	ld_string_buf_add(&path, dd_string_cstr("/"));
	ld_string_buf_add(&path, app->stem);
	ld_string_buf_add(&path, dd_string_cstr(".ini"));
	if (path.truncated)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the settings file's path is too long"));
		return DD_INVALID_ARGUMENT;
	}
	return sys_settings_open_ini(block, config, ld_string_buf_text(&path), out, error);
}
