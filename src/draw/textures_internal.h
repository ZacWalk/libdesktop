// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the rasteriser keeps with a texture: a panorama's levels, made once and held until its pixels change.

#ifndef LIBDESKTOP_DRAW_TEXTURES_INTERNAL_H
#define LIBDESKTOP_DRAW_TEXTURES_INTERNAL_H

#include "libdesktop/draw/textures.h"
#include "panorama.h"

/* The levels of the texture ref names, drawn as a panorama: made from the table's allocator the first time they are
   asked for, scratch holding the reductions' weights, and kept with the texture until its pixels are replaced or it is
   removed, cleared or destroyed. The table is the raster's to read, but these levels are a cache it keeps: only the
   thread that owns the table asks, as draw_raster does before it dispatches a band. DD_NOT_FOUND for a stale ref;
   DD_UNSUPPORTED for a table with no allocator, or a texture no panorama can be drawn from; DD_NO_MEMORY when the
   allocator or scratch refuses. out is written only on success. */
dd_status draw_textures_panorama_levels(const draw_textures* textures, draw_texture_ref ref, dd_arena* scratch,
                                        const draw_panorama_levels** out);

#endif
