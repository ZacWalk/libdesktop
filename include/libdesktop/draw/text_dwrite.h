// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the DirectWrite text engine, Windows: the text seam's host over DirectWrite, the one C++ adapter, which
// catches every exception at its edge so none crosses into C. It is in libdesktop::draw_native, which platform links;
// draw itself calls no system. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_TEXT_DWRITE_H
#define LIBDESKTOP_DRAW_TEXT_DWRITE_H

#include "libdesktop/base.h"
#include "libdesktop/draw/text_host.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Fills host with DirectWrite's functions. host->ctx is the adapter's state, one block from alloc, which must outlive
   the host; DirectWrite's own objects are the system's. DD_UNSUPPORTED where DirectWrite cannot be made; DD_NO_MEMORY
   when alloc refuses. host is written only on success. */
dd_status draw_dwrite_host_create(const dd_allocator* alloc, draw_text_host* host);

/* Releases the state of a host draw_dwrite_host_create filled, to alloc. No face of it may be used afterwards. */
void draw_dwrite_host_destroy(draw_text_host* host, const dd_allocator* alloc);

#ifdef __cplusplus
}
#endif

#endif
