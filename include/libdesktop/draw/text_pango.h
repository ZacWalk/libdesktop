// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Pango text engine, Linux: Pango lays text out, FreeType rasterises glyphs and fontconfig names families.
// It is in libdesktop::draw_native, which platform links; draw itself calls no system. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_TEXT_PANGO_H
#define LIBDESKTOP_DRAW_TEXT_PANGO_H

#include "libdesktop/base.h"
#include "libdesktop/draw/text_host.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Fills host with Pango's functions. host->ctx is the adapter's state, one block from alloc, which must outlive the
   host; Pango's, FreeType's and fontconfig's own objects are theirs. DD_UNSUPPORTED where Pango, FreeType or fontconfig
   cannot be started; DD_NO_MEMORY when alloc refuses. host is written only on success. */
dd_status draw_pango_host_create(const dd_allocator* alloc, draw_text_host* host);

/* Releases the state of a host draw_pango_host_create filled, to alloc: its faces, font map, context and FreeType
   library. fontconfig's process-wide state is not released, since fontconfig cannot be started twice. */
void draw_pango_host_destroy(draw_text_host* host, const dd_allocator* alloc);

#ifdef __cplusplus
}
#endif

#endif
