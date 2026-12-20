// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: thumbnails on Linux. sys has no thumbnail provider there: the picture decoders are the window system's, and
// they are not part of sys. The call answers DD_UNSUPPORTED, so a caller that asks finds out at once.

#include "sys_posix.h"

#include "../files/files_internal.h"

dd_status sys_native_thumbnail_file(dd_string path, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                    dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	(void)path;
	(void)options;
	(void)cancel;
	(void)pixels;
	(void)info;
	(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("Linux has no thumbnail provider in sys."));
	return DD_UNSUPPORTED;
}

dd_status sys_native_thumbnail_compound(dd_view_u8 data, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                        dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	(void)data;
	(void)options;
	(void)cancel;
	(void)pixels;
	(void)info;
	(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("Linux has no thumbnail provider in sys."));
	return DD_UNSUPPORTED;
}
