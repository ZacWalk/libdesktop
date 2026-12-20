// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system host of the native text suite on Windows: DirectWrite. CMake builds this file on Windows alone.

#include "draw_text_native.h"

#include "libdesktop/draw/text_dwrite.h"

dd_status draw_test_native_host_create(const dd_allocator* alloc, draw_text_host* host)
{
	return draw_dwrite_host_create(alloc, host);
}

void draw_test_native_host_destroy(draw_text_host* host, const dd_allocator* alloc)
{
	draw_dwrite_host_destroy(host, alloc);
}

const char* draw_test_native_host_name(void)
{
	return "DirectWrite";
}
