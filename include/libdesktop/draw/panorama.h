// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: panoramas: an equirectangular picture drawn as the sphere a camera sees, for a viewer that draws successive
// frames of one picture. A source is an instance in one block, whose size follows from the picture's: it holds the
// picture's area-reduced levels, made once, and borrows the picture itself. A list's PANORAMA command draws the same
// projection. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_PANORAMA_H
#define LIBDESKTOP_DRAW_PANORAMA_H

#include "libdesktop/base.h"
#include "libdesktop/draw/list.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct draw_panorama_source draw_panorama_source;

/* The source's block in bytes for view, an upright packed or wide picture; zero for a view it cannot hold. */
size_t draw_panorama_source_size(dd_image_view view);

/* A source in block, which the caller owns and which must outlive it. The view's pixels are borrowed and must outlive
   the source unchanged. scratch holds the reductions' weights, and is given back. DD_UNSUPPORTED for a planar or grey
   picture; DD_INVALID_ARGUMENT for one that is turned, empty or inconsistent, or a short block; DD_NO_MEMORY when
   scratch refuses. */
dd_status draw_panorama_source_init(dd_slice_u8 block, dd_image_view view, dd_arena* scratch,
                                    draw_panorama_source** out);

/* A source in one block from alloc. */
dd_status draw_panorama_source_create(dd_image_view view, const dd_allocator* alloc, dd_arena* scratch,
                                      draw_panorama_source** out);

/* Gives back the block of a source draw_panorama_source_create made, to alloc, the allocator it was given. Null is
   ignored. */
void draw_panorama_source_destroy(draw_panorama_source* source, const dd_allocator* alloc);

/* Renders the projection through camera into target, a BGRA8 picture that does not overlap the source. Pixels the
   panorama does not cover are transparent black. DD_INVALID_ARGUMENT, drawing nothing, for an invalid camera or
   target. */
dd_status draw_panorama_render(const draw_panorama_source* source, const draw_panorama_params* camera,
                               dd_image_slice target);

#ifdef __cplusplus
}
#endif

#endif
